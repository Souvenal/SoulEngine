module;

#include <hlsl++.h>

module Renderer.Common.Utilities;

import Core;
import Material;
import RHI;
import Scene;
import std;

namespace SoulEngine {

[[nodiscard]] auto ResolveBindlessTextureIndices(std::span<const RHIRef<RHITexture>> Textures)
    -> std::expected<std::unordered_map<Uint64, Uint32>, ErrorMessage> {
    auto&                           Device  = RHIRenderDevice::Get();
    std::vector<RHIRef<RHITexture>> Missing = {};
    for (const auto& Texture : Textures)
        if (Texture && !Device.FindBindlessTextureIndex(Texture))
            Missing.push_back(Texture);
    if (!Missing.empty())
        if (auto R = Device.RegisterBindlessTextures(Missing); !R)
            return std::unexpected(R.error().Append("Bindless texture registration failed"));

    std::unordered_map<Uint64, Uint32> Result = {};
    Result.reserve(Textures.size());
    for (const auto& Texture : Textures)
        if (Texture)
            if (const auto Index = Device.FindBindlessTextureIndex(Texture))
                Result.emplace(Texture->GetId(), *Index);
    return Result;
}

[[nodiscard]] auto BuildLightGpuData(std::span<const LightRecord> Lights) -> std::vector<LightRecord::GpuData> {
    std::vector<LightRecord::GpuData> Result = {};
    Result.reserve(std::max<std::size_t>(Lights.size(), 1));
    for (const auto& Light : Lights)
        Result.emplace_back(Light.BuildGpuData());
    if (Result.empty())
        Result.emplace_back();
    return Result;
}

auto GeometryUploader::Upload(GeometryRecord& Record, bool NeedBLAS, bool NeedVertexInput)
    -> std::expected<void, ErrorMessage> {
    if (!Record.BufferUploadRequested)
        if (auto R = UploadBuffers(Record); !R)
            return R;

    if (NeedVertexInput)
        if (auto Result = UploadVertexInputDefaults(Record); !Result)
            return Result;

    if (NeedBLAS && !Record.BlasRequested && Record.IsReadyOnGpu(false))
        if (auto R = UploadBlas(Record); !R)
            return R;

    return {};
}

/// @brief Create a GPU geometry stream and queue its bytes in the frame upload batch.
[[nodiscard]] auto CreateGeometryBuffer(StringView                 Base,
                                        StringView                 BufferName,
                                        StringView                 DiagnosticName,
                                        RHIBufferUsage             Usage,
                                        std::span<const std::byte> Data)
    -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> {
    auto&      Device = RHIRenderDevice::Get();
    const auto Upload = [&](RHIRef<RHIBuffer> Buffer) -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> {
        return Device.UploadBuffer(Buffer, Data)
            .transform_error([DiagnosticName](const ErrorMessage& Error) {
                return Error.Append(Format("GeometryUploader: {} buffer upload failed", DiagnosticName));
            })
            .transform([&Buffer] { return std::move(Buffer); });
    };
    return Device
        .CreateBuffer(Format("{}/{}", Base, BufferName),
                      RHIBufferDesc{
                          .SizeBytes   = static_cast<Uint64>(Data.size_bytes()),
                          .Usage       = Usage | RHIBufferUsage::Storage,
                          .MemoryUsage = RHIMemoryUsage::GpuOnly,
                          .Lifetime    = RHILifetime::Persistent,
                      })
        .transform_error([DiagnosticName](const ErrorMessage& Error) {
            return Error.Append(Format("GeometryUploader: {} buffer creation failed", DiagnosticName));
        })
        .and_then(Upload);
}

/// @brief Queue a vertex attribute stream with storage usage for attribute reads.
[[nodiscard]] auto CreateAttributeBuffer(StringView Base, StringView Name, std::span<const std::byte> Data)
    -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> {
    return CreateGeometryBuffer(Base, Name, Name, RHIBufferUsage::Vertex, Data);
}

[[nodiscard]] auto GeometryUploader::UploadBuffers(GeometryRecord& Record) -> std::expected<void, ErrorMessage> {
    if (Record.Positions.empty() || Record.Indices.empty())
        return std::unexpected(
            ErrorMessage(Format("GeometryUploader: '{}' has no CPU geometry to upload", Record.Name)));

    const auto Base = Format("Geometry/{}", Record.Name.empty() ? String{"Unnamed"} : Record.Name);

    auto Position = CreateAttributeBuffer(Base, "Position", std::as_bytes(std::span{Record.Positions}));
    if (!Position)
        return std::unexpected(std::move(Position.error()));
    auto Normal = CreateAttributeBuffer(Base, "Normal", std::as_bytes(std::span{Record.Normals}));
    if (!Normal)
        return std::unexpected(std::move(Normal.error()));

    RHIRef<RHIBuffer> Tangent = nullptr;
    if (Record.HasTangents && !Record.Tangents.empty()) {
        auto Result = CreateAttributeBuffer(Base, "Tangent", std::as_bytes(std::span{Record.Tangents}));
        if (!Result)
            return std::unexpected(std::move(Result.error()));
        Tangent = std::move(*Result);
    }

    RHIRef<RHIBuffer> TexCoord = nullptr;
    if (Record.HasUV0 && !Record.UVs.empty()) {
        auto Result = CreateAttributeBuffer(Base, "TexCoord", std::as_bytes(std::span{Record.UVs}));
        if (!Result)
            return std::unexpected(std::move(Result.error()));
        TexCoord = std::move(*Result);
    }

    auto Index =
        CreateGeometryBuffer(Base, "Index", "index", RHIBufferUsage::Index, std::as_bytes(std::span{Record.Indices}));
    if (!Index)
        return std::unexpected(std::move(Index.error()));

    Record.PositionBuffer        = std::move(*Position);
    Record.NormalBuffer          = std::move(*Normal);
    Record.TangentBuffer         = std::move(Tangent);
    Record.TexCoordBuffer        = std::move(TexCoord);
    Record.IndexBuffer           = std::move(*Index);
    Record.VertexCount           = Record.Positions.size();
    Record.PositionStride        = sizeof(Record.Positions[0]);
    Record.IndexCount            = Record.Indices.size();
    Record.BufferUploadRequested = true;

    // UploadBuffer snapshots the bytes at the call site, so the CPU streams are no longer needed.
    // UploadBlas reads IndexCount, not Indices. Move-assigning {} releases the backing storage.
    Record.Positions = {};
    Record.Normals   = {};
    Record.Tangents  = {};
    Record.UVs       = {};
    Record.Indices   = {};
    return {};
}

[[nodiscard]] auto GeometryUploader::UploadVertexInputDefaults(GeometryRecord& Record)
    -> std::expected<void, ErrorMessage> {
    const bool NeedsTangent  = !Record.HasTangents && !Record.TangentBuffer;
    const bool NeedsTexCoord = !Record.HasUV0 && !Record.TexCoordBuffer;
    if ((NeedsTangent || NeedsTexCoord) && Record.VertexCount == 0) {
        return std::unexpected(ErrorMessage("GeometryUploader: default attributes require a vertex count"));
    }

    const auto Base = Format("Geometry/{}", Record.Name.empty() ? String{"Unnamed"} : Record.Name);
    if (NeedsTangent) {
        const std::vector<hlslpp::interop::float4> Defaults(
            Record.VertexCount, hlslpp::interop::float4{hlslpp::float4{1.0f, 0.0f, 0.0f, 1.0f}});
        auto Result = CreateAttributeBuffer(Base, "Tangent", std::as_bytes(std::span{Defaults}));
        if (!Result) {
            return std::unexpected(std::move(Result.error()));
        }
        Record.TangentBuffer = std::move(*Result);
    }
    if (NeedsTexCoord) {
        const std::vector<hlslpp::interop::float2> Defaults(Record.VertexCount,
                                                            hlslpp::interop::float2{hlslpp::float2{0.0f, 0.0f}});
        auto Result = CreateAttributeBuffer(Base, "TexCoord", std::as_bytes(std::span{Defaults}));
        if (!Result) {
            return std::unexpected(std::move(Result.error()));
        }
        Record.TexCoordBuffer = std::move(*Result);
    }
    return {};
}

[[nodiscard]] auto GeometryUploader::UploadBlas(GeometryRecord& Record) -> std::expected<void, ErrorMessage> {
    // Ray-tracing gate: a BLAS needs at least one complete triangle. A geometry failing it is excluded
    // exactly once — BlasRequested stays set while Record.Blas stays null — so it never joins the pending
    // build batch and stays invisible to ray tracing; raster rendering is unaffected. Downstream the
    // Vulkan batch trusts this gate by comment instead of re-validating or asserting. Note: reads
    // IndexCount, not Indices — the CPU streams are released once the buffer stage succeeds.
    if (Record.IndexCount == 0 || Record.IndexCount % 3 != 0) {
        LogWarning("GeometryUploader: '{}' has no complete triangles; excluded from ray tracing BLAS builds",
                   Record.Name.empty() ? String{"Unnamed"} : Record.Name);
        Record.BlasRequested = true;
        return {};
    }
    const RHIBottomLevelAccelerationStructureDesc BlasDesc{
        .VertexBufferRef = Record.PositionBuffer,
        .IndexBufferRef  = Record.IndexBuffer,
        .VertexCount     = Record.VertexCount,
        .VertexStride    = Record.PositionStride,
        .IndexCount      = Record.IndexCount,
    };
    auto&      Device = RHIRenderDevice::Get();
    const auto Build  = [&](RHIRef<RHIBottomLevelAccelerationStructure> Blas)
        -> std::expected<RHIRef<RHIBottomLevelAccelerationStructure>, ErrorMessage> {
        // Frame-affined build task: the BLAS batch records at frame start, after the upload batch that lands
        // this geometry's buffers.
        return Device.BuildBlas(Blas)
            .transform_error([&Record](const ErrorMessage& Error) {
                return Error.Append(Format("GeometryUploader: BLAS build enqueue failed for '{}'", Record.Name));
            })
            .transform([&Blas] { return std::move(Blas); });
    };
    auto Blas = Device
                    .CreateBottomLevelAccelerationStructure(
                        Format("BLAS/Geometry/{}", Record.Name.empty() ? String{"Unnamed"} : Record.Name), BlasDesc)
                    .transform_error([&Record](const ErrorMessage& Error) {
                        return Error.Append(Format("GeometryUploader: BLAS allocation failed for '{}'", Record.Name));
                    })
                    .and_then(Build);
    if (!Blas)
        return std::unexpected(std::move(Blas.error()));

    Record.Blas          = std::move(*Blas);
    Record.BlasRequested = true;
    return {};
}

} // namespace SoulEngine
