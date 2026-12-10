export module Renderer.Raster.VertexInputGeometryPass;

import Core;
import RenderGraph;
import Renderer.Raster.GeometryPass;
import RHI;
import std;

namespace SoulEngine {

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
