module;

#include <Metal/Metal.hpp>

module RHIMetal.Pipeline;

import Core;
import RHI;
import std;
import Shader;
import RHIMetal.Shader;
import RHIMetal.FrameContext;
import RHIMetal.Binding;
import RHIMetal.Types;
import RHIMetal.Buffer;

namespace SoulEngine {

/// @brief Map RHI blend factors to Metal's source and destination terms.
[[nodiscard]] auto MetalBlend(RHIBlendFactor Factor) -> MTL::BlendFactor {
    constexpr std::array Factors{MTL::BlendFactorZero,
                                 MTL::BlendFactorOne,
                                 MTL::BlendFactorSourceColor,
                                 MTL::BlendFactorOneMinusSourceColor,
                                 MTL::BlendFactorDestinationColor,
                                 MTL::BlendFactorOneMinusDestinationColor,
                                 MTL::BlendFactorSourceAlpha,
                                 MTL::BlendFactorOneMinusSourceAlpha,
                                 MTL::BlendFactorDestinationAlpha,
                                 MTL::BlendFactorOneMinusDestinationAlpha};
    return Factors[std::to_underlying(Factor)];
}

/// @brief Match reflected locations to source semantics and reserve separate vertex buffer slots.
[[nodiscard]] auto MetalVertexLayout(const RHIVertexInputLayoutDesc& Layout, const ShaderReflection& Reflection)
    -> std::expected<NS::SharedPtr<MTL::VertexDescriptor>, ErrorMessage> {
    auto Descriptor = NS::TransferPtr(MTL::VertexDescriptor::alloc()->init());
    if (Layout.Bindings.size() > MetalHeapSlot - MetalVertexBase)
        return std::unexpected(ErrorMessage("Too many Metal vertex streams"));
    for (const auto& Input : Reflection.VertexInputs) {
        if (!Input.Location || *Input.Location >= 31)
            return std::unexpected(ErrorMessage("Missing or invalid vertex attribute location"));
        auto* Attribute = Descriptor->attributes()->object(*Input.Location);
        for (Uint32 I = 0; I < Layout.Bindings.size(); ++I) {
            const auto& Binding = Layout.Bindings[I];
            for (const auto& Attr : Binding.Attributes) {
                if (Input.SemanticName != Attr.SemanticName || Input.SemanticIndex != Attr.SemanticIndex)
                    continue;
                MTL::VertexFormat Format = MTL::VertexFormatInvalid;
                switch (Attr.Format) {
                case RHIFormat::R32G32B32A32_SFLOAT:
                    Format = MTL::VertexFormatFloat4;
                    break;
                case RHIFormat::R32G32B32_SFLOAT:
                    Format = MTL::VertexFormatFloat3;
                    break;
                case RHIFormat::R32G32_SFLOAT:
                    Format = MTL::VertexFormatFloat2;
                    break;
                case RHIFormat::R32_SFLOAT:
                    Format = MTL::VertexFormatFloat;
                    break;
                case RHIFormat::R32_UINT:
                    Format = MTL::VertexFormatUInt;
                    break;
                default:
                    return std::unexpected(ErrorMessage("Unsupported Metal vertex format"));
                }
                const auto Bytes = Attr.Format == RHIFormat::R32G32B32_SFLOAT ? 12 : GetMetalFormat(Attr.Format).Bytes;
                if (Attribute->format() != MTL::VertexFormatInvalid || Uint64(Attr.Offset) + Bytes > Binding.Stride ||
                    Bytes != Input.ValueType.ColumnCount * 4 ||
                    Input.ValueType.ScalarType !=
                        (Attr.Format == RHIFormat::R32_UINT ? ShaderScalarType::Uint32 : ShaderScalarType::Float32))
                    return std::unexpected(
                        ErrorMessage(SoulEngine::Format("Incompatible Metal attribute '{}'", Attr.SemanticName)));
                Attribute->setBufferIndex(MetalVertexBase + I);
                Attribute->setFormat(Format);
                Attribute->setOffset(Attr.Offset);
                auto* Stream = Descriptor->layouts()->object(MetalVertexBase + I);
                Stream->setStride(Binding.Stride);
                Stream->setStepFunction(Binding.IsPerInstance ? MTL::VertexStepFunctionPerInstance
                                                              : MTL::VertexStepFunctionPerVertex);
            }
        }
        if (Attribute->format() == MTL::VertexFormatInvalid)
            return std::unexpected(ErrorMessage(Format("Missing vertex attribute '{}'", Input.SemanticName)));
    }
    return Descriptor;
}

MetalGraphicsPipeline::MetalGraphicsPipeline(StringView                              Name,
                                             MetalStage                              Vertex,
                                             MetalStage                              Fragment,
                                             NS::SharedPtr<MTL::RenderPipelineState> Pipeline,
                                             NS::SharedPtr<MTL::DepthStencilState>   Depth,
                                             const RHIGraphicsPipelineState&         State)
    : RHIGraphicsPipeline(String(Name)),
      m_Vertex(std::move(Vertex)),
      m_Fragment(std::move(Fragment)),
      m_Pipeline(std::move(Pipeline)),
      m_Depth(std::move(Depth)),
      m_State(State) {}

auto MetalGraphicsPipeline::Create(const RHIGraphicsPipelineDesc& Desc, MTL::Device& Device, StringView Name)
    -> std::expected<RHIRef<RHIGraphicsPipeline>, ErrorMessage> {
    auto        Pool  = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    const auto& State = Desc.State;
    if (State.ColorAttachments.size() > 8 || State.Topology != RHIPrimitiveTopology::TriangleList ||
        State.Rasterizer.LineWidth != 1)
        return std::unexpected(ErrorMessage("Unsupported Metal graphics state"));
    const auto& Program = Desc.Program;
    if (Program.Code.Target != ShaderTarget::SPIRV || Program.Code.Data.empty() ||
        Program.Code.Data.size() % sizeof(Uint32))
        return std::unexpected(ErrorMessage("Metal SPIRV-Cross path requires SPIR-V shader code"));
    std::vector<Uint32> CodeWords(Program.Code.Data.size() / sizeof(Uint32));
    std::memcpy(CodeWords.data(), Program.Code.Data.data(), Program.Code.Data.size());
    const std::span<const Uint32> Words(CodeWords);
    auto                          Vertex = CompileMetalStage(Device,
                                                             Words,
                                                             Program.VertexEntryPointName,
                                                             ShaderStage::Vertex,
                                                             Program.Reflection,
                                                             State.SpecializationConstants);
    if (!Vertex)
        return std::unexpected(Vertex.error().Append(String(Name)));
    auto Fragment = CompileMetalStage(Device,
                                      Words,
                                      Program.FragmentEntryPointName,
                                      ShaderStage::Fragment,
                                      Program.Reflection,
                                      State.SpecializationConstants,
                                      State.ColorAttachments);
    if (!Fragment)
        return std::unexpected(Fragment.error().Append(String(Name)));
    auto Descriptor = NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
    Descriptor->setVertexFunction(Vertex->Function.get());
    Descriptor->setFragmentFunction(Fragment->Function.get());
    if (!Program.Reflection.VertexInputs.empty()) {
        auto Layout = MetalVertexLayout(State.VertexInputLayout, Program.Reflection);
        if (!Layout)
            return std::unexpected(Layout.error().Append(String(Name)));
        Descriptor->setVertexDescriptor(Layout->get());
    }
    for (Uint32 I = 0; I < State.ColorAttachments.size(); ++I) {
        const auto& Color      = State.ColorAttachments[I];
        auto*       Attachment = Descriptor->colorAttachments()->object(I);
        Attachment->setPixelFormat(GetMetalFormat(Color.Format).Format);
        const auto& Blend = Color.Blend;
        if (Blend.BlendEnable) {
            Attachment->setBlendingEnabled(true);
            Attachment->setSourceRGBBlendFactor(MetalBlend(Blend.SrcColorBlendFactor));
            Attachment->setDestinationRGBBlendFactor(MetalBlend(Blend.DstColorBlendFactor));
            Attachment->setSourceAlphaBlendFactor(MetalBlend(Blend.SrcAlphaBlendFactor));
            Attachment->setDestinationAlphaBlendFactor(MetalBlend(Blend.DstAlphaBlendFactor));
            Attachment->setRgbBlendOperation(static_cast<MTL::BlendOperation>(Blend.ColorBlendOp));
            Attachment->setAlphaBlendOperation(static_cast<MTL::BlendOperation>(Blend.AlphaBlendOp));
        }
    }
    NS::SharedPtr<MTL::DepthStencilState> Depth;
    if (State.DepthFormat != RHIFormat::Unknown) {
        Descriptor->setDepthAttachmentPixelFormat(GetMetalFormat(State.DepthFormat).Format);
        auto DepthDesc = NS::TransferPtr(MTL::DepthStencilDescriptor::alloc()->init());
        DepthDesc->setDepthCompareFunction(State.DepthStencil.DepthTestEnable ? MTL::CompareFunctionLessEqual
                                                                              : MTL::CompareFunctionAlways);
        DepthDesc->setDepthWriteEnabled(State.DepthStencil.DepthWriteEnable);
        Depth = NS::TransferPtr(Device.newDepthStencilState(DepthDesc.get()));
        if (!Depth)
            return std::unexpected(ErrorMessage("Metal depth state creation failed"));
    }
    NS::Error* Error    = nullptr;
    auto       Pipeline = NS::TransferPtr(Device.newRenderPipelineState(Descriptor.get(), &Error));
    if (!Pipeline)
        return std::unexpected(ErrorMessage(Format(
            "Metal pipeline '{}': {}", Name, Error ? Error->localizedDescription()->utf8String() : "unknown error")));
    return PublishMetalResource<RHIGraphicsPipeline>(std::make_unique<MetalGraphicsPipeline>(
        Name, std::move(*Vertex), std::move(*Fragment), std::move(Pipeline), std::move(Depth), State));
}

auto MetalGraphicsPipeline::Encode(MetalFrameContext&            Frame,
                                   MTL4::RenderCommandEncoder&   Encoder,
                                   const RHIGraphicsPassPayload& Pass,
                                   const RHIBarrierList&         Prologue,
                                   MetalTextureHeap&             Heap) const -> std::expected<void, ErrorMessage> {
    if (Pass.Attachments.ColorAttachments.size() != m_State.ColorAttachments.size() ||
        Pass.Attachments.DepthAttachment.has_value() != bool(m_Depth))
        return std::unexpected(ErrorMessage("Metal attachment count differs from pipeline state"));
    for (Uint32 I = 0; I < m_State.ColorAttachments.size(); ++I)
        if (Pass.Attachments.ColorAttachments[I].View.Texture->GetFormat() != m_State.ColorAttachments[I].Format)
            return std::unexpected(ErrorMessage("Metal attachment format differs from pipeline state"));
    Encoder.setRenderPipelineState(Frame.Use(m_Pipeline.get()));
    if (m_Depth)
        Encoder.setDepthStencilState(Frame.DepthStates.emplace_back(m_Depth).get());
    Encoder.setFrontFacingWinding(MTL::WindingCounterClockwise);
    Encoder.setCullMode(m_State.Rasterizer.CullMode ? MTL::CullModeBack : MTL::CullModeNone);
    Encoder.setTriangleFillMode(m_State.Rasterizer.FillMode ? MTL::TriangleFillModeFill : MTL::TriangleFillModeLines);

    // Geometry tables hold GPU addresses. Declare indirect reads so Metal keeps their allocations resident.
    for (const auto& Transition : Prologue.Buffers) {
        const auto& Buffer = Transition.View.Buffer;
        if (Buffer && Buffer->GetDeviceAddress())
            Frame.Use(static_cast<MetalBuffer&>(*Buffer).GetBuffer());
    }
    if (auto R = BindMetalStage(Frame, *Frame.Vertex.get(), m_Vertex, Pass.Bindings, Heap); !R)
        return R;
    if (auto R = BindMetalStage(Frame, *Frame.Fragment.get(), m_Fragment, Pass.Bindings, Heap); !R)
        return R;
    Encoder.setArgumentTable(Frame.Vertex.get(), MTL::RenderStageVertex);
    Encoder.setArgumentTable(Frame.Fragment.get(), MTL::RenderStageFragment);
    RHIBufferView Indices;
    for (const auto& Op : Pass.Commands.GetCommands()) {
        const auto Visit = [&]<typename T>(const T& Cmd) -> std::expected<void, ErrorMessage> {
            if constexpr (std::same_as<T, RHISetViewportCmd>) {
                Encoder.setViewport(MTL::Viewport{Cmd.X, Cmd.Y, Cmd.Width, Cmd.Height, Cmd.MinDepth, Cmd.MaxDepth});
            } else if constexpr (std::same_as<T, RHISetScissorCmd>) {
                if (Cmd.X < 0 || Cmd.Y < 0)
                    return std::unexpected(ErrorMessage("Negative Metal scissor origin"));
                Encoder.setScissorRect(MTL::ScissorRect{Uint32(Cmd.X), Uint32(Cmd.Y), Cmd.Width, Cmd.Height});
            } else if constexpr (std::same_as<T, RHIBindVertexBuffersCmd>) {
                if (Cmd.VertexBuffers.size() != m_State.VertexInputLayout.Bindings.size())
                    return std::unexpected(ErrorMessage("Metal vertex stream count mismatch"));
                for (Uint32 I = 0; I < Cmd.VertexBuffers.size(); ++I) {
                    const auto& View = Cmd.VertexBuffers[I];
                    if (!View.Buffer || View.Offset >= View.Buffer->GetSize())
                        return std::unexpected(ErrorMessage("Invalid Metal vertex stream"));
                    Frame.Vertex->setAddress(
                        Frame.Use(static_cast<MetalBuffer&>(*View.Buffer).GetBuffer())->gpuAddress() + View.Offset,
                        MetalVertexBase + I);
                }
            } else if constexpr (std::same_as<T, RHIBindIndexBufferCmd>) {
                Indices = Cmd.Indices;
            } else if constexpr (std::same_as<T, RHIDrawCmd>) {
                Encoder.drawPrimitives(
                    MTL::PrimitiveTypeTriangle, Cmd.FirstVertex, Cmd.VertexCount, Cmd.InstanceCount, Cmd.FirstInstance);
            } else if constexpr (std::same_as<T, RHIDrawIndexedCmd>) {
                const auto Start = Uint64(Cmd.FirstIndex) * 4;
                if (!Indices.Buffer || Indices.Offset > Indices.Buffer->GetSize() ||
                    Start + Uint64(Cmd.IndexCount) * 4 >
                        std::min(Indices.Range, Indices.Buffer->GetSize() - Indices.Offset))
                    return std::unexpected(ErrorMessage("Invalid Metal index range"));
                Encoder.drawIndexedPrimitives(
                    MTL::PrimitiveTypeTriangle,
                    Cmd.IndexCount,
                    MTL::IndexTypeUInt32,
                    Frame.Use(static_cast<MetalBuffer&>(*Indices.Buffer).GetBuffer())->gpuAddress() + Indices.Offset +
                        Start,
                    Uint64(Cmd.IndexCount) * 4,
                    Cmd.InstanceCount,
                    Cmd.VertexOffset,
                    Cmd.FirstInstance);
            } else if constexpr (std::same_as<T, RHIDrawIndirectCmd> || std::same_as<T, RHIDrawIndexedIndirectCmd>) {
                const auto&    Args = Cmd.Arguments;
                constexpr auto Size = std::same_as<T, RHIDrawIndirectCmd> ? sizeof(RHIDrawIndirectArgs)
                                                                          : sizeof(RHIDrawIndexedIndirectArgs);
                if (!Args.Buffer || Args.Offset > Args.Buffer->GetSize() || Cmd.Stride < Size ||
                    (Cmd.DrawCount && Uint64(Cmd.DrawCount - 1) * Cmd.Stride + Size >
                                          std::min(Args.Range, Args.Buffer->GetSize() - Args.Offset)))
                    return std::unexpected(ErrorMessage("Invalid Metal indirect arguments"));
                auto* Buffer = Frame.Use(static_cast<MetalBuffer&>(*Args.Buffer).GetBuffer());
                for (Uint32 I = 0; I < Cmd.DrawCount; ++I) {
                    const auto Offset = Args.Offset + Uint64(I) * Cmd.Stride;
                    if constexpr (std::same_as<T, RHIDrawIndirectCmd>)
                        Encoder.drawPrimitives(MTL::PrimitiveTypeTriangle, Buffer->gpuAddress() + Offset);
                    else {
                        if (!Indices.Buffer || Indices.Offset >= Indices.Buffer->GetSize())
                            return std::unexpected(ErrorMessage("Invalid Metal index buffer"));
                        Encoder.drawIndexedPrimitives(
                            MTL::PrimitiveTypeTriangle,
                            MTL::IndexTypeUInt32,
                            Frame.Use(static_cast<MetalBuffer&>(*Indices.Buffer).GetBuffer())->gpuAddress() +
                                Indices.Offset,
                            std::min(Indices.Range, Indices.Buffer->GetSize() - Indices.Offset),
                            Buffer->gpuAddress() + Offset);
                    }
                }
            } else {
                return std::unexpected(ErrorMessage("Invalid Metal graphics command"));
            }
            return {};
        };
        if (auto R = std::visit(Visit, Op); !R)
            return R;
    }
    return {};
}

MetalComputePipeline::MetalComputePipeline(StringView                               Name,
                                           MetalStage                               Stage,
                                           NS::SharedPtr<MTL::ComputePipelineState> State)
    : RHIComputePipeline(String(Name)), m_Stage(std::move(Stage)), m_State(std::move(State)) {}

auto MetalComputePipeline::Create(const RHIComputePipelineDesc& Desc, MTL::Device& Device, StringView Name)
    -> std::expected<RHIRef<RHIComputePipeline>, ErrorMessage> {
    auto        Pool    = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    const auto& Program = Desc.Program;
    if (Program.Code.Target != ShaderTarget::SPIRV || Program.Code.Data.empty() ||
        Program.Code.Data.size() % sizeof(Uint32))
        return std::unexpected(ErrorMessage("Metal SPIRV-Cross path requires SPIR-V shader code"));
    std::vector<Uint32> CodeWords(Program.Code.Data.size() / sizeof(Uint32));
    std::memcpy(CodeWords.data(), Program.Code.Data.data(), Program.Code.Data.size());
    const std::span<const Uint32> Words(CodeWords);
    auto                          Stage = CompileMetalStage(Device,
                                                            Words,
                                                            Program.ComputeEntryPointName,
                                                            ShaderStage::Compute,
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

auto MetalComputePipeline::Encode(MetalFrameContext&           Frame,
                                  const RHIComputePassPayload& Pass,
                                  MetalTextureHeap&            Heap) const -> std::expected<void, ErrorMessage> {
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

} // namespace SoulEngine
