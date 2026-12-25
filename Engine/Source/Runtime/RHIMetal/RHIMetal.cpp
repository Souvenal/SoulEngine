module;

#define NS_PRIVATE_IMPLEMENTATION
#define MTL_PRIVATE_IMPLEMENTATION
#define CA_PRIVATE_IMPLEMENTATION

#include "MetalWindow.h"
#include "MetalImGui.h"
#include <imgui.h>
#include <imgui_impl_glfw.h>
#define IMGUI_IMPL_METAL_CPP
#include <imgui_impl_metal.h>
#include <imgui_threaded_rendering.h>
#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>
#include <entt/entt.hpp>
#include <magic_enum/magic_enum_flags.hpp>

module RHIMetal;

import Core;
import TaskGraph;
import RHI;
import WindowSystem;
import WindowSystem.Glfw;
import :Resources;
import :Blit;
import :Bindings;
import :Compute;
import :Graphics;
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

    std::vector<std::function<void(MTL::BlitCommandEncoder&)>> Uploads;

    MetalBlitPipelines BlitPipelines;
    MetalTextureHeap   Heap;

    bool IsImGuiInitialized = false;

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

        if (ImGui::GetCurrentContext()) {
            if (!ImGui_ImplGlfw_InitForOther(State->Window->GetNativeHandle(), true))
                return std::unexpected(ErrorMessage("Metal ImGui platform initialization failed"));
            if (!InitializeMetalImGui(State->Device.get())) {
                ImGui_ImplGlfw_Shutdown();
                return std::unexpected(ErrorMessage("Metal ImGui renderer initialization failed"));
            }
            State->IsImGuiInitialized = true;
        }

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

auto MetalRenderDevice::CreateReadback(StringView Name, Uint64 SizeBytes)
    -> std::expected<RHIRef<RHIReadback>, ErrorMessage> {
    if (!m_State || !SizeBytes)
        return std::unexpected(ErrorMessage("Metal readback requires an active device and nonzero capacity"));
    const auto Count = m_State->Slots.size() + 1;
    if (SizeBytes > m_State->Device->maxBufferLength() ||
        MetalReadback::Stride(SizeBytes) > m_State->Device->maxBufferLength() / Count)
        return std::unexpected(ErrorMessage("Metal readback exceeds maximum allocation"));
    auto Buffer = NS::TransferPtr(
        m_State->Device->newBuffer(MetalReadback::Stride(SizeBytes) * Count, MTL::ResourceStorageModeShared));
    if (!Buffer)
        return std::unexpected(ErrorMessage("Metal readback allocation failed"));
    return PublishMetalResource<RHIReadback>(
        std::make_unique<MetalReadback>(Name, SizeBytes, std::move(Buffer), Count));
}

auto MetalRenderDevice::UploadBuffer(RHIRef<RHIBuffer> Buffer, std::span<const std::byte> Data)
    -> std::expected<void, ErrorMessage> {
    if (!m_State || !Buffer || Data.size() != Buffer->GetSize())
        return std::unexpected(ErrorMessage("Metal buffer upload requires the complete allocation"));
    auto Snapshot =
        NS::TransferPtr(m_State->Device->newBuffer(Data.data(), Data.size(), MTL::ResourceStorageModeShared));
    if (!Snapshot)
        return std::unexpected(ErrorMessage("Metal buffer staging allocation failed"));
    return TaskGraph::Get().EnqueueFrameTask(ThreadQueue::RHI, [this, Buffer, Snapshot] {
        m_State->Uploads.emplace_back([Buffer, Snapshot](MTL::BlitCommandEncoder& Encoder) -> void {
            Encoder.copyFromBuffer(
                Snapshot.get(), 0, static_cast<MetalBuffer&>(*Buffer).GetBuffer(), 0, Buffer->GetSize());
        });
    });
}

auto MetalRenderDevice::UploadTexture(RHIRef<RHITexture> Texture, std::span<const std::byte> Data)
    -> std::expected<void, ErrorMessage> {
    if (!m_State || !Texture || Texture == m_State->BackBuffer || Texture->GetFormat() == RHIFormat::D32_SFLOAT ||
        Texture->GetFormat() == RHIFormat::D32_SFLOAT_S8_UINT)
        return std::unexpected(ErrorMessage("Metal upload requires an allocated color texture"));
    const auto Row = Uint64(Texture->GetWidth()) * Texture->GetChannels();
    if (Data.size() != Row * Texture->GetHeight() ||
        Texture->GetChannels() != GetMetalFormat(Texture->GetFormat()).Bytes)
        return std::unexpected(ErrorMessage("Metal texture upload requires tightly packed mip zero"));
    auto Snapshot =
        NS::TransferPtr(m_State->Device->newBuffer(Data.data(), Data.size(), MTL::ResourceStorageModeShared));
    if (!Snapshot)
        return std::unexpected(ErrorMessage("Metal texture staging allocation failed"));
    return TaskGraph::Get().EnqueueFrameTask(ThreadQueue::RHI, [this, Texture, Snapshot, Row] {
        m_State->Uploads.emplace_back([Texture, Snapshot, Row](MTL::BlitCommandEncoder& Encoder) -> void {
            auto* Image = static_cast<MetalTexture&>(*Texture).GetTexture();
            Encoder.copyFromBuffer(Snapshot.get(),
                                   0,
                                   Row,
                                   0,
                                   MTL::Size::Make(Image->width(), Image->height(), 1),
                                   Image,
                                   0,
                                   0,
                                   MTL::Origin::Make(0, 0, 0));
            if (Texture->GetMipLevelCount() > 1)
                Encoder.generateMipmaps(Image);
        });
    });
}

