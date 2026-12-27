module;

#include <Metal/Metal.hpp>
struct GLFWwindow;

export module RHIMetal.ImGuiRenderer;

import Core;
import RHI;
import std;
import RHIMetal.FrameContext;

namespace SoulEngine {

/// @brief Manage the official ImGui Metal 4 renderer for the editor.
export class MetalImGuiRenderer {
  public:
    /// @brief Initialize GLFW and per-frame renderer resources when an editor context exists.
    [[nodiscard]] auto Initialize(MTL4::CommandQueue& Queue, GLFWwindow* Window, int FramesInFlight)
        -> std::expected<void, ErrorMessage>;
    /// @brief Process texture requests and draw over the current scene on RHI.
    [[nodiscard]] auto Encode(MetalFrameContext&                 Frame,
                              const RHIImGuiPresentationOverlay& Overlay,
                              MTL::Texture*                      Drawable,
                              Uint32                             FrameIndex) const -> std::expected<void, ErrorMessage>;
    /// @brief Release renderer state after the GPU drains.
    auto               Shutdown() -> void;

  private:
    bool m_IsInitialized = false;
};

} // namespace SoulEngine
