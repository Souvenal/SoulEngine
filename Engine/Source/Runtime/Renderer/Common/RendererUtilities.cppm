module;

#include <cstddef>
#include <hlsl++.h>

export module Renderer.Common.Utilities;

import Core;
import Material;
import RHI;
import Scene;
import magic_enum;

import std;

namespace SoulEngine {

/// @brief Resolve completed global bindless indices and enqueue missing textures for the next RHI frame.
export [[nodiscard]] auto ResolveBindlessTextureIndices(std::span<const RHIRef<RHITexture>> Textures)
    -> std::expected<std::unordered_map<Uint64, Uint32>, ErrorMessage>;

/// @brief Shared frame constant-buffer ABI used by every renderer.
export struct alignas(16) RendererFrameConstants {
    Float32 Time          = 0.0f;
    Float32 ExposureEV100 = 15.0f;
    Uint32  LightCount    = 0;
};
static_assert(sizeof(RendererFrameConstants) == 16);
static_assert(offsetof(RendererFrameConstants, Time) == 0);
static_assert(offsetof(RendererFrameConstants, ExposureEV100) == 4);
static_assert(offsetof(RendererFrameConstants, LightCount) == 8);

/// @brief Shared view constant-buffer ABI used by every renderer.
export struct alignas(16) RendererViewConstants {
    /// @brief Build the shared view constants from an immutable camera record.
    explicit RendererViewConstants(const CameraViewRecord& View)
        : ViewProjection(View.ViewProjection),
          ViewProjectionInverse(hlslpp::inverse(View.ViewProjection)),
          CameraPosition(hlslpp::interop::float4{
              hlslpp::float4{View.CameraPosition.x, View.CameraPosition.y, View.CameraPosition.z, 1.0f}}),
          ViewportSize(hlslpp::interop::float2{
              hlslpp::float2{static_cast<Float32>(View.GetWidth()), static_cast<Float32>(View.GetHeight())}}) {}

    alignas(16) hlslpp::float4x4 ViewProjection        = hlslpp::float4x4::identity();
    alignas(16) hlslpp::float4x4 ViewProjectionInverse = hlslpp::float4x4::identity();
    alignas(16) hlslpp::interop::float4 CameraPosition = hlslpp::interop::float4{
        hlslpp::float4{0.0f, 0.0f, 0.0f, 1.0f}};
    hlslpp::interop::float2 ViewportSize = hlslpp::interop::float2{hlslpp::float2{0.0f, 0.0f}};
};
static_assert(sizeof(RendererViewConstants) == 160);
static_assert(offsetof(RendererViewConstants, ViewProjection) == 0);
static_assert(offsetof(RendererViewConstants, ViewProjectionInverse) == 64);
static_assert(offsetof(RendererViewConstants, CameraPosition) == 128);
static_assert(offsetof(RendererViewConstants, ViewportSize) == 144);

/// @brief Build the shared transient GPU light table from scene records.
export [[nodiscard]] auto BuildLightGpuData(std::span<const LightRecord> Lights) -> std::vector<LightRecord::GpuData>;

/// @brief Renderer-side authority for GeometryRecord GPU residency.
///
/// Lazy upload: the Scene loader fills CPU data only. One uploader instance per renderer is the sole writer
/// of its records' GPU state, and Upload is its single mutation entry point: staged, idempotent, and meant to
/// be called once per frame while `IsUploadRequested(NeedBLAS)` is false. Queries live on the record itself
/// (IsUploadRequested / IsReadyOnGpu); mutation is never a member operation.
///
/// Buffers are created and uploaded on the first call: CreateBuffer is a synchronous pure allocation (Ready
/// at return, device address bakable) and UploadBuffer hands the bytes to a frame-affined RHI task whose
/// copies land in the frame-start upload batch — the record is drawable from the same frame. The BLAS follows
/// once the buffers are Ready (the BLAS descriptor bakes their device addresses). A deferred stage is normal
/// progress, not an error; the caller retries next frame. A failed stage leaves its flag unset, so the next
/// call re-attempts exactly that stage.
///
/// The BLAS stage creates and materializes the descriptor (synchronously — VMA and the device-level calls are
/// thread-safe) and enqueues its build through BuildBlas in the same step, guarded by BlasRequested so each
/// BLAS is built exactly once. The build task is frame-affined: the device records the whole BLAS batch at
/// the start of the frame's execution, after the upload batch.
export class GeometryUploader {
  public:
    GeometryUploader() = default;

