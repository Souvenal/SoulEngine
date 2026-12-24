#pragma once

struct ImDrawData;
namespace MTL {
class Device;
class RenderPassDescriptor;
class CommandBuffer;
} // namespace MTL

namespace SoulEngine {

/// @brief Initialize ImGui's Metal renderer and its font sampler state on Game.
[[nodiscard]] auto InitializeMetalImGui(MTL::Device* Device) -> bool;

/// @brief Draw a snapshot over the current drawable on RHI.
[[nodiscard]] auto RenderMetalImGui(ImDrawData* DrawData, MTL::CommandBuffer* Command, MTL::RenderPassDescriptor* Pass)
    -> bool;

} // namespace SoulEngine
