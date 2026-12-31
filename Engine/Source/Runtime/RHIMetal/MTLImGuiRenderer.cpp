module;

#include <Metal/Metal.hpp>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_metal4.h>
#include <imgui_threaded_rendering.h>

module RHIMetal.ImGuiRenderer;

import Core;
import RHI;
import std;
import RHIMetal.FrameContext;

namespace SoulEngine {

auto MetalImGuiRenderer::Initialize(MTL4::CommandQueue& Queue, GLFWwindow* Window, int FramesInFlight)
    -> std::expected<void, ErrorMessage> {
    if (ImGui::GetCurrentContext()) {
        if (!ImGui_ImplGlfw_InitForOther(Window, true))
            return std::unexpected(ErrorMessage("Metal ImGui platform initialization failed"));
        if (!ImGui_ImplMetal4_Init(Queue.device(), &Queue, FramesInFlight)) {
            ImGui_ImplGlfw_Shutdown();
            return std::unexpected(ErrorMessage("Metal ImGui renderer initialization failed"));
        }
        m_IsInitialized = true;
    }
    return {};
}

auto MetalImGuiRenderer::Encode(MetalFrameContext&                 Frame,
                                const RHIImGuiPresentationOverlay& Overlay,
                                MTL::Texture*                      Drawable,
                                Uint32 FrameIndex) const -> std::expected<void, ErrorMessage> {
    if (!m_IsInitialized || !Overlay.Snapshot || !Overlay.TextureQueue || !Overlay.TextureMutex)
        return std::unexpected(ErrorMessage("Incomplete Metal ImGui presentation state"));
    auto& Data = Overlay.Snapshot->DrawData;
    {
        std::lock_guard Lock(*Overlay.TextureMutex);
        Overlay.TextureQueue->ProcessRequests(&Data);
    }
    // Preserve the scene underneath the editor. ImGui's descriptor follows the acquired drawable.
    if (Drawable) {
        auto  Pass  = NS::TransferPtr(MTL4::RenderPassDescriptor::alloc()->init());
        auto* Color = Pass->colorAttachments()->object(0);
        Color->setTexture(Drawable);
        Color->setLoadAction(MTL::LoadActionLoad);
        Color->setStoreAction(MTL::StoreActionStore);
        // Reuse ImGui's buffers only after the matching RHI slot has completed.
        ImGui_ImplMetal4_NewFrame(Pass.get(), FrameIndex);
        auto* Encoder = Frame.Command->renderCommandEncoder(Pass.get());
        if (!Encoder)
            return std::unexpected(ErrorMessage("Metal ImGui encoder creation failed"));
        SynchronizeMetal(*Encoder, MTL::StageVertex | MTL::StageFragment);
        ImGui_ImplMetal4_RenderDrawData(&Data, Frame.Command.get(), Encoder);
        Encoder->endEncoding();
    }
    return {};
}

auto MetalImGuiRenderer::Shutdown() -> void {
    if (m_IsInitialized)
        ImGui_ImplMetal4_Shutdown();
    m_IsInitialized = false;
}

} // namespace SoulEngine