auto MetalRenderDevice::RegisterBindlessTextures(std::span<const RHIRef<RHITexture>> Textures)
    -> std::expected<void, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    for (const auto& Texture : Textures)
        if (!Texture || Texture == m_State->BackBuffer ||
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
    return MetalGraphicsPipeline::Create(Desc, *m_State->Device.get(), Name);
}

auto MetalRenderDevice::CreateComputePipeline(StringView Name, const RHIComputePipelineDesc& Desc)
    -> std::expected<RHIRef<RHIComputePipeline>, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalComputePipeline::Create(Desc, *m_State->Device.get(), Name);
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
    if (!m_State->Uploads.empty()) {
        // Stage this frame's writes together before any graphics or compute consumers.
        auto  Pool    = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        auto* Encoder = m_State->Command->blitCommandEncoder();
        if (!Encoder)
            return std::unexpected(ErrorMessage("Metal upload encoder unavailable"));
        for (const auto& Upload : m_State->Uploads)
            Upload(*Encoder);
        Encoder->endEncoding();
        m_State->Uploads.clear();
    }
    return {};
}

auto MetalRenderDevice::Execute(RenderResult& Result) -> std::expected<void, ErrorMessage> {
    if (!m_State || !m_State->Command)
        return std::unexpected(ErrorMessage("Metal Execute requires an active frame"));
    auto       Pool    = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    const auto Resolve = [this](const RHIRef<RHITexture>& Ref) -> MTL::Texture* {
        if (Ref == m_State->BackBuffer)
            return m_State->Drawable ? m_State->Drawable->texture() : nullptr;
        return static_cast<MetalTexture&>(*Ref).GetTexture();
    };
    for (const auto& Graph : Result.PassGraphs) {
        for (const auto& Node : Graph.Nodes) {
            if (const auto* Pass = std::get_if<RHIComputePassPayload>(&Node.Payload)) {
                if (!Pass->Pipeline)
                    return std::unexpected(ErrorMessage("Metal compute pipeline is unavailable"));
                const auto& Pipeline = static_cast<const MetalComputePipeline&>(*Pass->Pipeline);
                if (auto R = Pipeline.Encode(*m_State->Command.get(), *Pass, m_State->Heap); !R)
                    return std::unexpected(R.error().Append(Node.Name));
                continue;
            }
            if (const auto* Transfer = std::get_if<RHITransferPassPayload>(&Node.Payload)) {
                for (const auto& Command : Transfer->Commands.GetCommands()) {
                    const auto Encode = [&]<typename T>(const T& Op) -> std::expected<void, ErrorMessage> {
                        if constexpr (std::same_as<T, RHIReadbackTextureCmd> || std::same_as<T, RHIBlitCmd> ||
                                      std::same_as<T, RHIBlitNormalizedCmd>) {
                            if (!Op.Source || !Op.Target)
                                return std::unexpected(ErrorMessage("Metal transfer resources must be ready"));
                            if constexpr (std::same_as<T, RHIReadbackTextureCmd>) {
                                if (auto* Source = Resolve(Op.Source))
                                    return static_cast<MetalReadback&>(*Op.Target)
                                        .Encode(m_State->Command.get(), Source, Op);
                            } else {
                                auto* Source = Resolve(Op.Source.Texture);
                                auto* Target = Resolve(Op.Target.Texture);
                                if (Source && Target)
                                    return EncodeMetalBlit(
                                        *m_State->Command.get(), m_State->BlitPipelines, *Source, *Target, Op);
                            }
                            return {};
                        } else {
                            return std::unexpected(ErrorMessage("Invalid Metal transfer command"));
                        }
                    };
                    if (auto R = std::visit(Encode, Command); !R)
                        return std::unexpected(R.error().Append(Node.Name));
                }
                continue;
            }
            const auto* Pass = std::get_if<RHIGraphicsPassPayload>(&Node.Payload);
            if (!Pass)
                return std::unexpected(ErrorMessage(Format("Unsupported Metal pass '{}'", Node.Name)));
            if (!Pass->Pipeline && !Pass->Commands.GetCommands().empty())
                return std::unexpected(ErrorMessage("Metal draw requires a ready graphics pipeline"));
            const auto& Targets = Pass->Attachments;
            if (Targets.ColorAttachments.size() > 8 || (Targets.ColorAttachments.empty() && !Targets.DepthAttachment))
                return std::unexpected(ErrorMessage("Invalid Metal attachment count"));
            auto* Desc          = MTL::RenderPassDescriptor::renderPassDescriptor();
            bool  IsUnavailable = false;
            for (Uint32 I = 0; I < Targets.ColorAttachments.size(); ++I) {
                const auto& Target = Targets.ColorAttachments[I];
                if (!Target.View.Texture || Target.View.Range.BaseMipLevel >= Target.View.Texture->GetMipLevelCount())
                    return std::unexpected(ErrorMessage("Invalid Metal color attachment"));
                auto* Image = Resolve(Target.View.Texture);
                if (!Image) {
                    IsUnavailable = true;
                    break;
                }
                auto* Attachment = Desc->colorAttachments()->object(I);
                Attachment->setTexture(Image);
                Attachment->setLevel(Target.View.Range.BaseMipLevel);
                Attachment->setLoadAction(Target.Clear ? MTL::LoadActionClear : MTL::LoadActionLoad);
                Attachment->setStoreAction(MTL::StoreActionStore);
                if (Target.Clear) {
                    if (std::holds_alternative<std::monostate>(Target.ClearValue))
                        return std::unexpected(ErrorMessage("Missing Metal color clear value"));
                    std::visit(
                        [Attachment]<typename T>(const T& Color) -> void {
                            if constexpr (!std::same_as<T, std::monostate>)
                                Attachment->setClearColor(
                                    MTL::ClearColor::Make(Color[0], Color[1], Color[2], Color[3]));
                        },
                        Target.ClearValue);
                }
            }
            // Skip presentation work when the window temporarily has no drawable.
            if (IsUnavailable)
                continue;
            if (const auto& Depth = Targets.DepthAttachment) {
                if (!Depth->View.Texture || Depth->View.Texture == m_State->BackBuffer ||
                    Depth->View.Range.BaseMipLevel >= Depth->View.Texture->GetMipLevelCount())
                    return std::unexpected(ErrorMessage("Invalid Metal depth attachment"));
                auto* Attachment = Desc->depthAttachment();
                Attachment->setTexture(Resolve(Depth->View.Texture));
                Attachment->setLevel(Depth->View.Range.BaseMipLevel);
                Attachment->setLoadAction(Depth->Clear ? MTL::LoadActionClear : MTL::LoadActionLoad);
                Attachment->setStoreAction(MTL::StoreActionStore);
                Attachment->setClearDepth(Depth->ClearValue.Depth);
            }
            auto* Encoder = m_State->Command->renderCommandEncoder(Desc);
            if (!Encoder)
                return std::unexpected(ErrorMessage("Failed to begin Metal render pass"));
            std::expected<void, ErrorMessage> Encoded;
            if (Pass->Pipeline)
                Encoded = static_cast<const MetalGraphicsPipeline&>(*Pass->Pipeline)
                              .Encode(*Encoder, *Pass, Node.Prologue, m_State->Heap);
            Encoder->endEncoding();
            if (!Encoded)
                return std::unexpected(Encoded.error().Append(Node.Name));
        }
    }
    if (const auto& Overlay = Result.ImGuiPresentationOverlay) {
        if (!m_State->IsImGuiInitialized || !Overlay->Snapshot || !Overlay->TextureQueue || !Overlay->TextureMutex)
            return std::unexpected(ErrorMessage("Incomplete Metal ImGui presentation state"));
        auto& Data = Overlay->Snapshot->DrawData;
        {
            std::lock_guard Lock(*Overlay->TextureMutex);
            Overlay->TextureQueue->ProcessRequests(&Data);
        }
        // Preserve the scene underneath the editor. ImGui's descriptor follows the acquired drawable.
        if (m_State->Drawable) {
            auto* Pass  = MTL::RenderPassDescriptor::renderPassDescriptor();
            auto* Color = Pass->colorAttachments()->object(0);
            Color->setTexture(m_State->Drawable->texture());
            Color->setLoadAction(MTL::LoadActionLoad);
            Color->setStoreAction(MTL::StoreActionStore);
            if (!RenderMetalImGui(&Data, m_State->Command.get(), Pass))
                return std::unexpected(ErrorMessage("Metal ImGui rendering failed"));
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
    if (m_State->IsImGuiInitialized)
        ImGui_ImplMetal_Shutdown();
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