    /// @brief Issue the outstanding upload stages for a record.
    ///
    /// Buffers are queued on the first call; the BLAS stage (descriptor creation + pending-build batch entry,
    /// one step) follows once the buffers are Ready and NeedBLAS is set. Each stage checks its own flag, so a
    /// fully-requested record is a silent no-op; failures leave the stage's flag unset for the next call to
    /// retry. NeedVertexInput materializes missing tangent and texcoord streams with default attribute
    /// values.
    [[nodiscard]] auto Upload(GeometryRecord& Record, bool NeedBLAS, bool NeedVertexInput = false)
        -> std::expected<void, ErrorMessage> {
        if (!Record.BufferUploadRequested)
            if (auto R = UploadBuffers(Record); !R)
                return R;

        if (NeedVertexInput) {
            if (auto R = UploadVertexInputDefaults(Record); !R) {
                return R;
            }
        }
        if (NeedBLAS && !Record.BlasRequested && Record.IsReadyOnGpu(false))
            if (auto R = UploadBlas(Record); !R)
                return R;

        return {};
    }

  private:
    /// @brief Creates a GPU attribute stream and queues its bytes for the frame upload.
    [[nodiscard]] static auto
    CreateAttributeBuffer(StringView Base, StringView AttributeName, std::span<const std::byte> Data)
        -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> {
        auto& Device = RHIRenderDevice::Get();
        auto  Result = Device.CreateBuffer(Format("{}/{}", Base, AttributeName),
                                           RHIBufferDesc{
                                               .SizeBytes   = static_cast<Uint64>(Data.size_bytes()),
                                               .Usage       = RHIBufferUsage::Vertex | RHIBufferUsage::Storage,
                                               .MemoryUsage = RHIMemoryUsage::GpuOnly,
                                               .Lifetime    = RHILifetime::Persistent,
                                           });
        if (!Result) {
            return std::unexpected(
                Result.error().Append(Format("GeometryUploader: {} buffer creation failed", AttributeName)));
        }
        if (auto R = Device.UploadBuffer(*Result, Data); !R) {
            return std::unexpected(
                R.error().Append(Format("GeometryUploader: {} buffer upload failed", AttributeName)));
        }
        return std::move(*Result);
    }

