module;

module RHIVulkan.Command;

import Core;
import RHI;
import vulkan;
import std;

import RHIVulkan.Types;
import RHIVulkan.Context;
import RHIVulkan.Capability;
import RHIVulkan.Buffer;
import RHIVulkan.Readback;
import RHIVulkan.Pipeline;
import RHIVulkan.Sampler;
import RHIVulkan.Texture;
import RHIVulkan.Descriptor;
import RHIVulkan.AccelerationStructure;
import RHIVulkan.PipelineLayout;
import Shader;

namespace SoulEngine {

[[nodiscard]] auto ToVkClearColor(const RHIClearColorValue& Value) -> vk::ClearColorValue {
    return std::visit(
        []<typename T>(const T& ClearValue) -> vk::ClearColorValue {
            vk::ClearColorValue Result = {};
            if constexpr (std::is_same_v<T, std::array<float, 4>>)
                Result.float32 = ClearValue;
            else if constexpr (std::is_same_v<T, std::array<std::int32_t, 4>>)
                Result.int32 = ClearValue;
            else if constexpr (std::is_same_v<T, std::array<std::uint32_t, 4>>)
                Result.uint32 = ClearValue;
            return Result;
        },
        Value);
}

/// @brief Records descriptor sets and push constants prepared for the given bind point.
auto BindShaderParameters(const vk::raii::CommandBuffer& Buf,
                          vk::PipelineBindPoint          BindPoint,
                          const VulkanPipelineBindings&  State) -> void {
    if (!State.DescriptorSets.empty())
        Buf.bindDescriptorSets(BindPoint, State.Layout, 0, State.DescriptorSets, State.DynamicOffsets);
    for (const auto& PushConstant : State.PushConstants) {
        Buf.pushConstants(State.Layout,
                          State.Stages,
                          PushConstant.Offset,
                          static_cast<Uint32>(PushConstant.Data.size()),
                          PushConstant.Data.data());
    }
}

/// @brief Prepare shader bindings before recording the pipeline and its parameters.
template <typename TPipeline>
[[nodiscard]] auto PrepareAndBindPipeline(const TPipeline&               Pipeline,
                                          const RHIShaderBindings&       Bindings,
                                          const vk::raii::CommandBuffer& Buf,
                                          vk::PipelineBindPoint BindPoint) -> std::expected<void, ErrorMessage> {
    auto State = Pipeline.PrepareBindings(Bindings);
    if (!State)
        return std::unexpected(State.error().Append("Failed to prepare shader bindings"));

    Buf.bindPipeline(BindPoint, Pipeline.Get());
    BindShaderParameters(Buf, BindPoint, *State);
    return {};
}

VulkanGraphicsCmdVisitor::VulkanGraphicsCmdVisitor(VulkanGraphicsCmdVisitor&& Other) noexcept
    : m_Buf(Other.m_Buf),
      m_Pipeline(Other.m_Pipeline),
      m_Error(std::move(Other.m_Error)),
      m_IsRendering(std::exchange(Other.m_IsRendering, false)) {}

VulkanGraphicsCmdVisitor::~VulkanGraphicsCmdVisitor() {
    if (m_IsRendering)
        m_Buf.endRendering();
}

/// @brief Validates pass attachments and begins dynamic rendering.
[[nodiscard]] auto BeginRendering(const vk::raii::CommandBuffer& Buf,
                                  const VulkanGraphicsPipeline&  Pipeline,
                                  const RHIGraphicsAttachments&  Attachments) -> std::expected<void, ErrorMessage> {
    std::vector<vk::RenderingAttachmentInfo> ColorAttachments = {};
    ColorAttachments.reserve(Attachments.ColorAttachments.size());
    std::vector<RHIFormat> ColorFormats;
    ColorFormats.reserve(Attachments.ColorAttachments.size());
    auto   DepthFormat  = RHIFormat::Unknown;
    Uint32 RenderWidth  = 0;
    Uint32 RenderHeight = 0;

    for (const auto& AttachmentDesc : Attachments.ColorAttachments) {
        auto* ColorTarget = AttachmentDesc.View.Texture.TryGet();
        if (!ColorTarget)
            return std::unexpected(ErrorMessage("Rendering pass color attachment is not ready"));
        const auto& ColorRT = static_cast<const VulkanTexture&>(*ColorTarget);
        if (!ColorRT.GetVkImage())
            return std::unexpected(ErrorMessage("Rendering pass color attachment has no active image"));
        if (AttachmentDesc.Clear && std::holds_alternative<std::monostate>(AttachmentDesc.ClearValue))
            return std::unexpected(ErrorMessage("Rendering pass color attachment clear value is not set"));
        ColorAttachments.push_back(vk::RenderingAttachmentInfo{
            .imageView   = AttachmentDesc.View.Range.MipLevelCount == kRHIRemainingSubresources
                               ? ColorRT.GetVkImageView()
                               : ColorRT.GetVkImageView(AttachmentDesc.View.Range.BaseMipLevel),
            .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .loadOp      = AttachmentDesc.Clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
            .storeOp     = vk::AttachmentStoreOp::eStore,
            .clearValue  = vk::ClearValue{.color = ToVkClearColor(AttachmentDesc.ClearValue)},
        });
        ColorFormats.push_back(ColorRT.GetFormat());
        RenderWidth  = RenderWidth == 0 ? ColorRT.GetWidth() : (std::min)(RenderWidth, ColorRT.GetWidth());
        RenderHeight = RenderHeight == 0 ? ColorRT.GetHeight() : (std::min)(RenderHeight, ColorRT.GetHeight());
    }
    vk::Extent2D RenderExtent{RenderWidth, RenderHeight};

    std::optional<vk::RenderingAttachmentInfo> DepthAttachment = std::nullopt;
    if (Attachments.DepthAttachment.has_value()) {
        auto* DepthTarget = Attachments.DepthAttachment->View.Texture.TryGet();
        if (!DepthTarget)
            return std::unexpected(ErrorMessage("Rendering pass depth attachment is not ready"));
        const auto& VkDepthRT = static_cast<const VulkanTexture&>(*DepthTarget);
        DepthFormat           = VkDepthRT.GetFormat();
        DepthAttachment       = vk::RenderingAttachmentInfo{
            .imageView   = Attachments.DepthAttachment->View.Range.MipLevelCount == kRHIRemainingSubresources
                               ? VkDepthRT.GetVkImageView()
                               : VkDepthRT.GetVkImageView(Attachments.DepthAttachment->View.Range.BaseMipLevel),
            .imageLayout = vk::ImageLayout::eDepthAttachmentOptimal,
            .loadOp  = Attachments.DepthAttachment->Clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue =
                vk::ClearValue{.depthStencil =
                                   vk::ClearDepthStencilValue{Attachments.DepthAttachment->ClearValue.Depth,
                                                              Attachments.DepthAttachment->ClearValue.Stencil}},
        };
        // Clamp render area to smallest attachment dimension. Vulkan requires every attachment imageView
        // extent ≥ renderArea, so if the depth RT is smaller than the color RT (or vice versa) we must
        // shrink renderArea to fit the minimum.
        RenderExtent.width  = (std::min)(RenderExtent.width, VkDepthRT.GetWidth());
        RenderExtent.height = (std::min)(RenderExtent.height, VkDepthRT.GetHeight());
    }

    if (!ColorFormats.empty() && !Pipeline.IsCompatibleWith(ColorFormats, DepthFormat))
        return std::unexpected(
            ErrorMessage("Graphics pipeline attachment formats do not match the active rendering pass"));

    Buf.beginRendering(vk::RenderingInfo{
        .renderArea           = vk::Rect2D{{0, 0}, RenderExtent},
        .layerCount           = 1,
        .colorAttachmentCount = static_cast<Uint32>(ColorAttachments.size()),
        .pColorAttachments    = ColorAttachments.data(),
        .pDepthAttachment     = DepthAttachment.has_value() ? &*DepthAttachment : nullptr,
    });
    return {};
}

auto VulkanGraphicsCmdVisitor::Create(VulkanGraphicsPipeline&       Pipeline,
                                      const RHIShaderBindings&      Bindings,
                                      const RHIGraphicsAttachments& Attachments,
                                      vk::raii::CommandBuffer&      Buf)
    -> std::expected<VulkanGraphicsCmdVisitor, ErrorMessage> {
    // Bind the pipeline before starting the rendering scope owned by the visitor.
    return PrepareAndBindPipeline(Pipeline, Bindings, Buf, vk::PipelineBindPoint::eGraphics)
        .and_then([&]() -> std::expected<void, ErrorMessage> { return BeginRendering(Buf, Pipeline, Attachments); })
        .transform([&Buf, &Pipeline] { return VulkanGraphicsCmdVisitor(Buf, Pipeline); });
}

auto VulkanGraphicsCmdVisitor::operator()(const RHISetViewportCmd& Cmd) -> void {
    m_Buf.setViewport(0, {vk::Viewport{Cmd.X, Cmd.Y + Cmd.Height, Cmd.Width, -Cmd.Height, Cmd.MinDepth, Cmd.MaxDepth}});
}

auto VulkanGraphicsCmdVisitor::operator()(const RHISetScissorCmd& Cmd) -> void {
    m_Buf.setScissor(0, {vk::Rect2D{{Cmd.X, Cmd.Y}, {Cmd.Width, Cmd.Height}}});
}

auto VulkanGraphicsCmdVisitor::BindVertexBuffers(std::span<const RHIBufferView> VertexBuffers) -> void {
    const Uint32 MaxVertexInputBindings = VulkanCapability::Get().GetProperties().limits.maxVertexInputBindings;
    if (VertexBuffers.size() > MaxVertexInputBindings) {
        m_Error = ErrorMessage(Format(
            "Draw has {} vertex buffers, exceeding the device limit {}", VertexBuffers.size(), MaxVertexInputBindings));
        return;
    }
    for (const auto& Binding : m_Pipeline.GetVertexInputLayout().Bindings) {
        if (Binding.Binding >= VertexBuffers.size()) {
            m_Error = ErrorMessage("Draw is missing a pipeline vertex input binding");
            return;
        }
    }
    if (VertexBuffers.empty())
        return;

    std::vector<vk::Buffer>     Handles(VertexBuffers.size());
    std::vector<vk::DeviceSize> Offsets(VertexBuffers.size());
    for (std::size_t I = 0; I < VertexBuffers.size(); ++I) {
        const auto& View     = VertexBuffers[I];
        const auto* Resource = View.GetBuffer().TryGet();
        if (!Resource || View.GetUsage() != RHIBufferUsage::Vertex || View.GetAccess() != RHIAccess::Read ||
            View.GetOffset() % sizeof(Uint32) != 0 || View.GetOffset() >= Resource->GetSize()) {
            m_Error = ErrorMessage("Draw has an invalid vertex buffer view");
            return;
        }
        const Uint64 VertexRange =
            View.GetRange() == kRHIWholeBuffer ? Resource->GetSize() - View.GetOffset() : View.GetRange();
        if (VertexRange == 0 || VertexRange > Resource->GetSize() - View.GetOffset() ||
            VertexRange % sizeof(Uint32) != 0) {
            m_Error = ErrorMessage("Draw vertex buffer view range is invalid");
            return;
        }
        const auto& Vertex = static_cast<const VulkanBuffer&>(*Resource);
        const auto  Prop   = Vertex.GetProp<TransientBufferProp>();
        Handles[I]         = Vertex.GetVkBuffer();
        Offsets[I]         = (Prop ? Prop->get().Allocation.Offset : 0) + View.GetOffset();
    }
    m_Buf.bindVertexBuffers(0, Handles, Offsets);
}

auto VulkanGraphicsCmdVisitor::operator()(const RHIDrawCmd& Cmd) -> void {
    BindVertexBuffers(Cmd.VertexBuffers);
    if (m_Error)
        return;
    m_Buf.draw(Cmd.VertexCount, Cmd.InstanceCount, Cmd.FirstVertex, Cmd.FirstInstance);
}

auto VulkanGraphicsCmdVisitor::operator()(const RHIDrawIndexedCmd& Cmd) -> void {
    const auto* IndexBufferPtr = Cmd.IndexBuffer.GetBuffer().TryGet();
    if (!IndexBufferPtr || Cmd.IndexBuffer.GetUsage() != RHIBufferUsage::Index ||
        Cmd.IndexBuffer.GetAccess() != RHIAccess::Read) {
        m_Error = ErrorMessage("Indexed draw requires a ready readable index buffer view");
        return;
    }
    if (Cmd.IndexBuffer.GetOffset() % sizeof(Uint32) != 0 || Cmd.IndexBuffer.GetOffset() > IndexBufferPtr->GetSize()) {
        m_Error = ErrorMessage("Indexed draw index buffer view offset is invalid");
        return;
    }
    const Uint64 IndexRange = Cmd.IndexBuffer.GetRange() == kRHIWholeBuffer
                                  ? IndexBufferPtr->GetSize() - Cmd.IndexBuffer.GetOffset()
                                  : Cmd.IndexBuffer.GetRange();
    if (IndexRange > IndexBufferPtr->GetSize() - Cmd.IndexBuffer.GetOffset() || IndexRange < sizeof(Uint32)) {
        m_Error = ErrorMessage("Indexed draw index range is invalid");
        return;
    }
    const Uint64 AvailableIndices = IndexRange / sizeof(Uint32);
    if (Cmd.FirstIndex > AvailableIndices || Cmd.IndexCount > AvailableIndices - Cmd.FirstIndex) {
        m_Error = ErrorMessage("Indexed draw index count exceeds its buffer view");
        return;
    }

    BindVertexBuffers(Cmd.VertexBuffers);
    if (m_Error)
        return;
    const auto& Index = static_cast<const VulkanBuffer&>(*IndexBufferPtr);
    const auto  Prop  = Index.GetProp<TransientBufferProp>();
    m_Buf.bindIndexBuffer(Index.GetVkBuffer(),
                          (Prop ? Prop->get().Allocation.Offset : 0) + Cmd.IndexBuffer.GetOffset(),
                          vk::IndexType::eUint32);
    m_Buf.drawIndexed(Cmd.IndexCount, Cmd.InstanceCount, Cmd.FirstIndex, Cmd.VertexOffset, Cmd.FirstInstance);
}

auto VulkanGraphicsCmdVisitor::operator()(const RHIDrawIndirectCmd& Cmd) -> void {
    const auto* Buffer = Cmd.IndirectBuffer.GetBuffer().TryGet();
    if (!Buffer || Cmd.IndirectBuffer.GetUsage() != RHIBufferUsage::Indirect ||
        Cmd.IndirectBuffer.GetAccess() != RHIAccess::Read) {
        m_Error = ErrorMessage("Indirect draw requires a ready readable indirect buffer view");
        return;
    }
    if (Cmd.DrawCount == 0 || Cmd.DrawCount > VulkanCapability::Get().GetProperties().limits.maxDrawIndirectCount) {
        m_Error = ErrorMessage("Indirect draw count is outside the Vulkan supported range");
        return;
    }
    if (Cmd.IndirectBuffer.GetOffset() % alignof(RHIIndirectCommand) != 0 ||
        Cmd.IndirectBuffer.GetOffset() > Buffer->GetSize()) {
        m_Error = ErrorMessage("Indirect draw view offset exceeds its buffer");
        return;
    }
    const Uint64 ViewRange = Cmd.IndirectBuffer.GetRange() == kRHIWholeBuffer
                                 ? Buffer->GetSize() - Cmd.IndirectBuffer.GetOffset()
                                 : Cmd.IndirectBuffer.GetRange();
    if (ViewRange > Buffer->GetSize() - Cmd.IndirectBuffer.GetOffset() ||
        Cmd.DrawCount > ViewRange / sizeof(RHIIndirectCommand)) {
        m_Error = ErrorMessage("Indirect draw range exceeds its buffer view");
        return;
    }
    const auto& Indirect = static_cast<const VulkanBuffer&>(*Buffer);
    const auto  Prop     = Indirect.GetProp<TransientBufferProp>();
    if (!Prop) {
        m_Error = ErrorMessage("Indirect draw buffer has no transient state");
        return;
    }
    BindVertexBuffers(Cmd.VertexBuffers);
    if (m_Error)
        return;
    m_Buf.drawIndirect(Indirect.GetVkBuffer(),
                       Prop->get().Allocation.Offset + Cmd.IndirectBuffer.GetOffset(),
                       Cmd.DrawCount,
                       sizeof(RHIIndirectCommand));
}

auto VulkanGraphicsCmdVisitor::operator()(const RHIDrawIndexedIndirectCmd& Cmd) -> void {
    if (Cmd.DrawCount == 0 || Cmd.DrawCount > VulkanCapability::Get().GetProperties().limits.maxDrawIndirectCount) {
        m_Error = ErrorMessage("Indexed indirect draw has invalid vertex-buffer or draw-count values");
        return;
    }
    const auto* IndirectBufferPtr = Cmd.IndirectBuffer.GetBuffer().TryGet();
    const auto* IndexBufferPtr    = Cmd.IndexBuffer.GetBuffer().TryGet();
    if (!IndirectBufferPtr || !IndexBufferPtr || Cmd.IndirectBuffer.GetUsage() != RHIBufferUsage::Indirect ||
        Cmd.IndexBuffer.GetUsage() != RHIBufferUsage::Index || Cmd.IndirectBuffer.GetAccess() != RHIAccess::Read ||
        Cmd.IndexBuffer.GetAccess() != RHIAccess::Read) {
        m_Error = ErrorMessage("Indexed draw requires ready readable indirect and index buffer views");
        return;
    }
    if (Cmd.IndirectBuffer.GetOffset() % alignof(RHIIndexedIndirectCommand) != 0 ||
        Cmd.IndexBuffer.GetOffset() % sizeof(Uint32) != 0 ||
        Cmd.IndirectBuffer.GetOffset() > IndirectBufferPtr->GetSize() ||
        Cmd.IndexBuffer.GetOffset() > IndexBufferPtr->GetSize()) {
        m_Error = ErrorMessage("Indexed draw buffer view offset is invalid");
        return;
    }
    const Uint64 IndirectRange = Cmd.IndirectBuffer.GetRange() == kRHIWholeBuffer
                                     ? IndirectBufferPtr->GetSize() - Cmd.IndirectBuffer.GetOffset()
                                     : Cmd.IndirectBuffer.GetRange();
    if (IndirectRange > IndirectBufferPtr->GetSize() - Cmd.IndirectBuffer.GetOffset() ||
        Cmd.DrawCount > IndirectRange / sizeof(RHIIndexedIndirectCommand)) {
        m_Error = ErrorMessage("Indexed indirect draw range exceeds its buffer view");
        return;
    }
    const Uint64 IndexRange = Cmd.IndexBuffer.GetRange() == kRHIWholeBuffer
                                  ? IndexBufferPtr->GetSize() - Cmd.IndexBuffer.GetOffset()
                                  : Cmd.IndexBuffer.GetRange();
    if (IndexRange > IndexBufferPtr->GetSize() - Cmd.IndexBuffer.GetOffset() || IndexRange < sizeof(Uint32)) {
        m_Error = ErrorMessage("Indexed draw index range is invalid");
        return;
    }
    const auto& Indirect     = static_cast<const VulkanBuffer&>(*IndirectBufferPtr);
    const auto  IndirectProp = Indirect.GetProp<TransientBufferProp>();
    if (!IndirectProp) {
        m_Error = ErrorMessage("Indexed indirect draw buffer has no transient state");
        return;
    }
    const auto& Index     = static_cast<const VulkanBuffer&>(*IndexBufferPtr);
    const auto  IndexProp = Index.GetProp<TransientBufferProp>();
    BindVertexBuffers(Cmd.VertexBuffers);
    if (m_Error)
        return;
    m_Buf.bindIndexBuffer(Index.GetVkBuffer(),
                          (IndexProp ? IndexProp->get().Allocation.Offset : 0) + Cmd.IndexBuffer.GetOffset(),
                          vk::IndexType::eUint32);
    m_Buf.drawIndexedIndirect(Indirect.GetVkBuffer(),
                              IndirectProp->get().Allocation.Offset + Cmd.IndirectBuffer.GetOffset(),
                              Cmd.DrawCount,
                              sizeof(RHIIndexedIndirectCommand));
}

auto VulkanComputeCmdVisitor::Create(VulkanComputePipeline&   Pipeline,
                                     const RHIShaderBindings& Bindings,
                                     vk::raii::CommandBuffer& Buf)
    -> std::expected<VulkanComputeCmdVisitor, ErrorMessage> {
    return PrepareAndBindPipeline(Pipeline, Bindings, Buf, vk::PipelineBindPoint::eCompute).transform([&Buf] {
        return VulkanComputeCmdVisitor(Buf);
    });
}

auto VulkanComputeCmdVisitor::operator()(const RHIDispatchCmd& Cmd) -> void {
    m_Buf.dispatch(Cmd.GroupCountX, Cmd.GroupCountY, Cmd.GroupCountZ);
}

auto VulkanRayTracingCmdVisitor::Create(VulkanRayTracingPipeline& Pipeline,
                                        const RHIShaderBindings&  Bindings,
                                        vk::raii::CommandBuffer&  Buf)
    -> std::expected<VulkanRayTracingCmdVisitor, ErrorMessage> {
    return PrepareAndBindPipeline(Pipeline, Bindings, Buf, vk::PipelineBindPoint::eRayTracingKHR)
        .transform([&Buf, &Pipeline] { return VulkanRayTracingCmdVisitor(Buf, Pipeline); });
}

auto VulkanRayTracingCmdVisitor::operator()(const RHITraceRaysCmd& Cmd) -> void {
    m_Buf.traceRaysKHR(m_Pipeline.GetRayGenerationRegion(),
                       m_Pipeline.GetMissRegion(),
                       m_Pipeline.GetHitRegion(),
                       m_Pipeline.GetCallableRegion(),
                       Cmd.Width,
                       Cmd.Height,
                       Cmd.Depth);
    // Cross-frame hazard: the TLAS is a single structure, so the next frame's TLAS build must not start
    // while this frame's trace may still be reading it. Same-queue submissions may overlap without an
    // explicit barrier.
    const vk::MemoryBarrier2 TraceBarrier{
        .srcStageMask  = vk::PipelineStageFlagBits2::eRayTracingShaderKHR,
        .srcAccessMask = vk::AccessFlagBits2::eAccelerationStructureReadKHR,
        .dstStageMask  = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
        .dstAccessMask = vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
    };
    m_Buf.pipelineBarrier2(vk::DependencyInfo{.memoryBarrierCount = 1, .pMemoryBarriers = &TraceBarrier});
}

/// @brief Validates the texture views and records their blit with the resolved destination edges.
template <typename TRegion>
[[nodiscard]] auto RecordBlit(const vk::raii::CommandBuffer& Buf,
                              const RHITextureView&          SourceView,
                              const RHITextureView&          TargetView,
                              const TRegion&                 Destination) -> std::expected<void, ErrorMessage> {
    // Both commands require valid color images and distinct mip subresources.
    const auto* Source      = static_cast<const VulkanTexture*>(SourceView.Texture.TryGet());
    const auto* Target      = static_cast<const VulkanTexture*>(TargetView.Texture.TryGet());
    const auto  SourceImage = Source ? Source->GetVkImage() : vk::Image{};
    const auto  TargetImage = Target ? Target->GetVkImage() : vk::Image{};
    if (!SourceImage || !TargetImage)
        return std::unexpected(ErrorMessage("Blit requires ready source and destination images"));
    if (SourceView.Usage != RHITextureUsage::TransferSrc || TargetView.Usage != RHITextureUsage::TransferDst ||
        ToVkImageAspect(Source->GetFormat()) != vk::ImageAspectFlagBits::eColor ||
        ToVkImageAspect(Target->GetFormat()) != vk::ImageAspectFlagBits::eColor)
        return std::unexpected(ErrorMessage("Blit requires color views with TransferSrc and TransferDst usage"));

    const auto SrcMip = SourceView.Range.BaseMipLevel;
    const auto DstMip = TargetView.Range.BaseMipLevel;
    if (SrcMip >= Source->GetMipLevelCount() || DstMip >= Target->GetMipLevelCount() ||
        (SourceImage == TargetImage && SrcMip == DstMip))
        return std::unexpected(ErrorMessage("Blit requires distinct, valid texture subresources"));

    const auto   SrcWidth  = (std::max)(1u, Source->GetWidth() >> SrcMip);
    const auto   SrcHeight = (std::max)(1u, Source->GetHeight() >> SrcMip);
    const auto   DstWidth  = (std::max)(1u, Target->GetWidth() >> DstMip);
    const auto   DstHeight = (std::max)(1u, Target->GetHeight() >> DstMip);
    Rect<Uint64> Pixels    = {};

    // Resolve the destination against the selected mip at RHI recording time.
    if constexpr (std::is_same_v<TRegion, Rect<Uint64>>) {
        Pixels      = Destination;
        Pixels.MaxX = (std::min<Uint64>)(Destination.MaxX, DstWidth);
        Pixels.MaxY = (std::min<Uint64>)(Destination.MaxY, DstHeight);
    } else {
        if (!(0.0f <= Destination.MinX && Destination.MinX < Destination.MaxX && Destination.MaxX <= 1.0f &&
              0.0f <= Destination.MinY && Destination.MinY < Destination.MaxY && Destination.MaxY <= 1.0f))
            return std::unexpected(ErrorMessage("Blit requires ordered normalized destination edges in [0, 1]"));

        // Round shared edges the same way so adjacent regions meet at one texel boundary.
        Pixels = {
            .MinX = static_cast<Uint64>(std::round(static_cast<Float64>(Destination.MinX) * DstWidth)),
            .MinY = static_cast<Uint64>(std::round(static_cast<Float64>(Destination.MinY) * DstHeight)),
            .MaxX = static_cast<Uint64>(std::round(static_cast<Float64>(Destination.MaxX) * DstWidth)),
            .MaxY = static_cast<Uint64>(std::round(static_cast<Float64>(Destination.MaxY) * DstHeight)),
        };
    }
    if (Pixels.MinX >= Pixels.MaxX || Pixels.MinY >= Pixels.MaxY)
        return {};

    const vk::ImageBlit2 Region{
        .srcSubresource = {.aspectMask = vk::ImageAspectFlagBits::eColor, .mipLevel = SrcMip, .layerCount = 1},
        .srcOffsets =
            std::array<vk::Offset3D, 2>{vk::Offset3D{},
                                        vk::Offset3D{static_cast<Int32>(SrcWidth), static_cast<Int32>(SrcHeight), 1}},
        .dstSubresource = {.aspectMask = vk::ImageAspectFlagBits::eColor, .mipLevel = DstMip, .layerCount = 1},
        .dstOffsets =
            std::array<vk::Offset3D, 2>{
                vk::Offset3D{static_cast<Int32>(Pixels.MinX), static_cast<Int32>(Pixels.MinY), 0},
                vk::Offset3D{static_cast<Int32>(Pixels.MaxX), static_cast<Int32>(Pixels.MaxY), 1}},
    };
    const vk::BlitImageInfo2 BlitInfo{
        .srcImage       = SourceImage,
        .srcImageLayout = vk::ImageLayout::eTransferSrcOptimal,
        .dstImage       = TargetImage,
        .dstImageLayout = vk::ImageLayout::eTransferDstOptimal,
        .regionCount    = 1,
        .pRegions       = &Region,
        .filter         = vk::Filter::eNearest,
    };
    Buf.blitImage2(BlitInfo);
    return {};
}

auto VulkanTransferCmdVisitor::operator()(const RHIBlitCmd& Cmd) -> void {
    if (auto Result = RecordBlit(m_Buf, Cmd.Source, Cmd.Target, Cmd.Region); !Result)
        m_Error = std::move(Result.error());
}

auto VulkanTransferCmdVisitor::operator()(const RHIBlitNormalizedCmd& Cmd) -> void {
    if (auto Result = RecordBlit(m_Buf, Cmd.Source, Cmd.Target, Cmd.Region); !Result)
        m_Error = std::move(Result.error());
}

auto VulkanTransferCmdVisitor::operator()(const RHIReadbackTextureCmd& Cmd) -> void {
    const auto* SourcePtr = Cmd.Source.GetTexture().TryGet();
    auto*       TargetPtr = Cmd.Target.TryGet();
    if (!SourcePtr || !TargetPtr || Cmd.Source.GetUsage() != RHITextureUsage::TransferSrc ||
        Cmd.Source.GetAccess() != RHIAccess::Read) {
        m_Error = ErrorMessage("Texture-readback requires ready resources and a readable transfer-source view");
        return;
    }
    const auto& Src    = static_cast<const VulkanTexture&>(*SourcePtr);
    auto&       Dst    = static_cast<VulkanReadback&>(*TargetPtr);
    const auto  Format = Src.GetFormat();
    if (Format != RHIFormat::R8G8B8A8_UNORM && Format != RHIFormat::B8G8R8A8_UNORM && Format != RHIFormat::R32_SFLOAT &&
        Format != RHIFormat::R32_UINT) {
        m_Error = ErrorMessage("Texture readback requires a 32-bit color texel format");
        return;
    }
    const Uint32 Mip = Cmd.Source.GetRange().BaseMipLevel;
    if (Mip >= 32 || Mip >= Src.GetMipLevelCount() ||
        (Cmd.Source.GetRange().MipLevelCount != 1 &&
         (Cmd.Source.GetRange().MipLevelCount != kRHIRemainingSubresources || Mip + 1 != Src.GetMipLevelCount()))) {
        m_Error = ErrorMessage("Texture-readback view must select one valid mip");
        return;
    }
    const Uint32 MipWidth  = (std::max)(Src.GetWidth() >> Mip, 1u);
    const Uint32 MipHeight = (std::max)(Src.GetHeight() >> Mip, 1u);
    if (Cmd.SrcWidth == 0 || Cmd.SrcHeight == 0 || Cmd.SrcX > MipWidth || Cmd.SrcY > MipHeight ||
        Cmd.SrcWidth > MipWidth - Cmd.SrcX || Cmd.SrcHeight > MipHeight - Cmd.SrcY) {
        m_Error = ErrorMessage("Texture-readback region exceeds the selected mip");
        return;
    }
    if (Cmd.SrcWidth > Dst.GetSize() / sizeof(Uint32) / Cmd.SrcHeight) {
        m_Error = ErrorMessage("Texture-readback payload exceeds the target size");
        return;
    }
    const auto Offset = Dst.AllocateWriteOffset();

    const vk::BufferImageCopy Region{
        .bufferOffset      = Offset,
        .bufferRowLength   = 0,
        .bufferImageHeight = 0,
        .imageSubresource  = {.aspectMask     = ToVkImageAspect(Src.GetFormat()),
                              .mipLevel       = Mip,
                              .baseArrayLayer = 0,
                              .layerCount     = 1},
        .imageOffset       = {static_cast<Int32>(Cmd.SrcX), static_cast<Int32>(Cmd.SrcY), 0},
        .imageExtent       = {Cmd.SrcWidth, Cmd.SrcHeight, 1},
    };
    m_Buf.copyImageToBuffer(Src.GetVkImage(), vk::ImageLayout::eTransferSrcOptimal, Dst.GetVkBuffer(), {Region});
}

} // namespace SoulEngine
