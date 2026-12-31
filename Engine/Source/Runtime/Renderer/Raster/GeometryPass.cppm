export module Renderer.Raster.GeometryPass;

import Core;
import RHI;
import RenderGraph;

import std;

namespace SoulEngine {

/// @brief Writes the raster GBuffer with vertex pulling and indirect draws.
export class VertexPullingGeometryPass {
  public:
    static constexpr StringView  Name = "VertexPullingGeometryPass";
    static constexpr RHIPassType Type = RHIPassType::Graphics;

    /// @brief Describes the pipeline built asynchronously on the first required use.
    [[nodiscard]] static auto BuildPipelineRequest() -> GraphicsPipelineRequest;

    /// @brief The pass's resource declaration.
    ///
    /// The Parameter IS the resource declaration: each view declares its role and access here; the wiring
    /// site assigns identities only. The remaining fields are passthrough (bindless table, samplers, draw
    /// count).
    struct Parameter {
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> Albedo;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> Normal;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> MaterialId;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> EntityId;
        RGTextureView<RHITextureUsage::DepthStencil, RHIAccess::Write> Depth;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         InstanceBuffer;
        RGBufferView<RHIBufferUsage::Indirect, RHIAccess::Read>        IndirectBuffer;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         GeometryBuffer;
        /// @brief Buffers accessed through GPU addresses in the geometry table.
        std::vector<RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read, RHISyncStage::VertexShader>>
                                                                GeometryStreams = {};
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>  MaterialBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read> FrameBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read> ViewBuffer;
        RHIRef<RHISampler>                                      LinearSampler      = nullptr;
        RHIRef<RHISampler>                                      AnisotropicSampler = nullptr;
        Uint32                                                  DrawCount          = 0;
    };

    /// @brief Resolves the GBuffer attachments and clear values shared by raster geometry passes.
    [[nodiscard]] static auto BuildAttachments(const Parameter& Params) -> RHIGraphicsAttachments;

    /// @brief Binds the shared resources and geometry address table for vertex pulling.
    [[nodiscard]] static auto BuildBindings(const Parameter& Params) -> RHIShaderBindings;

    /// @brief Records indirect draws for the visible geometry groups.
    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHIGraphicsCommandList, ErrorMessage>;
};

/// @brief Writes the raster GBuffer with fixed-function vertex fetch and CPU-supplied indexed draws.
export class VertexInputGeometryPass {
  public:
    static constexpr StringView  Name        = "VertexInputGeometryPass";
    static constexpr RHIPassType Type        = RHIPassType::Graphics;
    static constexpr Uint32      StreamCount = 4;

    /// @brief CPU draw arguments for one group of instances sharing a mesh.
    struct Draw {
        Uint32 IndexCount    = 0;
        Uint32 InstanceCount = 0;
        Uint32 FirstInstance = 0;
    };

    /// @brief Graph resources and draw arguments ordered by geometry group.
    struct Parameter {
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write>     Albedo;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write>     Normal;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write>     MaterialId;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write>     EntityId;
        RGTextureView<RHITextureUsage::DepthStencil, RHIAccess::Write>     Depth;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>             InstanceBuffer;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>             MaterialBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>            FrameBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>            ViewBuffer;
        std::vector<RGBufferView<RHIBufferUsage::Vertex, RHIAccess::Read>> VertexBuffers = {};
        std::vector<RGBufferView<RHIBufferUsage::Index, RHIAccess::Read>>  IndexBuffers  = {};
        std::vector<Draw>                                                  Draws         = {};
        RHIRef<RHISampler>                                                 LinearSampler = nullptr;
    };

    /// @brief Selects fixed-function offsets and formats for the scene mesh streams.
    [[nodiscard]] static auto BuildPipelineRequest() -> GraphicsPipelineRequest;

    /// @brief Resolves the same GBuffer targets and clear values used by vertex pulling.
    [[nodiscard]] static auto BuildAttachments(const Parameter& Params) -> RHIGraphicsAttachments;

    /// @brief Resolves the resources shared with the existing raster material shaders.
    [[nodiscard]] static auto BuildBindings(const Parameter& Params) -> RHIShaderBindings;

    /// @brief Records a direct indexed draw per geometry group.
    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHIGraphicsCommandList, ErrorMessage>;
};

} // namespace SoulEngine
