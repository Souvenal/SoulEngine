module;

#include <Metal/Metal.hpp>
#include <spirv_cross/spirv_cross_c.h>

module RHIMetal.RenderDevice:Compute;

import Core;
import RHI;
import Shader;
import std;
import RHIMetal.FrameContext;
import RHIMetal.Types;
import :Shader;
import :Bindings;

namespace SoulEngine {

/// @brief Immutable compute pipeline built on a worker and dispatched by the RHI thread.
class MetalComputePipeline final : public RHIComputePipeline {
  public:
    /// @brief Adopt a compiled function and matching state.
    MetalComputePipeline(StringView Name, MetalStage Stage, NS::SharedPtr<MTL::ComputePipelineState> State)
        : RHIComputePipeline(String(Name)), m_Stage(std::move(Stage)), m_State(std::move(State)) {}

    /// @brief Compile the compute entry point and validate the reflected group size.
    [[nodiscard]] static auto Create(const RHIComputePipelineDesc& Desc, MTL::Device& Device, StringView Name)
        -> std::expected<RHIRef<RHIComputePipeline>, ErrorMessage> {
        auto        Pool    = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        const auto& Program = Desc.Program;
        auto        Stage   = CompileMetalStage(Device,
                                                Program.Code,
                                                Program.ComputeEntryPointName,
                                                SpvExecutionModelGLCompute,
                                                Program.Reflection,
                                                Desc.State.SpecializationConstants);
        if (!Stage)
            return std::unexpected(Stage.error().Append(String(Name)));
        NS::Error* Error = nullptr;
        auto       State = NS::TransferPtr(Device.newComputePipelineState(Stage->Function.get(), &Error));
        if (!State)
            return std::unexpected(
                ErrorMessage(Error ? Error->localizedDescription()->utf8String() : "Metal compute pipeline failed"));
        const auto Size = Stage->Threads;
        if (Size.width * Size.height * Size.depth > State->maxTotalThreadsPerThreadgroup())
            return std::unexpected(ErrorMessage("Metal compute threadgroup exceeds device limits"));
        return PublishMetalResource<RHIComputePipeline>(
            std::make_unique<MetalComputePipeline>(Name, std::move(*Stage), std::move(State)));
    }

    /// @brief Dispatch all workgroups in order with the pass bindings.
    [[nodiscard]] auto Encode(MetalFrameContext& Frame, const RHIComputePassPayload& Pass, MetalTextureHeap& Heap) const
        -> std::expected<void, ErrorMessage> {
        auto* Encoder = Frame.Command->computeCommandEncoder();
        if (!Encoder)
            return std::unexpected(ErrorMessage("Metal compute encoder unavailable"));
        SynchronizeMetal(*Encoder, MTL::StageDispatch);
        Encoder->setComputePipelineState(Frame.Use(m_State.get()));
        auto Result = BindMetalStage(Frame, *Frame.Compute.get(), m_Stage, Pass.Bindings, Heap);
        if (Result) {
            Encoder->setArgumentTable(Frame.Compute.get());
            bool First = true;
            for (const auto& Op : Pass.Commands.GetCommands()) {
                if (!First)
                    Encoder->barrierAfterEncoderStages(
                        MTL::StageDispatch, MTL::StageDispatch, MTL4::VisibilityOptionDevice);
                First           = false;
                const auto& Cmd = std::get<RHIDispatchCmd>(Op);
                Encoder->dispatchThreadgroups(MTL::Size::Make(Cmd.GroupCountX, Cmd.GroupCountY, Cmd.GroupCountZ),
                                              m_Stage.Threads);
            }
        }
        Encoder->endEncoding();
        return Result;
    }

  private:
    MetalStage                               m_Stage;
    NS::SharedPtr<MTL::ComputePipelineState> m_State;
};

} // namespace SoulEngine
