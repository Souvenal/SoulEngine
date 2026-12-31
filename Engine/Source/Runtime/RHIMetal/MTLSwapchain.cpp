module;

#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>
#include "MTLWindow.h"
#include <entt/entt.hpp>

module RHIMetal.Swapchain;

import Core;
import RHI;
import std;
import WindowSystem;
import WindowSystem.Glfw;

namespace SoulEngine {

/// @brief Stable Render target whose pixel extent follows Game thread resize events.
class MetalBackBuffer final : public RHITexture {
  public:
    /// @brief Describe the layer's single BGRA color attachment.
    explicit MetalBackBuffer(FramebufferExtent Extent)
        : RHITexture("Metal back buffer",
                     RHITextureDesc{.Format      = RHIFormat::B8G8R8A8_UNORM,
                                    .Usage       = RHITextureUsage::RenderTarget | RHITextureUsage::TransferDst,
                                    .MemoryUsage = RHIMemoryUsage::GpuOnly}),
          m_Extent(Extent) {}

    /// @brief Publish the new pixel dimensions together to Render and RHI.
    auto Resize(const FramebufferResizeEvent& Event) -> void {
        m_Extent.store(Event.CurrentExtent);
    }
    /// @brief Snapshot both dimensions before acquiring a drawable.
    [[nodiscard]] auto GetExtent() const -> FramebufferExtent {
        return m_Extent.load();
    }
    /// @brief Read the framebuffer width in pixels.
    [[nodiscard]] auto GetWidth() const noexcept -> Uint32 override {
        return GetExtent().Width;
    }
    /// @brief Read the framebuffer height in pixels.
    [[nodiscard]] auto GetHeight() const noexcept -> Uint32 override {
        return GetExtent().Height;
    }

  private:
    std::atomic<FramebufferExtent> m_Extent;
};

auto MetalSwapchain::Initialize(GlfwWindowSystem& Window, MTL4::CommandQueue& Queue)
    -> std::expected<void, ErrorMessage> {
    m_Layer = NS::RetainPtr(CA::MetalLayer::layer());
    if (!m_Layer)
        return std::unexpected(ErrorMessage("Failed to create CAMetalLayer"));
    m_Layer->setDevice(Queue.device());
    m_Layer->setPixelFormat(MTL::PixelFormatBGRA8Unorm);
    m_Layer->setFramebufferOnly(false);
    Queue.addResidencySet(m_Layer->residencySet());
    auto  Target     = std::make_unique<MetalBackBuffer>(Window.GetFramebufferExtent());
    auto& BackBuffer = *Target;
    m_BackBuffer     = RHIRef<RHITexture>::Create();
    if (auto R = m_BackBuffer.Publish(std::move(Target), RHIRefState::Ready); !R)
        return R;
    Window.GetEventDispatcher().sink<FramebufferResizeEvent>().connect<&MetalBackBuffer::Resize>(BackBuffer);
    m_Window = &Window;
    SetMetalLayer(Window.GetNativeHandle(), m_Layer.get());
    return {};
}

auto MetalSwapchain::Shutdown() -> void {
    if (!m_Window)
        return;
    auto& Target = static_cast<MetalBackBuffer&>(*m_BackBuffer);
    m_Window->GetEventDispatcher().sink<FramebufferResizeEvent>().disconnect<&MetalBackBuffer::Resize>(Target);
    SetMetalLayer(m_Window->GetNativeHandle(), nullptr);
    m_Window = nullptr;
}

auto MetalSwapchain::Acquire() -> void {
    if (m_Layer) {
        const auto Extent = static_cast<MetalBackBuffer&>(*m_BackBuffer).GetExtent();
        if (Extent.Width > 0 && Extent.Height > 0) {
            const auto Size = CGSizeMake(Extent.Width, Extent.Height);
            if (!CGSizeEqualToSize(Size, m_Layer->drawableSize()))
                m_Layer->setDrawableSize(Size);
            m_Drawable = NS::RetainPtr(m_Layer->nextDrawable());
        }
    }
}

auto MetalSwapchain::Wait(MTL4::CommandQueue& Queue) -> void {
    if (m_Drawable)
        Queue.wait(m_Drawable.get());
}

auto MetalSwapchain::Present(MTL4::CommandQueue& Queue) -> void {
    if (m_Drawable) {
        Queue.signalDrawable(m_Drawable.get());
        m_Drawable->present();
        m_Drawable.reset();
    }
}

auto MetalSwapchain::GetBackBuffer() const -> const RHIRef<RHITexture>& {
    return m_BackBuffer;
}

auto MetalSwapchain::GetTexture() const -> MTL::Texture* {
    return m_Drawable ? m_Drawable->texture() : nullptr;
}

} // namespace SoulEngine
