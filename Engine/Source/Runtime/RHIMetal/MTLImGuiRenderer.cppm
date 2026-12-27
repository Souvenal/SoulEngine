module;

#include <Metal/Metal.hpp>
struct GLFWwindow;

export module RHIMetal.ImGuiRenderer;

import Core;
import RHI;
import std;
import RHIMetal.FrameContext;

namespace SoulEngine {

/// @brief Keep overlay samplers alive from platform initialization through the last RHI submission.
export class MetalImGuiRenderer {
  public:
    /// @brief Initialize platform support and samplers when an editor context exists.
    [[nodiscard]] auto Initialize(MTL::Device& Device, GLFWwindow* Window) -> std::expected<void, ErrorMessage>;
    /// @brief Process texture requests and draw over the current scene on RHI.
    [[nodiscard]] auto Encode(MetalFrameContext&                 Frame,
                              const RHIImGuiPresentationOverlay& Overlay,
                              MTL::Texture*                      Drawable) const -> std::expected<void, ErrorMessage>;
    /// @brief Release renderer state after the GPU drains.
    auto               Shutdown() -> void;

  private:
    bool                             m_IsInitialized = false;
    NS::SharedPtr<MTL::SamplerState> m_Linear, m_Nearest;
};

} // namespace SoulEngine
