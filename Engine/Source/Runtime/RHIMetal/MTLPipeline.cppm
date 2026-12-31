module;

#include <Metal/Metal.hpp>

export module RHIMetal.Pipeline;

import Core;
import RHI;
import std;
import Shader;
import RHIMetal.Shader;
import RHIMetal.FrameContext;
import RHIMetal.Binding;

namespace SoulEngine {

/// @brief Immutable raster state compiled on a worker and referenced by RHI draw packets.
export class MetalGraphicsPipeline final : public RHIGraphicsPipeline {
  public:
    /// @brief Adopt the linked stages and fixed function objects.
    MetalGraphicsPipeline(StringView                              Name,
                          MetalStage                              Vertex,
                          MetalStage                              Fragment,
                          NS::SharedPtr<MTL::RenderPipelineState> Pipeline,
                          NS::SharedPtr<MTL::DepthStencilState>   Depth,
                          const RHIGraphicsPipelineState&         State);

    /// @brief Compile the linked stages against the pass's exact attachment formats.
    [[nodiscard]] static auto Create(const RHIGraphicsPipelineDesc& Desc, MTL::Device& Device, StringView Name)
        -> std::expected<RHIRef<RHIGraphicsPipeline>, ErrorMessage>;

    /// @brief Bind the pass resources and execute draws against the selected attachments.
    [[nodiscard]] auto Encode(MetalFrameContext&            Frame,
                              MTL4::RenderCommandEncoder&   Encoder,
                              const RHIGraphicsPassPayload& Pass,
                              const RHIBarrierList&         Prologue,
                              MetalTextureHeap&             Heap) const -> std::expected<void, ErrorMessage>;

  private:
    MetalStage                              m_Vertex;
    MetalStage                              m_Fragment;
    NS::SharedPtr<MTL::RenderPipelineState> m_Pipeline;
    NS::SharedPtr<MTL::DepthStencilState>   m_Depth;
    RHIGraphicsPipelineState                m_State;
};

/// @brief Immutable compute pipeline built on a worker and dispatched by the RHI thread.
export class MetalComputePipeline final : public RHIComputePipeline {
  public:
    /// @brief Adopt a compiled function and matching state.
    MetalComputePipeline(StringView Name, MetalStage Stage, NS::SharedPtr<MTL::ComputePipelineState> State);

    /// @brief Compile the compute entry point and validate the reflected group size.
    [[nodiscard]] static auto Create(const RHIComputePipelineDesc& Desc, MTL::Device& Device, StringView Name)
        -> std::expected<RHIRef<RHIComputePipeline>, ErrorMessage>;

    /// @brief Dispatch all workgroups in order with the pass bindings.
    [[nodiscard]] auto Encode(MetalFrameContext& Frame, const RHIComputePassPayload& Pass, MetalTextureHeap& Heap) const
        -> std::expected<void, ErrorMessage>;

  private:
    MetalStage                               m_Stage;
    NS::SharedPtr<MTL::ComputePipelineState> m_State;
};

} // namespace SoulEngine
