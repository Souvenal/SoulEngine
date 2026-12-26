#include "MetalImGui.h"

// Compile the upstream Objective-C++ implementation under ARC in this translation unit.
#include <imgui_impl_metal.mm>

namespace SoulEngine {

auto InitializeMetalImGui(MTL::Device* Device) -> bool {
    auto Native = (__bridge id<MTLDevice>)Device;
    if (!ImGui_ImplMetal_Init(Native))
        return false;
    if (ImGui_ImplMetal_CreateDeviceObjects(Native))
        return true;
    ImGui_ImplMetal_Shutdown();
    return false;
}

auto PrepareMetalImGui(ImDrawData* Data, MTL::RenderPassDescriptor* Pass) -> MTL::RenderPipelineState* {
    auto Descriptor = (__bridge MTLRenderPassDescriptor*)Pass;
    ImGui_ImplMetal_NewFrame(Descriptor);
    if (Data->Textures)
        for (auto* Texture : *Data->Textures)
            if (Texture->Status != ImTextureStatus_OK)
                ImGui_ImplMetal_UpdateTexture(Texture);
    auto                       Context  = ImGui_ImplMetal_GetBackendData()->SharedMetalContext;
    auto                       Key      = Context.framebufferDescriptor;
    id<MTLRenderPipelineState> Pipeline = Context.renderPipelineStateCache[Key];
    if (!Pipeline) {
        Pipeline = [Context renderPipelineStateForFramebufferDescriptor:Key
                                                                 device:Descriptor.colorAttachments[0].texture.device];
        if (Pipeline)
            Context.renderPipelineStateCache[Key] = Pipeline;
    }
    return (__bridge MTL::RenderPipelineState*)Pipeline;
}

} // namespace SoulEngine
