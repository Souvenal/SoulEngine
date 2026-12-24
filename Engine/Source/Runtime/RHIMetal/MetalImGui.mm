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

auto RenderMetalImGui(ImDrawData* DrawData, MTL::CommandBuffer* Command, MTL::RenderPassDescriptor* Pass) -> bool {
    auto Descriptor = (__bridge MTLRenderPassDescriptor*)Pass;
    auto Buffer     = (__bridge id<MTLCommandBuffer>)Command;
    ImGui_ImplMetal_NewFrame(Descriptor);
    auto Encoder = [Buffer renderCommandEncoderWithDescriptor:Descriptor];
    if (!Encoder)
        return false;
    ImGui_ImplMetal_RenderDrawData(DrawData, Buffer, Encoder);
    [Encoder endEncoding];
    return true;
}

} // namespace SoulEngine