    /// Queue vertex/index buffer creation. Failures leave the flag unset so a later frame retries.
    [[nodiscard]] static auto UploadBuffers(GeometryRecord& Record) -> std::expected<void, ErrorMessage> {
        if (Record.Positions.empty() || Record.Indices.empty())
            return std::unexpected(
                ErrorMessage(Format("GeometryUploader: '{}' has no CPU geometry to upload", Record.Name)));

        auto&      Device = RHIRenderDevice::Get();
        const auto Base   = Format("Geometry/{}", Record.Name.empty() ? String{"Unnamed"} : Record.Name);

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

        auto Index = Device.CreateBuffer(Format("{}/Index", Base),
                                         RHIBufferDesc{
                                             .SizeBytes   = static_cast<Uint64>(Record.Indices.size() * sizeof(Uint32)),
                                             .Usage       = RHIBufferUsage::Index | RHIBufferUsage::Storage,
                                             .MemoryUsage = RHIMemoryUsage::GpuOnly,
                                             .Lifetime    = RHILifetime::Persistent,
                                         });
        if (!Index)
            return std::unexpected(Index.error().Append("GeometryUploader: index buffer creation failed"));
        if (auto R = Device.UploadBuffer(*Index, std::as_bytes(std::span{Record.Indices})); !R)
            return std::unexpected(R.error().Append("GeometryUploader: index buffer upload failed"));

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

    /// @brief Uploads default values for the optional streams needed by VertexInput.
    [[nodiscard]] static auto UploadVertexInputDefaults(GeometryRecord& Record) -> std::expected<void, ErrorMessage> {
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

    /// @brief Create and materialize the geometry-owned static BLAS and enqueue its build through BuildBlas.
    ///
    /// Caller guarantees the buffers are Ready. Failures leave the flag unset so a later frame retries.
    [[nodiscard]] static auto UploadBlas(GeometryRecord& Record) -> std::expected<void, ErrorMessage> {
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
        auto Blas = RHIRenderDevice::Get().CreateBottomLevelAccelerationStructure(
            Format("BLAS/Geometry/{}", Record.Name.empty() ? String{"Unnamed"} : Record.Name), BlasDesc);
        if (!Blas)
            return std::unexpected(
                Blas.error().Append(Format("GeometryUploader: BLAS allocation failed for '{}'", Record.Name)));

        // Frame-affined build task: the BLAS batch records at frame start, after the upload batch that lands
        // this geometry's buffers.
        if (auto R = RHIRenderDevice::Get().BuildBlas(*Blas); !R)
            return std::unexpected(
                R.error().Append(Format("GeometryUploader: BLAS build enqueue failed for '{}'", Record.Name)));

        Record.Blas          = std::move(*Blas);
        Record.BlasRequested = true;
        return {};
    }
};

/// @brief Per-frame renderer-neutral GPU table bundle built from the
/// renderer-filtered InstanceRecord values.
///
/// Holds shared GPU-ABI tables (instances, geometries, materials, lights) and three per-geometry columns:
/// GeometryIndexCounts (from the RHI index buffer, used by raster command derivation), GeometryBuffers
/// (attribute/index refs for raster graph construction), and GeometryBlas (geometry BLAS refs for RT TLAS;
/// null on raster). Lights are baked once per frame and shared by every view.
///
/// Create is pure table building — upload and readiness gating are the renderer's own filter step ahead of
/// it. Instance order is canonical: sorted by GeometryID, so the raster draw grouping and the RT TLAS slot
/// order follow the same sequence. Material slot 0 is always the default entry. Geometry and material are
/// deliberately unbound here: the material is resolved through the instance record, never through the
/// geometry.
export struct SceneGpuData {
    /// @brief Geometry buffer refs aligned with GeometryID, built on Render and used for RHI recording.
    struct GeometryBufferRefs {
        RHIRef<RHIBuffer> PositionBuffer = nullptr;
        RHIRef<RHIBuffer> NormalBuffer   = nullptr;
        RHIRef<RHIBuffer> TangentBuffer  = nullptr;
        RHIRef<RHIBuffer> TexCoordBuffer = nullptr;
        RHIRef<RHIBuffer> IndexBuffer    = nullptr;
    };

    std::vector<InstanceRecord::GpuData>                     InstanceRecords     = {};
    std::vector<GeometryRecord::GpuData>                     GeometryRecords     = {};
    std::vector<MaterialRecord::GpuData>                     MaterialRecords     = {};
    std::vector<LightRecord::GpuData>                        LightRecords        = {};
    std::vector<Uint32>                                      GeometryIndexCounts = {};
    std::vector<GeometryBufferRefs>                          GeometryBuffers     = {};
    std::vector<RHIRef<RHIBottomLevelAccelerationStructure>> GeometryBlas        = {};

    [[nodiscard]] static auto Create(std::span<const InstanceRecord>           Instances,
                                     std::span<const LightRecord>              Lights,
                                     const std::unordered_map<Uint64, Uint32>& TextureIndices) -> SceneGpuData {
        SceneGpuData                                      Result      = {};
        std::unordered_map<const GeometryRecord*, Uint32> GeometryIDs = {};
        std::unordered_map<const MaterialRecord*, Uint32> MaterialIDs = {};
        GeometryIDs.reserve(Instances.size());
        MaterialIDs.reserve(Instances.size());
        Result.InstanceRecords.reserve(Instances.size());
        // Deferred lighting samples material index 0 even for an empty scene.
        Result.MaterialRecords.emplace_back(MaterialRecord::GpuData{});
        Result.LightRecords = BuildLightGpuData(Lights);

        for (const auto& SourceInstance : Instances) {
            // The renderer's filter step guarantees a non-null, GPU-ready geometry on every instance it
            // accepts.
            auto&       Geometry    = *SourceInstance.Geometry;
            const auto* GeometryPtr = std::addressof(Geometry);
            const auto [It, Inserted] =
                GeometryIDs.emplace(GeometryPtr, static_cast<Uint32>(Result.GeometryRecords.size()));
            const auto GeometryID = It->second;
            if (Inserted) {
                Result.GeometryRecords.emplace_back(Geometry.BuildGpuData());
                Result.GeometryIndexCounts.emplace_back(static_cast<Uint32>(Geometry.IndexCount));
                Result.GeometryBuffers.emplace_back(GeometryBufferRefs{
                    .PositionBuffer = Geometry.PositionBuffer,
                    .NormalBuffer   = Geometry.NormalBuffer,
                    .TangentBuffer  = Geometry.TangentBuffer,
                    .TexCoordBuffer = Geometry.TexCoordBuffer,
                    .IndexBuffer    = Geometry.IndexBuffer,
                });
                Result.GeometryBlas.emplace_back(Geometry.Blas);
            }
            Uint32 MaterialID = 0;
            if (SourceInstance.Material) {
                const auto* Record = std::addressof(*SourceInstance.Material);
                if (Record->HasUnresolvedBindlessTextures(TextureIndices))
                    continue;
                const auto [MaterialIt, MaterialInserted] =
                    MaterialIDs.emplace(Record, static_cast<Uint32>(Result.MaterialRecords.size()));
                MaterialID = MaterialIt->second;
                if (MaterialInserted) {
                    Result.MaterialRecords.emplace_back(Record->BuildGpuData(TextureIndices));
                }
            }
            Result.InstanceRecords.emplace_back(SourceInstance.BuildGpuData(GeometryID, MaterialID));
        }

        std::ranges::sort(Result.InstanceRecords,
                          [](const auto& Lhs, const auto& Rhs) { return Lhs.GeometryID < Rhs.GeometryID; });

        return Result;
    }
};

} // namespace SoulEngine
