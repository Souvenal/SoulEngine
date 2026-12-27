#pragma once

struct GLFWwindow;
namespace CA {
class MetalLayer;
}

namespace SoulEngine {

/// @brief Set the GLFW content view's backing layer on the Game thread. Pass null to detach it.
auto SetMetalLayer(GLFWwindow* Window, CA::MetalLayer* Layer) -> void;

} // namespace SoulEngine
