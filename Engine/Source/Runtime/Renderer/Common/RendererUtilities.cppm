module;

#include <cstddef>
#include <hlsl++.h>

export module Renderer.Common.Utilities;

import Core;
import Material;
import RHI;
import Scene;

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
    /// The first call queues the base buffers. NeedVertexInput fills missing tangent and texcoord streams
    /// with defaults. NeedBLAS queues the BLAS once the base buffers are Ready. Flags and buffer refs track
    /// completed steps so a later call can retry failures.
    [[nodiscard]] auto Upload(GeometryRecord& Record, bool NeedBLAS, bool NeedVertexInput = false)
        -> std::expected<void, ErrorMessage>;

  private:
    /// Queue vertex/index buffer creation. Failures leave the flag unset so a later frame retries.
    [[nodiscard]] static auto UploadBuffers(GeometryRecord& Record) -> std::expected<void, ErrorMessage>;

    /// @brief Uploads default values for the optional streams needed by VertexInput.
    [[nodiscard]] static auto UploadVertexInputDefaults(GeometryRecord& Record) -> std::expected<void, ErrorMessage>;

    /// @brief Create and materialize the geometry-owned static BLAS and enqueue its build through BuildBlas.
    ///
    /// Caller guarantees the buffers are Ready. Failures leave the flag unset so a later frame retries.
    [[nodiscard]] static auto UploadBlas(GeometryRecord& Record) -> std::expected<void, ErrorMessage>;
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
