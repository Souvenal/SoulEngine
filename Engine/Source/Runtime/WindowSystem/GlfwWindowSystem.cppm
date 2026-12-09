module;

#include <GLFW/glfw3.h>
#include <entt/entt.hpp>

export module WindowSystem.Glfw;

import Core;
import magic_enum;
import WindowSystem.Interface;
import WindowSystem.Types;
import std;

namespace SoulEngine {

export class GlfwWindowSystem final : public IWindowSystem {
  public:
    /// @brief Take ownership of a live window and its initialized GLFW runtime on the Game thread.
    explicit GlfwWindowSystem(GLFWwindow& Window);
    ~GlfwWindowSystem() override;

    GlfwWindowSystem(const GlfwWindowSystem&)                    = delete;
    auto operator=(const GlfwWindowSystem&) -> GlfwWindowSystem& = delete;
    GlfwWindowSystem(GlfwWindowSystem&&)                         = delete;
    auto operator=(GlfwWindowSystem&&) -> GlfwWindowSystem&      = delete;

    /// @brief Initialize GLFW and create its main window on the Game thread.
    [[nodiscard]] static auto Create() -> std::expected<UPtr<GlfwWindowSystem>, ErrorMessage>;

    [[nodiscard]] auto GetType() const -> WindowSystemType override;

    [[nodiscard]] auto IsValid() const -> bool override;

    [[nodiscard]] auto GetNativeHandle() const -> GLFWwindow*;

    [[nodiscard]] auto GetEventDispatcher() -> entt::dispatcher& override;

    [[nodiscard]] auto GetFramebufferExtent() const -> FramebufferExtent override;

    [[nodiscard]] auto Tick() -> bool override;

    auto SetCursorMode(CursorMode Mode) -> void override;

  private:
    enum class InputTransition {
        Press,
        Release,
    };

    static auto OnFramebufferResize(GLFWwindow* Win, int NewW, int NewH) -> void;

    static auto OnWindowFocus(GLFWwindow* Win, int Focused) -> void;

    static auto OnKey(GLFWwindow* Win, int Key, int /*Scancode*/, int Action, int /*Mods*/) -> void;

    static auto OnScroll(GLFWwindow* Win, double XOffset, double YOffset) -> void;

    static auto OnCursorPosition(GLFWwindow* Win, double XPosition, double YPosition) -> void;

    static auto OnMouseButton(GLFWwindow* Win, int Button, int Action, int /*Mods*/) -> void;

    GLFWwindow* const m_Window;
    FramebufferExtent m_Extent; ///< Current framebuffer extent (kept in sync on resize)
    std::array<std::queue<InputTransition>, magic_enum::enum_count<WindowKey>()>         m_KeySequences         = {};
    std::array<std::queue<InputTransition>, magic_enum::enum_count<WindowMouseButton>()> m_MouseButtonSequences = {};
    CursorMode m_CursorMode = CursorMode::Normal;
};

/// @brief Borrow the native window from a window system whose type is Glfw.
export [[nodiscard]] auto GetGlfwNativeHandle(const IWindowSystem& WindowSystem) -> GLFWwindow*;

} // namespace SoulEngine
