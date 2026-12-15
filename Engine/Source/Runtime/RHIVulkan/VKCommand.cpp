module;

module RHIVulkan.Command;

import Core;
import RHI;
import vulkan;
import std;
import magic_enum;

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
      m_RequiredSlots(Other.m_RequiredSlots),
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
        .transform([&Buf, &Pipeline] { return VulkanGraphicsCmdVisitor(Buf, Pipeline.RequiredVertexBufferSlots()); });
}

auto VulkanGraphicsCmdVisitor::operator()(const RHISetViewportCmd& Cmd) -> void {
    m_Buf.setViewport(0, {vk::Viewport{Cmd.X, Cmd.Y + Cmd.Height, Cmd.Width, -Cmd.Height, Cmd.MinDepth, Cmd.MaxDepth}});
}

auto VulkanGraphicsCmdVisitor::operator()(const RHISetScissorCmd& Cmd) -> void {
    m_Buf.setScissor(0, {vk::Rect2D{{Cmd.X, Cmd.Y}, {Cmd.Width, Cmd.Height}}});
}

auto VulkanGraphicsCmdVisitor::operator()(const RHIDrawCmd& Cmd) -> void {
    m_Buf.draw(Cmd.VertexCount, 1, 0, 0);
}

/// @brief Resolve a nonempty view of a persistent buffer created for the requested input role.
[[nodiscard]] auto ResolveDrawBuffer(const RHIBufferView& View, RHIBufferUsage Usage) -> const VulkanBuffer* {
    const auto* Buffer = View.Buffer.TryGet();
    if (!Buffer || Buffer->GetLifetime() != RHILifetime::Persistent || View.Usage != Usage ||
        !magic_enum::enum_flags_test(Buffer->GetUsage(), Usage) || View.Offset >= Buffer->GetSize() ||
        View.Range == 0 || (View.Range != kRHIWholeBuffer && View.Range > Buffer->GetSize() - View.Offset))
        return nullptr;

    return static_cast<const VulkanBuffer*>(Buffer);
}

auto VulkanGraphicsCmdVisitor::operator()(const RHIDrawIndexedCmd& Cmd) -> void {
    if (Cmd.IndexCount == 0 || Cmd.InstanceCount == 0)
        return;

    if (Cmd.VertexBuffers.size() < m_RequiredSlots) {
        m_Error = ErrorMessage("Indexed draw is missing vertex buffers required by the pipeline");
        return;
    }
    if (Cmd.VertexBuffers.size() > VulkanCapability::Get().GetProperties().limits.maxVertexInputBindings) {
        m_Error = ErrorMessage("Indexed draw exceeds Vulkan maxVertexInputBindings");
        return;
    }
    const auto* Indices = ResolveDrawBuffer(Cmd.Indices, RHIBufferUsage::Index);
    if (!Indices || Cmd.Indices.Offset % sizeof(Uint32) != 0) {
        m_Error = ErrorMessage("Direct indexed draw requires a valid aligned index buffer view");
        return;
    }
    const Uint64 IndexBytes =
        Cmd.Indices.Range == kRHIWholeBuffer ? Indices->GetSize() - Cmd.Indices.Offset : Cmd.Indices.Range;
    if (Cmd.IndexCount > IndexBytes / sizeof(Uint32)) {
        m_Error = ErrorMessage("Direct indexed draw exceeds its index buffer view");
        return;
    }

    // Reuse the native binding arrays across draws in this rendering scope.
    m_VertexBuffers.clear();
    m_VertexOffsets.clear();
    for (const auto& View : Cmd.VertexBuffers) {
        const auto* Vertices = ResolveDrawBuffer(View, RHIBufferUsage::Vertex);
        if (!Vertices) {
            m_Error = ErrorMessage("Direct indexed draw references an invalid vertex buffer view");
            return;
        }
        m_VertexBuffers.push_back(Vertices->GetVkBuffer());
        m_VertexOffsets.push_back(View.Offset);
    }
    if (!m_VertexBuffers.empty())
        m_Buf.bindVertexBuffers(0, m_VertexBuffers, m_VertexOffsets);
    m_Buf.bindIndexBuffer(Indices->GetVkBuffer(), Cmd.Indices.Offset, vk::IndexType::eUint32);
    m_Buf.drawIndexed(Cmd.IndexCount, Cmd.InstanceCount, 0, 0, Cmd.FirstInstance);
}

