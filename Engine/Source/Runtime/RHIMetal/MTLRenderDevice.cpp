module;

#define NS_PRIVATE_IMPLEMENTATION
#define MTL_PRIVATE_IMPLEMENTATION
#define CA_PRIVATE_IMPLEMENTATION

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

/// @brief Keep metal-cpp ownership private and release the queue before its device.
struct MetalRenderDevice::NativeState {
    MetalContext                                                                       Context;
    MetalSwapchain                                                                     Swapchain;
    MetalImGuiRenderer                                                                 Overlay;
    MetalFrameContext*                                                                 Active = nullptr;
    std::vector<std::function<void(MetalFrameContext&, MTL4::ComputeCommandEncoder&)>> Uploads;

    MetalBlitPipelines BlitPipelines;
    MetalTextureHeap   Heap;

    // Render can wait on a slot concurrently with RHI publishing its next submission.
    std::mutex                            Mutex;
    std::vector<MetalFrameContext>        Slots;
    std::vector<std::shared_future<bool>> Published;
    Uint64                                Submitted = 0;
};

MetalRenderDevice::MetalRenderDevice()  = default;
MetalRenderDevice::~MetalRenderDevice() = default;

auto MetalRenderDevice::Initialize(IWindowSystem* WindowSys) -> std::expected<void, ErrorMessage> {
    if (m_State)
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
    auto State     = std::make_unique<NativeState>();
    State->Context = std::move(*Context);
    State->Slots   = std::move(*Slots);
    State->Published.resize(Count);
    if (WindowSys) {
        if (WindowSys->GetType() != WindowSystemType::Glfw || !WindowSys->IsValid())
            return std::unexpected(ErrorMessage("Metal requires a live GLFW window"));
        auto& Window = static_cast<GlfwWindowSystem&>(*WindowSys);
        if (auto R = State->Swapchain.Initialize(Window, *State->Context.Queue.get()); !R)
            return R;
        if (auto R = State->Overlay.Initialize(*State->Context.Device.get(), Window.GetNativeHandle()); !R) {
            State->Swapchain.Shutdown();
            return R;
        }
    }
    m_State = std::move(State);
    return {};
}

auto MetalRenderDevice::GetBackendType() const -> RHIBackendType {
    return RHIBackendType::Metal;
}

auto MetalRenderDevice::GetCommandQueue() const -> MTL4::CommandQueue* {
    return m_State ? m_State->Context.Queue.get() : nullptr;
}

auto MetalRenderDevice::CreateBuffer(StringView Name, const RHIBufferDesc& Desc)
    -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalBuffer::Create(*m_State->Context.Device.get(), Name, Desc);
}

auto MetalRenderDevice::CreateTexture(StringView Name, const RHITextureDesc& Desc)
    -> std::expected<RHIRef<RHITexture>, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalTexture::Create(*m_State->Context.Device.get(), Name, Desc);
}

auto MetalRenderDevice::CreateSampler(StringView Name, const RHISamplerDesc& Desc)
    -> std::expected<RHIRef<RHISampler>, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalSampler::Create(*m_State->Context.Device.get(), Name, Desc);
}

auto MetalRenderDevice::CreateReadback(StringView Name, Uint64 SizeBytes)
    -> std::expected<RHIRef<RHIReadback>, ErrorMessage> {
    if (!m_State || !SizeBytes)
        return std::unexpected(ErrorMessage("Metal readback requires an active device and nonzero capacity"));
    return MetalReadback::Create(*m_State->Context.Device.get(), Name, SizeBytes, m_State->Slots.size() + 1);
}

