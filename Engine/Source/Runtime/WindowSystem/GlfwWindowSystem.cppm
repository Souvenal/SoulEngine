module;

#include <GLFW/glfw3.h>

export module WindowSystem.Glfw;

import Core;
import WindowSystem.Interface;
import std;

namespace SoulEngine {

/// @brief Create the GLFW window system on the Game thread.
export [[nodiscard]] auto CreateGlfwWindowSystem() -> std::expected<UPtr<IWindowSystem>, ErrorMessage>;

/// @brief Borrow the native window from a window system whose type is Glfw.
export [[nodiscard]] auto GetGlfwNativeHandle(const IWindowSystem& WindowSystem) -> GLFWwindow*;

} // namespace SoulEngine
