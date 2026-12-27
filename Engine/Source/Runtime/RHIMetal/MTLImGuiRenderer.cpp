module;

#include <Metal/Metal.hpp>
#include "MTLImGui.h"
#include <imgui.h>
#include <imgui_impl_glfw.h>
#define IMGUI_IMPL_METAL_CPP
#include <imgui_impl_metal.h>
#include <imgui_threaded_rendering.h>

module RHIMetal.ImGuiRenderer;

import Core;
import RHI;
import std;
import RHIMetal.FrameContext;

namespace SoulEngine {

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

auto MetalImGuiRenderer::Initialize(MTL::Device& Device, GLFWwindow* Window) -> std::expected<void, ErrorMessage> {
    if (ImGui::GetCurrentContext()) {
        auto Sampler = NS::TransferPtr(MTL::SamplerDescriptor::alloc()->init());
        Sampler->setSupportArgumentBuffers(true);
        m_Nearest = NS::TransferPtr(Device.newSamplerState(Sampler.get()));
        Sampler->setMinFilter(MTL::SamplerMinMagFilterLinear);
        Sampler->setMagFilter(MTL::SamplerMinMagFilterLinear);
        Sampler->setMipFilter(MTL::SamplerMipFilterLinear);
        m_Linear = NS::TransferPtr(Device.newSamplerState(Sampler.get()));
        if (!m_Linear || !m_Nearest)
            return std::unexpected(ErrorMessage("Metal overlay sampler creation failed"));
        if (!ImGui_ImplGlfw_InitForOther(Window, true))
            return std::unexpected(ErrorMessage("Metal ImGui platform initialization failed"));
        if (!InitializeMetalImGui(&Device)) {
            ImGui_ImplGlfw_Shutdown();
            return std::unexpected(ErrorMessage("Metal ImGui renderer initialization failed"));
        }
        m_IsInitialized = true;
    }
    return {};
}

auto MetalImGuiRenderer::Encode(MetalFrameContext&                 Frame,
                                const RHIImGuiPresentationOverlay& Overlay,
                                MTL::Texture* Drawable) const -> std::expected<void, ErrorMessage> {
    if (!m_IsInitialized || !Overlay.Snapshot || !Overlay.TextureQueue || !Overlay.TextureMutex)
        return std::unexpected(ErrorMessage("Incomplete Metal ImGui presentation state"));
    auto& Data = Overlay.Snapshot->DrawData;
    {
        std::lock_guard Lock(*Overlay.TextureMutex);
        Overlay.TextureQueue->ProcessRequests(&Data);
    }
    // Preserve the scene underneath the editor. ImGui's descriptor follows the acquired drawable.
    if (Drawable) {
        auto* Pass  = MTL::RenderPassDescriptor::renderPassDescriptor();
        auto* Color = Pass->colorAttachments()->object(0);
        Color->setTexture(Drawable);
        Color->setLoadAction(MTL::LoadActionLoad);
        Color->setStoreAction(MTL::StoreActionStore);
        if (!RenderMetalImGui(Data, Frame, Pass, *m_Linear.get(), *m_Nearest.get()))
            return std::unexpected(ErrorMessage("Metal ImGui rendering failed"));
    }
    return {};
}

auto MetalImGuiRenderer::Shutdown() -> void {
    if (m_IsInitialized)
        ImGui_ImplMetal_Shutdown();
    m_IsInitialized = false;
}

} // namespace SoulEngine