auto MetalRenderDevice::UploadBuffer(RHIRef<RHIBuffer> Buffer, std::span<const std::byte> Data)
    -> std::expected<void, ErrorMessage> {
    if (!m_State || !Buffer || Data.size() != Buffer->GetSize())
        return std::unexpected(ErrorMessage("Metal buffer upload requires the complete allocation"));
    auto Snapshot =
        NS::TransferPtr(m_State->Context.Device->newBuffer(Data.data(), Data.size(), MTL::ResourceStorageModeShared));
    if (!Snapshot)
        return std::unexpected(ErrorMessage("Metal buffer staging allocation failed"));
    return TaskGraph::Get().EnqueueFrameTask(ThreadQueue::RHI, [this, Buffer, Snapshot] {
        m_State->Uploads.emplace_back(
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
    if (!m_State || !Texture || Texture == m_State->Swapchain.GetBackBuffer() ||
        Texture->GetFormat() == RHIFormat::D32_SFLOAT || Texture->GetFormat() == RHIFormat::D32_SFLOAT_S8_UINT)
        return std::unexpected(ErrorMessage("Metal upload requires an allocated color texture"));
    const auto Row = Uint64(Texture->GetWidth()) * Texture->GetChannels();
    if (Data.size() != Row * Texture->GetHeight() ||
        Texture->GetChannels() != GetMetalFormat(Texture->GetFormat()).Bytes)
        return std::unexpected(ErrorMessage("Metal texture upload requires tightly packed mip zero"));
    auto Snapshot =
        NS::TransferPtr(m_State->Context.Device->newBuffer(Data.data(), Data.size(), MTL::ResourceStorageModeShared));
    if (!Snapshot)
        return std::unexpected(ErrorMessage("Metal texture staging allocation failed"));
    return TaskGraph::Get().EnqueueFrameTask(ThreadQueue::RHI, [this, Texture, Snapshot, Row] {
        m_State->Uploads.emplace_back(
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
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    for (const auto& Texture : Textures)
        if (!Texture || Texture == m_State->Swapchain.GetBackBuffer() ||
            !magic_enum::enum_flags_test(Texture->GetUsage(), RHITextureUsage::Sampled))
            return std::unexpected(ErrorMessage("Metal bindless textures must be ready and sampleable"));
    return TaskGraph::Get().EnqueueFrameTask(
        ThreadQueue::RHI,
        [this, Images = std::vector(Textures.begin(), Textures.end())] { m_State->Heap.Register(Images); });
}

auto MetalRenderDevice::FindBindlessTextureIndex(const RHIRef<RHITexture>& Texture) const -> std::optional<Uint32> {
    if (!m_State || !Texture)
        return std::nullopt;
    auto&            Heap = m_State->Heap;
    std::scoped_lock Lock(Heap.Mutex);
    if (const auto It = Heap.Indices.find(Texture->GetId()); It != Heap.Indices.end())
        return It->second;
    return std::nullopt;
}

auto MetalRenderDevice::CreateGraphicsPipeline(StringView Name, const RHIGraphicsPipelineDesc& Desc)
    -> std::expected<RHIRef<RHIGraphicsPipeline>, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalGraphicsPipeline::Create(Desc, *m_State->Context.Device.get(), Name);
}

auto MetalRenderDevice::CreateComputePipeline(StringView Name, const RHIComputePipelineDesc& Desc)
    -> std::expected<RHIRef<RHIComputePipeline>, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalComputePipeline::Create(Desc, *m_State->Context.Device.get(), Name);
}

auto MetalRenderDevice::GetBackBuffer() const -> RHIRef<RHITexture> {
    return m_State ? m_State->Swapchain.GetBackBuffer() : nullptr;
}

auto MetalRenderDevice::GetCurrentFrameIndex() const -> Uint32 {
    return m_State ? static_cast<Uint32>(m_State->Submitted % m_State->Slots.size()) : 0;
}

auto MetalRenderDevice::BeginFrame() -> std::expected<void, ErrorMessage> {
    if (!m_State || m_State->Active)
        return std::unexpected(ErrorMessage("Metal BeginFrame requires an idle frame"));
    auto& State = *m_State;
    if (State.Submitted >= State.Slots.size()) {
        if (auto R = WaitFinish({.Value = State.Submitted - State.Slots.size() + 1}); !R)
            return R;
    }

    // The RHI thread has no AppKit event loop. Retain only objects that cross the pool boundary.
    auto  Pool  = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto& Frame = State.Slots[GetCurrentFrameIndex()];
    Frame.Begin();
    State.Swapchain.Acquire();
    State.Active = &Frame;
    return {};
}

auto MetalRenderDevice::Tick() -> std::expected<void, ErrorMessage> {
    if (!m_State || !m_State->Active)
        return std::unexpected(ErrorMessage("Metal Tick requires an active frame"));
    if (!m_State->Uploads.empty()) {
        // Stage this frame's writes together before any graphics or compute consumers.
        auto  Pool    = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        auto* Encoder = m_State->Active->Command->computeCommandEncoder();
        if (!Encoder)
            return std::unexpected(ErrorMessage("Metal upload encoder unavailable"));
        SynchronizeMetal(*Encoder, MTL::StageBlit);
        bool First = true;
        for (const auto& Upload : m_State->Uploads) {
            // Two uploads can target the same allocation in one tick.
            if (!First)
                Encoder->barrierAfterEncoderStages(MTL::StageBlit, MTL::StageBlit, MTL4::VisibilityOptionDevice);
            First = false;
            Upload(*m_State->Active, *Encoder);
        }
        Encoder->endEncoding();
        m_State->Uploads.clear();
    }
    return {};
}

auto MetalRenderDevice::Execute(RenderResult& Result) -> std::expected<void, ErrorMessage> {
    if (!m_State || !m_State->Active)
        return std::unexpected(ErrorMessage("Metal Execute requires an active frame"));
    auto& Frame    = *m_State->Active;
    auto  Pool     = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto* Drawable = m_State->Swapchain.GetTexture();
    if (auto R = EncodeMetalCommands(Frame,
                                     Result.PassGraphs,
                                     m_State->Heap,
                                     m_State->BlitPipelines,
                                     m_State->Swapchain.GetBackBuffer(),
                                     Drawable);
        !R)
        return R;
    if (const auto& Overlay = Result.ImGuiPresentationOverlay)
        return m_State->Overlay.Encode(Frame, *Overlay, Drawable);
    return {};
}

auto MetalRenderDevice::EndFrame() -> std::expected<RHIFrameCompletion, ErrorMessage> {
    if (!m_State || !m_State->Active)
        return std::unexpected(ErrorMessage("Metal EndFrame requires an active frame"));
    auto  Pool  = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto& State = *m_State;
    auto& Frame = *State.Active;
    Frame.Residency->commit();
    Frame.Command->endCommandBuffer();
    auto Options = NS::TransferPtr(MTL4::CommitOptions::alloc()->init());
    Options->addFeedbackHandler(MTL4::CommitFeedbackHandlerFunction(
        [Feedback = Frame.Feedback](MTL4::CommitFeedback* Result) -> void { Feedback->set_value(!Result->error()); }));
    State.Swapchain.Wait(*State.Context.Queue.get());
    auto* Recorded = Frame.Command.get();
    State.Context.Queue->commit(&Recorded, 1, Options.get());
    State.Swapchain.Present(*State.Context.Queue.get());
    State.Active = nullptr;
    std::scoped_lock Lock(State.Mutex);
    State.Published[GetCurrentFrameIndex()] = Frame.Completion;
    return RHIFrameCompletion{.Value = ++State.Submitted};
}

auto MetalRenderDevice::WaitFinish(const RHIFrameCompletion& Completion) -> std::expected<void, ErrorMessage> {
    if (Completion.Value == 0)
        return {};
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    auto&                    State = *m_State;
    std::shared_future<bool> Done;
    {
        std::scoped_lock Lock(State.Mutex);
        if (Completion.Value > State.Submitted)
            return std::unexpected(ErrorMessage("Unknown Metal frame completion"));
        // BeginFrame waits before reusing a slot, so retired tokens are already complete.
        if (State.Submitted - Completion.Value >= State.Slots.size())
            return {};
        Done = State.Published[(Completion.Value - 1) % State.Slots.size()];
    }
    if (!Done.get())
        return std::unexpected(ErrorMessage(Format("Metal frame {} failed", Completion.Value)));
    return {};
}

auto MetalRenderDevice::WaitIdle() -> std::expected<void, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));

    // Cover native queue submissions as well as frames published through EndFrame.
    auto Pool  = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto Event = NS::TransferPtr(m_State->Context.Device->newSharedEvent());
    if (!Event)
        return std::unexpected(ErrorMessage("Metal idle event unavailable"));
    m_State->Context.Queue->signalEvent(Event.get(), 1);
    if (!Event->waitUntilSignaledValue(1, 60000))
        return std::unexpected(ErrorMessage("Metal queue idle timeout"));
    std::scoped_lock Lock(m_State->Mutex);
    for (const auto& Done : m_State->Published)
        if (Done.valid() && !Done.get())
            return std::unexpected(ErrorMessage("Metal frame failed before idle"));
    return {};
}

auto MetalRenderDevice::Shutdown() -> std::expected<void, ErrorMessage> {
    if (!m_State)
        return {};

    // Resolve any recorded readbacks before discarding an unfinished frame.
    if (auto* Frame = m_State->Active) {
        Frame->Command->endCommandBuffer();
        Frame->Feedback->set_value(false);
        m_State->Active = nullptr;
    }
    auto Result = WaitIdle();
    m_State->Overlay.Shutdown();
    m_State->Swapchain.Shutdown();
    m_State.reset();
    DrainRHIDeferredDeletions();
    return Result;
}

} // namespace SoulEngine
