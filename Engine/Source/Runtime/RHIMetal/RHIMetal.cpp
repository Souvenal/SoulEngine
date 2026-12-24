module;

#include "MetalWindow.h"
#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>
#include <entt/entt.hpp>

module RHIMetal;

import Core;
import RHI;
import WindowSystem;
import WindowSystem.Glfw;
import std;

namespace SoulEngine {

/// @brief Stable Render target whose pixel extent follows Game thread resize events.
class MetalBackBuffer final : public RHITexture {
  public:
    /// @brief Describe the layer's single BGRA color attachment.
    explicit MetalBackBuffer(FramebufferExtent Extent)
        : RHITexture("Metal back buffer",
                     RHITextureDesc{.Format      = RHIFormat::B8G8R8A8_UNORM,
                                    .Usage       = RHITextureUsage::RenderTarget | RHITextureUsage::TransferDst,
                                    .MemoryUsage = RHIMemoryUsage::GpuOnly}),
          m_Extent(Extent) {}

    /// @brief Publish the new pixel dimensions together to Render and RHI.
    auto Resize(const FramebufferResizeEvent& Event) -> void {
        m_Extent.store(Event.CurrentExtent);
    }
    /// @brief Snapshot both dimensions before acquiring a drawable.
    [[nodiscard]] auto GetExtent() const -> FramebufferExtent {
        return m_Extent.load();
    }
    /// @brief Read the framebuffer width in pixels.
    [[nodiscard]] auto GetWidth() const noexcept -> Uint32 override {
        return GetExtent().Width;
    }
    /// @brief Read the framebuffer height in pixels.
    [[nodiscard]] auto GetHeight() const noexcept -> Uint32 override {
        return GetExtent().Height;
    }

  private:
    std::atomic<FramebufferExtent> m_Extent;
};

/// @brief Keep metal-cpp ownership private and release the queue before its device.
struct MetalRenderDevice::NativeState {
    NS::SharedPtr<MTL::Device>        Device;
    NS::SharedPtr<MTL::CommandQueue>  Queue;
    GlfwWindowSystem*                 Window = nullptr;
    NS::SharedPtr<CA::MetalLayer>     Layer;
    RHIRef<RHITexture>                BackBuffer;
    NS::SharedPtr<CA::MetalDrawable>  Drawable;
    NS::SharedPtr<MTL::CommandBuffer> Command;

