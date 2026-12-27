module;

#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>

export module RHIMetal.Swapchain;

import Core;
import RHI;
import std;
import WindowSystem.Glfw;

namespace SoulEngine {

/// @brief Manage a window layer on Game and acquire and present its drawable on RHI.
export class MetalSwapchain {
  public:
    /// @brief Publish the stable back buffer and attach the layer to a live window.
    [[nodiscard]] auto Initialize(GlfwWindowSystem& Window, MTL4::CommandQueue& Queue)
        -> std::expected<void, ErrorMessage>;
    /// @brief Disconnect the resize callback before releasing the target.
    auto               Shutdown() -> void;
    /// @brief Acquire a drawable when the window has a nonzero extent.
    auto               Acquire() -> void;
    /// @brief Order the next queue submission after drawable availability.
    auto               Wait(MTL4::CommandQueue& Queue) -> void;
    /// @brief Signal and present the drawable after the queue submission.
    auto               Present(MTL4::CommandQueue& Queue) -> void;
    /// @brief Borrow the stable render target identity across frames.
    [[nodiscard]] auto GetBackBuffer() const -> const RHIRef<RHITexture>&;
    /// @brief Borrow the current drawable texture or null when rendering offscreen.
    [[nodiscard]] auto GetTexture() const -> MTL::Texture*;

  private:
    GlfwWindowSystem*                m_Window = nullptr;
    NS::SharedPtr<CA::MetalLayer>    m_Layer;
    RHIRef<RHITexture>               m_BackBuffer;
    NS::SharedPtr<CA::MetalDrawable> m_Drawable;
};

} // namespace SoulEngine