auto VulkanGraphicsCmdVisitor::operator()(const RHIDrawIndirectCmd& Cmd) -> void {
    const auto* StorageBuffer = Cmd.IndirectBuffer.TryGet();
    if (!StorageBuffer) {
        m_Error = ErrorMessage("Indirect draw references an invalid transient storage buffer");
        return;
    }
    const auto& Indirect = static_cast<const VulkanBuffer&>(*StorageBuffer);
    if (Cmd.Offset > Indirect.GetSize() || Cmd.Stride < sizeof(Uint32) * 4 ||
        Cmd.DrawCount > (Indirect.GetSize() - Cmd.Offset) / Cmd.Stride) {
        m_Error = ErrorMessage("Indirect draw range exceeds its transient buffer");
        return;
    }
    if (Cmd.DrawCount > VulkanCapability::Get().GetProperties().limits.maxDrawIndirectCount) {
        m_Error = ErrorMessage("Indirect draw count exceeds Vulkan maxDrawIndirectCount");
        return;
    }
    const auto Prop = Indirect.GetProp<TransientBufferProp>();
    if (!Prop) {
        m_Error = ErrorMessage("Indirect draw buffer has no transient state");
        return;
    }
    m_Buf.drawIndirect(Indirect.GetVkBuffer(), Prop->get().Allocation.Offset + Cmd.Offset, Cmd.DrawCount, Cmd.Stride);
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
    const auto* SourcePtr = Cmd.Source.TryGet();
    auto*       TargetPtr = Cmd.Target.TryGet();
    if (!SourcePtr || !TargetPtr) {
        m_Error = ErrorMessage("Texture-readback references resources that are not ready");
        return;
    }
    const auto& Src = static_cast<const VulkanTexture&>(*SourcePtr);
    auto&       Dst = static_cast<VulkanReadback&>(*TargetPtr);
    if (Cmd.SrcX + Cmd.SrcWidth > Src.GetWidth() || Cmd.SrcY + Cmd.SrcHeight > Src.GetHeight()) {
        m_Error = ErrorMessage("Texture-readback source region exceeds the source target");
        return;
    }
    // The picking contract keeps payloads at one 32-bit texel; larger regions must stay within the slot.
    const Uint64 PayloadBytes = static_cast<Uint64>(Cmd.SrcWidth) * Cmd.SrcHeight * sizeof(Uint32);
    if (PayloadBytes > Dst.GetSize()) {
        m_Error = ErrorMessage("Texture-readback payload exceeds the target size");
        return;
    }
    const auto Offset = Dst.AllocateWriteOffset();

    const vk::BufferImageCopy Region{
        .bufferOffset      = Offset,
        .bufferRowLength   = 0,
        .bufferImageHeight = 0,
        .imageSubresource  = {.aspectMask     = ToVkImageAspect(Src.GetFormat()),
                              .mipLevel       = 0,
                              .baseArrayLayer = 0,
                              .layerCount     = 1},
        .imageOffset       = {static_cast<Int32>(Cmd.SrcX), static_cast<Int32>(Cmd.SrcY), 0},
        .imageExtent       = {Cmd.SrcWidth, Cmd.SrcHeight, 1},
    };
    m_Buf.copyImageToBuffer(Src.GetVkImage(), vk::ImageLayout::eTransferSrcOptimal, Dst.GetVkBuffer(), {Region});
}

} // namespace SoulEngine
