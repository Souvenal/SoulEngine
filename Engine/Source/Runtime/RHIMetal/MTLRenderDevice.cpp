module;

#define NS_PRIVATE_IMPLEMENTATION
#define MTL_PRIVATE_IMPLEMENTATION
#define CA_PRIVATE_IMPLEMENTATION

#include "MTLWindow.h"
#include "MTLImGui.h"
#include <imgui.h>
#include <imgui_impl_glfw.h>
#define IMGUI_IMPL_METAL_CPP
#include <imgui_impl_metal.h>
#include <imgui_threaded_rendering.h>
#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>
#include <entt/entt.hpp>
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
    NS::SharedPtr<MTL::Device>                                                         Device;
    NS::SharedPtr<MTL4::CommandQueue>                                                  Queue;
    GlfwWindowSystem*                                                                  Window = nullptr;
    NS::SharedPtr<CA::MetalLayer>                                                      Layer;
    RHIRef<RHITexture>                                                                 BackBuffer;
    NS::SharedPtr<CA::MetalDrawable>                                                   Drawable;
    MetalFrameContext*                                                                 Active = nullptr;
    std::vector<std::function<void(MetalFrameContext&, MTL4::ComputeCommandEncoder&)>> Uploads;

    MetalBlitPipelines BlitPipelines;
    MetalTextureHeap   Heap;

    bool                             IsImGuiInitialized = false;
    NS::SharedPtr<MTL::SamplerState> Linear, Nearest;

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
    auto Pool   = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto Device = NS::TransferPtr(MTL::CreateSystemDefaultDevice());
    if (!Device)
        return std::unexpected(ErrorMessage("Metal could not acquire the default device"));
    if (!__builtin_available(macOS 26.0, *))
        return std::unexpected(ErrorMessage("Native Metal requires macOS 26"));
    if (!Device->supportsFamily(MTL::GPUFamilyMetal4))
        return std::unexpected(ErrorMessage("Native Metal requires macOS 26 and a Metal 4 GPU"));
    auto Queue = NS::TransferPtr(Device->newMTL4CommandQueue());
    if (!Queue)
        return std::unexpected(ErrorMessage("Metal could not create a command queue"));

    auto State       = std::make_unique<NativeState>();
    State->Device    = std::move(Device);
    State->Queue     = std::move(Queue);
    const auto Count = CVarManager::Get().Find<Int32>("Render.FramesInFlight").value_or(2);
    if (Count <= 0 || Count > 3)
        return std::unexpected(ErrorMessage("Metal requires one to three frames in flight"));
    State->Slots.resize(Count);
    State->Published.resize(Count);
    auto Desc = NS::TransferPtr(MTL4::ArgumentTableDescriptor::alloc()->init());
    Desc->setMaxBufferBindCount(30);
    Desc->setMaxTextureBindCount(128);
    Desc->setMaxSamplerStateBindCount(16);
    Desc->setInitializeBindings(true);
    auto SetDesc = NS::TransferPtr(MTL::ResidencySetDescriptor::alloc()->init());
    for (auto& Frame : State->Slots) {
        Frame.Allocator = NS::TransferPtr(State->Device->newCommandAllocator());
        Frame.Command   = NS::TransferPtr(State->Device->newCommandBuffer());
        Frame.Residency = NS::TransferPtr(State->Device->newResidencySet(SetDesc.get(), nullptr));
        for (auto* Table : {&Frame.Vertex, &Frame.Fragment, &Frame.Compute})
            *Table = NS::TransferPtr(State->Device->newArgumentTable(Desc.get(), nullptr));
        if (!Frame.Allocator || !Frame.Command || !Frame.Residency || !Frame.Vertex || !Frame.Fragment ||
            !Frame.Compute)
            return std::unexpected(ErrorMessage("Metal 4 frame allocation failed"));
    }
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
        State->Queue->addResidencySet(State->Layer->residencySet());
        if (ImGui::GetCurrentContext()) {
            auto Sampler = NS::TransferPtr(MTL::SamplerDescriptor::alloc()->init());
            Sampler->setSupportArgumentBuffers(true);
            State->Nearest = NS::TransferPtr(State->Device->newSamplerState(Sampler.get()));
            Sampler->setMinFilter(MTL::SamplerMinMagFilterLinear);
            Sampler->setMagFilter(MTL::SamplerMinMagFilterLinear);
            Sampler->setMipFilter(MTL::SamplerMipFilterLinear);
            State->Linear = NS::TransferPtr(State->Device->newSamplerState(Sampler.get()));
            if (!State->Linear || !State->Nearest)
                return std::unexpected(ErrorMessage("Metal overlay sampler creation failed"));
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

auto MetalRenderDevice::GetCommandQueue() const -> MTL4::CommandQueue* {
    return m_State ? m_State->Queue.get() : nullptr;
}

auto MetalRenderDevice::CreateBuffer(StringView Name, const RHIBufferDesc& Desc)
    -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalBuffer::Create(*m_State->Device.get(), Name, Desc);
}