    // Render can wait on a slot concurrently with RHI publishing its next submission.
    std::mutex                                     Mutex;
    std::vector<NS::SharedPtr<MTL::CommandBuffer>> Slots;
    Uint64                                         Submitted = 0;
};

MetalRenderDevice::MetalRenderDevice()  = default;
MetalRenderDevice::~MetalRenderDevice() = default;

auto MetalRenderDevice::Initialize(IWindowSystem* WindowSys) -> std::expected<void, ErrorMessage> {
    if (m_State)
        return std::unexpected(ErrorMessage("Metal device is already initialized"));

    // Publish both objects together so a failed attempt leaves the device ready to retry.
    auto Pool   = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto Device = NS::TransferPtr(MTL::CreateSystemDefaultDevice());
    if (!Device)
        return std::unexpected(ErrorMessage("Metal could not acquire the default device"));
    auto Queue = NS::TransferPtr(Device->newCommandQueue());
    if (!Queue)
        return std::unexpected(ErrorMessage("Metal could not create a command queue"));

    auto State       = std::make_unique<NativeState>();
    State->Device    = std::move(Device);
    State->Queue     = std::move(Queue);
    const auto Count = CVarManager::Get().Find<Int32>("Render.FramesInFlight").value_or(2);
    if (Count <= 0 || Count > 3)
        return std::unexpected(ErrorMessage("Metal requires one to three frames in flight"));
    State->Slots.resize(Count);
    if (WindowSys) {
        if (WindowSys->GetType() != WindowSystemType::Glfw || !WindowSys->IsValid())
            return std::unexpected(ErrorMessage("Metal requires a live GLFW window"));
        State->Window = static_cast<GlfwWindowSystem*>(WindowSys);
        State->Layer  = NS::RetainPtr(CA::MetalLayer::layer());
        if (!State->Layer)
            return std::unexpected(ErrorMessage("Failed to create CAMetalLayer"));
        State->Layer->setDevice(State->Device.get());
        State->Layer->setPixelFormat(MTL::PixelFormatBGRA8Unorm);
        State->Layer->setFramebufferOnly(false);

        auto  Target      = std::make_unique<MetalBackBuffer>(WindowSys->GetFramebufferExtent());
        auto& BackBuffer  = *Target;
        State->BackBuffer = RHIRef<RHITexture>::Create();
        if (auto R = State->BackBuffer.Publish(std::move(Target), RHIRefState::Ready); !R)
            return R;
        WindowSys->GetEventDispatcher().sink<FramebufferResizeEvent>().connect<&MetalBackBuffer::Resize>(BackBuffer);
        SetMetalLayer(State->Window->GetNativeHandle(), State->Layer.get());
    }
    m_State = std::move(State);
    return {};
}

auto MetalRenderDevice::GetBackendType() const -> RHIBackendType {
    return RHIBackendType::Metal;
}

auto MetalRenderDevice::GetCommandQueue() const -> MTL::CommandQueue* {
    return m_State ? m_State->Queue.get() : nullptr;
}

auto MetalRenderDevice::GetBackBuffer() const -> RHIRef<RHITexture> {
    return m_State ? m_State->BackBuffer : nullptr;
}

auto MetalRenderDevice::GetCurrentFrameIndex() const -> Uint32 {
    return m_State ? static_cast<Uint32>(m_State->Submitted % m_State->Slots.size()) : 0;
}

auto MetalRenderDevice::BeginFrame() -> std::expected<void, ErrorMessage> {
    if (!m_State || m_State->Command)
        return std::unexpected(ErrorMessage("Metal BeginFrame requires an idle frame"));
    auto& State = *m_State;
    if (State.Submitted >= State.Slots.size()) {
        if (auto R = WaitFinish({.Value = State.Submitted - State.Slots.size() + 1}); !R)
            return R;
    }

    // The RHI thread has no AppKit event loop. Retain only objects that cross the pool boundary.
    auto Pool    = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto Command = NS::RetainPtr(State.Queue->commandBuffer());
    if (!Command)
        return std::unexpected(ErrorMessage("Failed to allocate Metal frame command buffer"));
    if (State.Layer) {
        const auto Extent = static_cast<MetalBackBuffer&>(*State.BackBuffer).GetExtent();
        if (Extent.Width > 0 && Extent.Height > 0) {
            const auto Size = CGSizeMake(Extent.Width, Extent.Height);
            if (!CGSizeEqualToSize(Size, State.Layer->drawableSize()))
                State.Layer->setDrawableSize(Size);
            State.Drawable = NS::RetainPtr(State.Layer->nextDrawable());
        }
    }
    State.Command = std::move(Command);
    return {};
}

auto MetalRenderDevice::Tick() -> std::expected<void, ErrorMessage> {
    if (!m_State || !m_State->Command)
        return std::unexpected(ErrorMessage("Metal Tick requires an active frame"));
    return {};
}

auto MetalRenderDevice::Execute(RenderResult& Result) -> std::expected<void, ErrorMessage> {
    if (!m_State || !m_State->Command)
        return std::unexpected(ErrorMessage("Metal Execute requires an active frame"));
    if (Result.ImGuiPresentationOverlay)
        return std::unexpected(ErrorMessage("Metal cannot encode the ImGui overlay"));
    auto Pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    for (const auto& Graph : Result.PassGraphs) {
        for (const auto& Node : Graph.Nodes) {
            const auto* Pass = std::get_if<RHIGraphicsPassPayload>(&Node.Payload);
            if (!Pass || !Pass->Commands.GetCommands().empty() || Pass->Attachments.DepthAttachment ||
                Pass->Attachments.ColorAttachments.size() != 1)
                return std::unexpected(ErrorMessage(Format("Unsupported Metal pass '{}'", Node.Name)));
            const auto& Target = Pass->Attachments.ColorAttachments.front();
            const auto* Color  = std::get_if<std::array<Float32, 4>>(&Target.ClearValue);
            if (!Target.Clear || !Color || !Target.View.Texture || Target.View.Texture != m_State->BackBuffer ||
                Target.View.Range.BaseMipLevel != 0)
                return std::unexpected(ErrorMessage("Expected a floating-point Metal back buffer clear"));
            // A minimized or occluded window can temporarily have no drawable.
            if (!m_State->Drawable)
                continue;
            auto* Desc       = MTL::RenderPassDescriptor::renderPassDescriptor();
            auto* Attachment = Desc->colorAttachments()->object(0);
            Attachment->setTexture(m_State->Drawable->texture());
            Attachment->setLoadAction(MTL::LoadActionClear);
            Attachment->setStoreAction(MTL::StoreActionStore);
            Attachment->setClearColor(MTL::ClearColor::Make((*Color)[0], (*Color)[1], (*Color)[2], (*Color)[3]));
            auto* Encoder = m_State->Command->renderCommandEncoder(Desc);
            if (!Encoder)
                return std::unexpected(ErrorMessage("Failed to begin Metal render pass"));
            Encoder->endEncoding();
        }
    }
    return {};
}

auto MetalRenderDevice::EndFrame() -> std::expected<RHIFrameCompletion, ErrorMessage> {
    if (!m_State || !m_State->Command)
        return std::unexpected(ErrorMessage("Metal EndFrame requires an active frame"));
    auto  Pool  = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto& State = *m_State;
    if (State.Drawable)
        State.Command->presentDrawable(State.Drawable.get());
    State.Command->commit();
    State.Drawable.reset();
    std::scoped_lock Lock(State.Mutex);
    State.Slots[GetCurrentFrameIndex()] = std::move(State.Command);
    return RHIFrameCompletion{.Value = ++State.Submitted};
}

auto MetalRenderDevice::WaitFinish(const RHIFrameCompletion& Completion) -> std::expected<void, ErrorMessage> {
    if (Completion.Value == 0)
        return {};
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    auto&                             State = *m_State;
    NS::SharedPtr<MTL::CommandBuffer> Command;
    {
        std::scoped_lock Lock(State.Mutex);
        if (Completion.Value > State.Submitted)
            return std::unexpected(ErrorMessage("Unknown Metal frame completion"));
        // BeginFrame waits before reusing a slot, so retired tokens are already complete.
        if (State.Submitted - Completion.Value >= State.Slots.size())
            return {};
        Command = State.Slots[(Completion.Value - 1) % State.Slots.size()];
    }
    auto Pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    Command->waitUntilCompleted();
    if (Command->status() != MTL::CommandBufferStatusCompleted)
        return std::unexpected(ErrorMessage(Format("Metal frame {} failed", Completion.Value)));
    return {};
}

auto MetalRenderDevice::WaitIdle() -> std::expected<void, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));

    // An empty command buffer completes after previously submitted work on this queue.
    auto  Pool    = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto* Command = m_State->Queue->commandBuffer();
    if (!Command)
        return std::unexpected(ErrorMessage("Metal could not allocate a command buffer for WaitIdle"));
    Command->commit();
    Command->waitUntilCompleted();
    if (Command->status() != MTL::CommandBufferStatusCompleted)
        return std::unexpected(ErrorMessage("Metal failed to complete the WaitIdle command buffer"));
    return {};
}

auto MetalRenderDevice::Shutdown() -> std::expected<void, ErrorMessage> {
    if (!m_State)
        return {};

    auto Result = WaitIdle();
    if (m_State->Window) {
        auto& Target = static_cast<MetalBackBuffer&>(*m_State->BackBuffer);
        m_State->Window->GetEventDispatcher().sink<FramebufferResizeEvent>().disconnect<&MetalBackBuffer::Resize>(
            Target);
        SetMetalLayer(m_State->Window->GetNativeHandle(), nullptr);
    }
    m_State.reset();
    DrainRHIDeferredDeletions();
    return Result;
}

} // namespace SoulEngine
