module;

#include <GLFW/glfw3.h>

export module WindowSystem.Glfw;

import Core;
import WindowSystem.Interface;
import std;

namespace SoulEngine {

/// @brief Create the platform default window system (currently GLFW).
///
/// The facade owns implementation selection so Launch and tests never name a concrete backend; future
/// Cocoa/WinUI implementations slot in here.
export [[nodiscard]] auto CreateWindowSystem() -> std::expected<UPtr<IWindowSystem>, ErrorMessage>;

/// @brief Borrow the native window from a window system whose type is Glfw.
export [[nodiscard]] auto GetGlfwNativeHandle(const IWindowSystem& WindowSystem) -> GLFWwindow*;

} // namespace SoulEngine