auto MetalRenderDevice::CreateTexture(StringView Name, const RHITextureDesc& Desc)
    -> std::expected<RHIRef<RHITexture>, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalTexture::Create(*m_State->Device.get(), Name, Desc);
}

auto MetalRenderDevice::CreateSampler(StringView Name, const RHISamplerDesc& Desc)
    -> std::expected<RHIRef<RHISampler>, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));
    return MetalSampler::Create(*m_State->Device.get(), Name, Desc);
}

auto MetalRenderDevice::CreateReadback(StringView Name, Uint64 SizeBytes)
    -> std::expected<RHIRef<RHIReadback>, ErrorMessage> {
    if (!m_State || !SizeBytes)
        return std::unexpected(ErrorMessage("Metal readback requires an active device and nonzero capacity"));
    return MetalReadback::Create(*m_State->Device.get(), Name, SizeBytes, m_State->Slots.size() + 1);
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
    Frame.Residency->removeAllAllocations();
    Frame.Resources.clear();
    Frame.Samplers.clear();
    Frame.DepthStates.clear();
    Frame.ResidentTextures = 0;
    Frame.Allocator->reset();
    Frame.Feedback   = std::make_shared<std::promise<bool>>();
    Frame.Completion = Frame.Feedback->get_future().share();
    Frame.Command->beginCommandBuffer(Frame.Allocator.get());
    Frame.Command->useResidencySet(Frame.Residency.get());
    if (State.Layer) {
        const auto Extent = static_cast<MetalBackBuffer&>(*State.BackBuffer).GetExtent();
        if (Extent.Width > 0 && Extent.Height > 0) {
            const auto Size = CGSizeMake(Extent.Width, Extent.Height);
            if (!CGSizeEqualToSize(Size, State.Layer->drawableSize()))
                State.Layer->setDrawableSize(Size);
            State.Drawable = NS::RetainPtr(State.Layer->nextDrawable());
        }
    }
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

/// @brief Encode the editor snapshot on the same Metal 4 command buffer as the scene.
[[nodiscard]] auto RenderMetalImGui(ImDrawData&                Data,
                                    MetalFrameContext&         Frame,
                                    MTL::RenderPassDescriptor* Pass,
                                    MTL::SamplerState&         Linear,
                                    MTL::SamplerState&         Nearest) -> bool {
    auto* Pipeline = PrepareMetalImGui(&Data, Pass);
    if (!Pipeline)
        return false;
    const auto Size = Data.DisplaySize, Pos = Data.DisplayPos, Scale = Data.FramebufferScale;
    if (Size.x <= 0 || Size.y <= 0 || !Data.TotalVtxCount || !Data.TotalIdxCount)
        return true;
    const float Projection[] = {
        2 / Size.x, 0, 0, 0, 0, -2 / Size.y, 0, 0, 0, 0, 1, 0, -1 - 2 * Pos.x / Size.x, 1 + 2 * Pos.y / Size.y, 0, 1};
    if (!Frame.SetBytes(*Frame.Vertex.get(), 1, Projection, sizeof(Projection)))
        return false;
    auto* Device = Frame.Command->device();
    auto  Vertices =
        NS::TransferPtr(Device->newBuffer(Data.TotalVtxCount * sizeof(ImDrawVert), MTL::ResourceStorageModeShared));
    auto Indices =
        NS::TransferPtr(Device->newBuffer(Data.TotalIdxCount * sizeof(ImDrawIdx), MTL::ResourceStorageModeShared));
    if (!Vertices || !Indices)
        return false;
    Frame.Use(Vertices.get());
    Frame.Use(Indices.get());
    auto  Desc  = NS::TransferPtr(MTL4::RenderPassDescriptor::alloc()->init());
    auto* Color = Pass->colorAttachments()->object(0);
    Desc->colorAttachments()->setObject(Color, 0);
    auto* Encoder = Frame.Command->renderCommandEncoder(Desc.get());
    if (!Encoder)
        return false;
    SynchronizeMetal(*Encoder, MTL::StageVertex | MTL::StageFragment);
    Encoder->setRenderPipelineState(Pipeline);
    Encoder->setViewport({0, 0, Size.x * Scale.x, Size.y * Scale.y, 0, 1});
    Encoder->setArgumentTable(Frame.Vertex.get(), MTL::RenderStageVertex);
    Encoder->setArgumentTable(Frame.Fragment.get(), MTL::RenderStageFragment);
    Frame.Fragment->setSamplerState(Linear.gpuResourceID(), 0);
    const auto& IO = ImGui::GetPlatformIO();
    Uint64      V = 0, I = 0;
    for (const auto* List : Data.CmdLists) {
        const auto VB = List->VtxBuffer.Size * sizeof(ImDrawVert), IB = List->IdxBuffer.Size * sizeof(ImDrawIdx);
        if (VB)
            std::memcpy(static_cast<std::byte*>(Vertices->contents()) + V, List->VtxBuffer.Data, VB);
        if (IB)
            std::memcpy(static_cast<std::byte*>(Indices->contents()) + I, List->IdxBuffer.Data, IB);
        for (const auto& Cmd : List->CmdBuffer) {
            if (Cmd.UserCallback) {
                if (Cmd.UserCallback == IO.DrawCallback_SetSamplerNearest)
                    Frame.Fragment->setSamplerState(Nearest.gpuResourceID(), 0);
                else if (Cmd.UserCallback == IO.DrawCallback_SetSamplerLinear ||
                         Cmd.UserCallback == IO.DrawCallback_ResetRenderState)
                    Frame.Fragment->setSamplerState(Linear.gpuResourceID(), 0);
                else
                    Cmd.UserCallback(List, &Cmd);
                continue;
            }
            // Clamp Retina scissors to the acquired drawable during a resize.
            const auto Clip = Cmd.ClipRect;
            const auto X = std::max(0.f, (Clip.x - Pos.x) * Scale.x), Y = std::max(0.f, (Clip.y - Pos.y) * Scale.y);
            const auto R = std::min(float(Color->texture()->width()), (Clip.z - Pos.x) * Scale.x),
                       B = std::min(float(Color->texture()->height()), (Clip.w - Pos.y) * Scale.y);
            if (R - X < 1 || B - Y < 1 || !Cmd.ElemCount || Cmd.GetTexID() == ImTextureID_Invalid)
                continue;
            Encoder->setScissorRect({Uint64(X), Uint64(Y), Uint64(R - X), Uint64(B - Y)});
            auto* Image = reinterpret_cast<MTL::Texture*>(Cmd.GetTexID());
            Frame.Fragment->setTexture(Frame.Use(Image)->gpuResourceID(), 0);
            Frame.Vertex->setAddress(Vertices->gpuAddress() + V + Cmd.VtxOffset * sizeof(ImDrawVert), 0);
            Encoder->drawIndexedPrimitives(MTL::PrimitiveTypeTriangle,
                                           Cmd.ElemCount,
                                           sizeof(ImDrawIdx) == 2 ? MTL::IndexTypeUInt16 : MTL::IndexTypeUInt32,
                                           Indices->gpuAddress() + I + Cmd.IdxOffset * sizeof(ImDrawIdx),
                                           Cmd.ElemCount * sizeof(ImDrawIdx));
        }
        V += VB;
        I += IB;
    }
    Encoder->endEncoding();
    return true;
}

auto MetalRenderDevice::Execute(RenderResult& Result) -> std::expected<void, ErrorMessage> {
    if (!m_State || !m_State->Active)
        return std::unexpected(ErrorMessage("Metal Execute requires an active frame"));
    auto&      Frame   = *m_State->Active;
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
                if (auto R = Pipeline.Encode(Frame, *Pass, m_State->Heap); !R)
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
                                    return static_cast<MetalReadback&>(*Op.Target).Encode(Frame, Source, Op);
                            } else {
                                auto* Source = Resolve(Op.Source.Texture);
                                auto* Target = Resolve(Op.Target.Texture);
                                if (Source && Target)
                                    return EncodeMetalBlit(Frame, m_State->BlitPipelines, *Source, *Target, Op);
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
            auto Desc          = NS::TransferPtr(MTL4::RenderPassDescriptor::alloc()->init());
            bool IsUnavailable = false;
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
                Attachment->setTexture(Frame.Use(Image));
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
                Attachment->setTexture(Frame.Use(Resolve(Depth->View.Texture)));
                Attachment->setLevel(Depth->View.Range.BaseMipLevel);
                Attachment->setLoadAction(Depth->Clear ? MTL::LoadActionClear : MTL::LoadActionLoad);
                Attachment->setStoreAction(MTL::StoreActionStore);
                Attachment->setClearDepth(Depth->ClearValue.Depth);
            }
            auto* Encoder = Frame.Command->renderCommandEncoder(Desc.get());
            if (!Encoder)
                return std::unexpected(ErrorMessage("Failed to begin Metal render pass"));
            SynchronizeMetal(*Encoder, MTL::StageVertex | MTL::StageFragment);
            std::expected<void, ErrorMessage> Encoded;
            if (Pass->Pipeline)
                Encoded = static_cast<const MetalGraphicsPipeline&>(*Pass->Pipeline)
                              .Encode(Frame, *Encoder, *Pass, Node.Prologue, m_State->Heap);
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
            if (!RenderMetalImGui(Data, Frame, Pass, *m_State->Linear.get(), *m_State->Nearest.get()))
                return std::unexpected(ErrorMessage("Metal ImGui rendering failed"));
        }
    }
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
    if (State.Drawable)
        State.Queue->wait(State.Drawable.get());
    auto* Recorded = Frame.Command.get();
    State.Queue->commit(&Recorded, 1, Options.get());
    if (State.Drawable) {
        State.Queue->signalDrawable(State.Drawable.get());
        State.Drawable->present();
        State.Drawable.reset();
    }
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
    auto Event = NS::TransferPtr(m_State->Device->newSharedEvent());
    if (!Event)
        return std::unexpected(ErrorMessage("Metal idle event unavailable"));
    m_State->Queue->signalEvent(Event.get(), 1);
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
