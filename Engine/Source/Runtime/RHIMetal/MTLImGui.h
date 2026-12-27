#pragma once

struct ImDrawData;
namespace MTL {
class Device;
class RenderPipelineState;
class RenderPassDescriptor;
} // namespace MTL

namespace SoulEngine {

/// @brief Initialize ImGui's Metal renderer and its font sampler state on Game.
[[nodiscard]] auto InitializeMetalImGui(MTL::Device* Device) -> bool;
/// @brief Resolve the upstream ImGui pipeline and texture updates on RHI.
[[nodiscard]] auto PrepareMetalImGui(ImDrawData* Data, MTL::RenderPassDescriptor* Pass) -> MTL::RenderPipelineState*;

} // namespace SoulEngine
