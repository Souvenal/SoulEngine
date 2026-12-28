module;

#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>
#include <magic_enum/magic_enum_flags.hpp>

module RHIMetal.RenderDevice;

import Core;
import TaskGraph;
import RHI;
import WindowSystem;
import WindowSystem.Glfw;
import RHIMetal.FrameContext;
import RHIMetal.Types;
import RHIMetal.Buffer;
import RHIMetal.Texture;
import RHIMetal.Sampler;
import RHIMetal.Readback;
import RHIMetal.Swapchain;
import RHIMetal.ImGuiRenderer;
import RHIMetal.Context;
import RHIMetal.Binding;
import RHIMetal.Pipeline;
import RHIMetal.Command;
import std;

namespace SoulEngine {

MetalRenderDevice::MetalRenderDevice() = default;
MetalRenderDevice::~MetalRenderDevice() {
    (void)Shutdown();
}

auto MetalRenderDevice::Initialize(IWindowSystem* WindowSys) -> std::expected<void, ErrorMessage> {
    if (m_Context.Device)
        return std::unexpected(ErrorMessage("Metal device is already initialized"));

    // Publish both objects together so a failed attempt leaves the device ready to retry.
    auto Pool    = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto Context = MetalContext::Create();
    if (!Context)
        return std::unexpected(Context.error());
    const auto Count = CVarManager::Get().Find<Int32>("Render.FramesInFlight").value_or(2);
    if (Count <= 0 || Count > 3)
        return std::unexpected(ErrorMessage("Metal requires one to three frames in flight"));
    auto Slots = MetalFrameContext::CreateSlots(*Context->Device.get(), Count);
    if (!Slots)
        return std::unexpected(Slots.error());
    m_Context = std::move(*Context);
    m_Slots   = std::move(*Slots);
    m_Published.resize(Count);
    if (WindowSys) {
        if (WindowSys->GetType() != WindowSystemType::Glfw || !WindowSys->IsValid())
            return std::unexpected(ErrorMessage("Metal requires a live GLFW window"));
        auto& Window = static_cast<GlfwWindowSystem&>(*WindowSys);
        if (auto R = m_Swapchain.Initialize(Window, *m_Context.Queue.get()); !R)
            return R;
        if (auto R = m_Overlay.Initialize(*m_Context.Queue.get(), Window.GetNativeHandle(), Count); !R) {
            m_Swapchain.Shutdown();
            return R;
        }
    }
    return {};
}

auto MetalRenderDevice::GetBackendType() const -> RHIBackendType {
    return RHIBackendType::Metal;
}

auto MetalRenderDevice::GetCommandQueue() const -> MTL4::CommandQueue* {
    return m_Context.Device ? m_Context.Queue.get() : nullptr;
}

auto MetalRenderDevice::CreateBuffer(StringView Name, const RHIBufferDesc& Desc)
    -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> {
    if (!m_Context.Device)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalBuffer::Create(*m_Context.Device.get(), Name, Desc);
}

auto MetalRenderDevice::CreateTexture(StringView Name, const RHITextureDesc& Desc)
    -> std::expected<RHIRef<RHITexture>, ErrorMessage> {
    if (!m_Context.Device)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalTexture::Create(*m_Context.Device.get(), Name, Desc);
}

auto MetalRenderDevice::CreateSampler(StringView Name, const RHISamplerDesc& Desc)
    -> std::expected<RHIRef<RHISampler>, ErrorMessage> {
    if (!m_Context.Device)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalSampler::Create(*m_Context.Device.get(), Name, Desc);
}

auto MetalRenderDevice::CreateReadback(StringView Name, Uint64 SizeBytes)
    -> std::expected<RHIRef<RHIReadback>, ErrorMessage> {
    if (!m_Context.Device || !SizeBytes)
        return std::unexpected(ErrorMessage("Metal readback requires an active device and nonzero capacity"));
    return MetalReadback::Create(*m_Context.Device.get(), Name, SizeBytes, m_Slots.size() + 1);
}

auto MetalRenderDevice::UploadBuffer(RHIRef<RHIBuffer> Buffer, std::span<const std::byte> Data)
    -> std::expected<void, ErrorMessage> {
    if (!m_Context.Device || !Buffer || Data.size() != Buffer->GetSize())
        return std::unexpected(ErrorMessage("Metal buffer upload requires the complete allocation"));
    auto Snapshot =
        NS::TransferPtr(m_Context.Device->newBuffer(Data.data(), Data.size(), MTL::ResourceStorageModeShared));
    if (!Snapshot)
        return std::unexpected(ErrorMessage("Metal buffer staging allocation failed"));
    return TaskGraph::Get().EnqueueFrameTask(ThreadQueue::RHI, [this, Buffer, Snapshot] {
        m_Uploads.emplace_back(
            [Buffer, Snapshot](MetalFrameContext& Frame, MTL4::ComputeCommandEncoder& Encoder) -> void {
                Encoder.copyFromBuffer(Frame.Use(Snapshot.get()),
                                       0,
                                       Frame.Use(static_cast<MetalBuffer&>(*Buffer).GetBuffer()),
                                       0,
                                       Buffer->GetSize());
            });
    });
}

auto MetalRenderDevice::UploadTexture(RHIRef<RHITexture> Texture, std::span<const std::byte> Data)
    -> std::expected<void, ErrorMessage> {
    if (!m_Context.Device || !Texture || Texture == m_Swapchain.GetBackBuffer() ||
        Texture->GetFormat() == RHIFormat::D32_SFLOAT || Texture->GetFormat() == RHIFormat::D32_SFLOAT_S8_UINT)
        return std::unexpected(ErrorMessage("Metal upload requires an allocated color texture"));
    const auto Row = Uint64(Texture->GetWidth()) * Texture->GetChannels();
    if (Data.size() != Row * Texture->GetHeight() ||
        Texture->GetChannels() != GetMetalFormat(Texture->GetFormat()).Bytes)
        return std::unexpected(ErrorMessage("Metal texture upload requires tightly packed mip zero"));
    auto Snapshot =
        NS::TransferPtr(m_Context.Device->newBuffer(Data.data(), Data.size(), MTL::ResourceStorageModeShared));
    if (!Snapshot)
        return std::unexpected(ErrorMessage("Metal texture staging allocation failed"));
    return TaskGraph::Get().EnqueueFrameTask(ThreadQueue::RHI, [this, Texture, Snapshot, Row] {
        m_Uploads.emplace_back(
            [Texture, Snapshot, Row](MetalFrameContext& Frame, MTL4::ComputeCommandEncoder& Encoder) -> void {
                auto* Image = Frame.Use(static_cast<MetalTexture&>(*Texture).GetTexture());
                Encoder.copyFromBuffer(Frame.Use(Snapshot.get()),
                                       0,
                                       Row,
                                       0,
                                       MTL::Size::Make(Image->width(), Image->height(), 1),
                                       Image,
                                       0,
                                       0,
                                       MTL::Origin::Make(0, 0, 0));
                if (Texture->GetMipLevelCount() > 1) {
                    Encoder.barrierAfterEncoderStages(MTL::StageBlit, MTL::StageBlit, MTL4::VisibilityOptionDevice);
                    Encoder.generateMipmaps(Image);
                }
            });
    });
}

auto MetalRenderDevice::RegisterBindlessTextures(std::span<const RHIRef<RHITexture>> Textures)
    -> std::expected<void, ErrorMessage> {
    if (!m_Context.Device)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    for (const auto& Texture : Textures)
        if (!Texture || Texture == m_Swapchain.GetBackBuffer() ||
            !magic_enum::enum_flags_test(Texture->GetUsage(), RHITextureUsage::Sampled))
            return std::unexpected(ErrorMessage("Metal bindless textures must be ready and sampleable"));
    return TaskGraph::Get().EnqueueFrameTask(
        ThreadQueue::RHI, [this, Images = std::vector(Textures.begin(), Textures.end())] { m_Heap.Register(Images); });
}

auto MetalRenderDevice::FindBindlessTextureHandle(const RHIRef<RHITexture>& Texture) const
    -> std::optional<RHIBindlessTextureHandle> {
    if (!m_Context.Device || !Texture)
        return std::nullopt;
    auto&            Heap = m_Heap;
    std::scoped_lock Lock(Heap.Mutex);
    if (const auto It = Heap.Indices.find(Texture->GetId()); It != Heap.Indices.end())
        return std::bit_cast<RHIBindlessTextureHandle>(std::array<Uint32, 2>{It->second, 0});
    return std::nullopt;
}

auto MetalRenderDevice::CreateGraphicsPipeline(StringView Name, const RHIGraphicsPipelineDesc& Desc)
    -> std::expected<RHIRef<RHIGraphicsPipeline>, ErrorMessage> {
    if (!m_Context.Device)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalGraphicsPipeline::Create(Desc, *m_Context.Device.get(), Name);
}

auto MetalRenderDevice::CreateComputePipeline(StringView Name, const RHIComputePipelineDesc& Desc)
    -> std::expected<RHIRef<RHIComputePipeline>, ErrorMessage> {
    if (!m_Context.Device)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalComputePipeline::Create(Desc, *m_Context.Device.get(), Name);
}

auto MetalRenderDevice::GetBackBuffer() const -> RHIRef<RHITexture> {
    return m_Context.Device ? m_Swapchain.GetBackBuffer() : nullptr;
}

auto MetalRenderDevice::GetCurrentFrameIndex() const -> Uint32 {
    return m_Context.Device ? static_cast<Uint32>(m_Submitted % m_Slots.size()) : 0;
}

auto MetalRenderDevice::BeginFrame() -> std::expected<void, ErrorMessage> {
    if (!m_Context.Device || m_Active)
        return std::unexpected(ErrorMessage("Metal BeginFrame requires an idle frame"));
    auto& State = *this;
    if (State.m_Submitted >= State.m_Slots.size()) {
        if (auto R = WaitFinish({.Value = State.m_Submitted - State.m_Slots.size() + 1}); !R)
            return R;
    }

    // The RHI thread has no AppKit event loop. Retain only objects that cross the pool boundary.
    auto  Pool  = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto& Frame = State.m_Slots[GetCurrentFrameIndex()];
    Frame.Begin();
    State.m_Swapchain.Acquire();
    State.m_Active = &Frame;
    return {};
}

auto MetalRenderDevice::Tick() -> std::expected<void, ErrorMessage> {
    if (!m_Context.Device || !m_Active)
        return std::unexpected(ErrorMessage("Metal Tick requires an active frame"));
    if (!m_Uploads.empty()) {
        // Stage this frame's writes together before any graphics or compute consumers.
        auto  Pool    = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        auto* Encoder = m_Active->Command->computeCommandEncoder();
        if (!Encoder)
            return std::unexpected(ErrorMessage("Metal upload encoder unavailable"));
        SynchronizeMetal(*Encoder, MTL::StageBlit);
        bool First = true;
        for (const auto& Upload : m_Uploads) {
            // Two uploads can target the same allocation in one tick.
            if (!First)
                Encoder->barrierAfterEncoderStages(MTL::StageBlit, MTL::StageBlit, MTL4::VisibilityOptionDevice);
            First = false;
            Upload(*m_Active, *Encoder);
        }
        Encoder->endEncoding();
        m_Uploads.clear();
    }
    return {};
}

auto MetalRenderDevice::Execute(RenderResult& Result) -> std::expected<void, ErrorMessage> {
    if (!m_Context.Device || !m_Active)
        return std::unexpected(ErrorMessage("Metal Execute requires an active frame"));
    auto& Frame    = *m_Active;
    auto  Pool     = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto* Drawable = m_Swapchain.GetTexture();
    if (auto R = EncodeMetalCommands(
            Frame, Result.PassGraphs, m_Heap, m_BlitPipelines, m_Swapchain.GetBackBuffer(), Drawable);
        !R)
        return R;
    if (const auto& Overlay = Result.ImGuiPresentationOverlay)
        return m_Overlay.Encode(Frame, *Overlay, Drawable, GetCurrentFrameIndex());
    return {};
}

auto MetalRenderDevice::EndFrame() -> std::expected<RHIFrameCompletion, ErrorMessage> {
    if (!m_Context.Device || !m_Active)
        return std::unexpected(ErrorMessage("Metal EndFrame requires an active frame"));
    auto  Pool  = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto& State = *this;
    auto& Frame = *State.m_Active;
    Frame.Residency->commit();
    Frame.Command->endCommandBuffer();
    auto Options = NS::TransferPtr(MTL4::CommitOptions::alloc()->init());
    Options->addFeedbackHandler(MTL4::CommitFeedbackHandlerFunction(
        [Feedback = Frame.Feedback](MTL4::CommitFeedback* Result) -> void { Feedback->set_value(!Result->error()); }));
    State.m_Swapchain.Wait(*State.m_Context.Queue.get());
    auto* Recorded = Frame.Command.get();
    State.m_Context.Queue->commit(&Recorded, 1, Options.get());
    State.m_Swapchain.Present(*State.m_Context.Queue.get());
    State.m_Active = nullptr;
    std::scoped_lock Lock(State.m_Mutex);
    State.m_Published[GetCurrentFrameIndex()] = Frame.Completion;
    return RHIFrameCompletion{.Value = ++State.m_Submitted};
}

auto MetalRenderDevice::WaitFinish(const RHIFrameCompletion& Completion) -> std::expected<void, ErrorMessage> {
    if (Completion.Value == 0)
        return {};
    if (!m_Context.Device)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    auto&                    State = *this;
    std::shared_future<bool> Done;
    {
        std::scoped_lock Lock(State.m_Mutex);
        if (Completion.Value > State.m_Submitted)
            return std::unexpected(ErrorMessage("Unknown Metal frame completion"));
        // BeginFrame waits before reusing a slot, so retired tokens are already complete.
        if (State.m_Submitted - Completion.Value >= State.m_Slots.size())
            return {};
        Done = State.m_Published[(Completion.Value - 1) % State.m_Slots.size()];
    }
    if (!Done.get())
        return std::unexpected(ErrorMessage(Format("Metal frame {} failed", Completion.Value)));
    return {};
}

auto MetalRenderDevice::WaitIdle() -> std::expected<void, ErrorMessage> {
    if (!m_Context.Device)
        return std::unexpected(ErrorMessage("Metal device is inactive"));

    // Cover native queue submissions as well as frames published through EndFrame.
    auto Pool  = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto Event = NS::TransferPtr(m_Context.Device->newSharedEvent());
    if (!Event)
        return std::unexpected(ErrorMessage("Metal idle event unavailable"));
    m_Context.Queue->signalEvent(Event.get(), 1);
    if (!Event->waitUntilSignaledValue(1, 60000))
        return std::unexpected(ErrorMessage("Metal queue idle timeout"));
    std::scoped_lock Lock(m_Mutex);
    for (const auto& Done : m_Published)
        if (Done.valid() && !Done.get())
            return std::unexpected(ErrorMessage("Metal frame failed before idle"));
    return {};
}

auto MetalRenderDevice::Shutdown() -> std::expected<void, ErrorMessage> {
    if (!m_Context.Device)
        return {};

    // Resolve any recorded readbacks before discarding an unfinished frame.
    if (auto* Frame = m_Active) {
        Frame->Command->endCommandBuffer();
        Frame->Feedback->set_value(false);
        m_Active = nullptr;
    }
    auto Result = WaitIdle();
    m_Overlay.Shutdown();
    m_Swapchain.Shutdown();
    m_Context = {};
    m_Slots.clear();
    m_Published.clear();
    m_Uploads.clear();
    m_Active    = nullptr;
    m_Submitted = 0;
    DrainRHIDeferredDeletions();
    return Result;
}

} // namespace SoulEngine
