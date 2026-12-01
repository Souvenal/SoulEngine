module;

// Clang 22 named-modules bug: bare uint32_t is shadowed through the std re-export chain (import RHI); a
// textual include restores it.
#include <cstdint>

export module RHIVulkan.Swapchain;

// import std;
import RHI;

import vulkan;

import RHIVulkan.Debug;
import RHIVulkan.Context;
import RHIVulkan.FrameContext;
import RHIVulkan.Types;
import RHIVulkan.SurfaceProvider;
import Core;
import WindowSystem;

namespace SoulEngine {

export [[nodiscard]] auto ResolveSurfaceFormat(std::span<const vk::SurfaceFormatKHR> Formats) -> vk::SurfaceFormatKHR;

export [[nodiscard]] auto ResolvePresentMode(std::span<const vk::PresentModeKHR> Modes) -> vk::PresentModeKHR;

export [[nodiscard]] auto ResolveExtent(IVulkanSurfaceProvider& Provider, const vk::SurfaceCapabilitiesKHR& Caps)
    -> vk::Extent2D;

export [[nodiscard]] auto ResolveSwapImageCount(const vk::SurfaceCapabilitiesKHR& Caps) -> uint32_t;

/// @brief Owns the native swapchain, image views, and logical backbuffer.
///
/// AcquireNextImage and Present run on the RHI thread. The logical texture is available on Render.
export class VulkanSwapchain {
  public:
    VulkanSwapchain() = default;

    /// @brief Moves a swapchain before its logical BackBuffer is attached.
    VulkanSwapchain(VulkanSwapchain&& Other) noexcept;
    /// @brief Transfers native resources between swapchains before either has a BackBuffer.
    auto operator=(VulkanSwapchain&& Other) noexcept -> VulkanSwapchain&;

    /// @brief Creates the native swapchain and per-image resources.
    [[nodiscard]] static auto Create(const VulkanResourceContext& Context)
        -> std::expected<VulkanSwapchain, ErrorMessage>;

    /// @brief Creates the logical BackBuffer after the swapchain reaches its final address.
    ///
    /// The texture borrows this swapchain to resolve the image selected by AcquireNextImage.
    [[nodiscard]] auto CreateBackBuffer() -> std::expected<void, ErrorMessage>;

    /// @brief Releases the swapchain after the frame threads stop and GPU work completes.
    auto Cleanup() -> void;

    /// @brief Rebuilds as needed and acquires the next image after the frame slot is available.
    ///
    /// The frame's ReadyForRender semaphore signals when the acquired image can be used by submission.
    [[nodiscard]] auto AcquireNextImage(const VulkanFrameContext& Frame) -> std::expected<void, ErrorMessage>;

    /// @brief Presents the submitted image and schedules a rebuild before the next acquire when needed.
    [[nodiscard]] auto Present(vk::raii::Queue& PresentQueue) -> std::expected<void, ErrorMessage>;

    /// @brief Copies the logical texture reference created at device startup.
    [[nodiscard]] auto GetBackBuffer() const -> RHIRef<RHITexture>;
    /// @brief Returns the last installed image extent on Render or RHI.
    [[nodiscard]] auto GetExtent() const noexcept -> vk::Extent2D;
    /// @brief Returns the last installed surface format on Render or RHI.
    [[nodiscard]] auto GetFormat() const noexcept -> vk::SurfaceFormatKHR;
    [[nodiscard]] auto GetImageCount() const -> uint32_t;

    /// @brief Returns the current image on the RHI thread between acquisition and Present.
    [[nodiscard]] auto GetCurrentImage() const -> vk::Image;
    /// @brief Returns the current image view on the RHI thread between acquisition and Present.
    [[nodiscard]] auto GetCurrentImageView() const -> vk::ImageView;
    /// @brief Returns the current image view ID on the RHI thread between acquisition and Present.
    [[nodiscard]] auto GetCurrentImageViewId() const -> VulkanObjectId;

    /// @brief Returns the acquired image's present wait semaphore on the RHI thread after acquisition.
    ///
    /// The graphics submission signals it when the image is ready, and Present waits on it.
    [[nodiscard]] auto GetCurrentReadyForPresentSemaphore() const -> vk::Semaphore;

  private:
    /// @brief Groups the native resources replaced together during recreation.
    struct Resources {
        vk::raii::SwapchainKHR           Handle = nullptr;
        vk::SurfaceFormatKHR             Format = {};
        vk::Extent2D                     Extent = {1, 1};
        std::vector<vk::Image>           Images;
        std::vector<vk::raii::ImageView> ImageViews;
        std::vector<VulkanObjectId>      ImageViewIds;
        /// @brief Stores one presentation wait semaphore per swapchain image.
        ///
        /// @note **Souvenal:** Unlike 'QueueSubmit' call, which can signal sephores once the commands
        /// are executed, 'QueuePresent' call doesn't provide a way to automatically signal. The reasons are
        /// that presentation involves many layers like vullkan driver, compositer, display driver, e.t.c. As
        /// a result, it's not obvious when it's safe to reuse the present wait semaphores.
        ///
        /// On the other hand, `AcquireNextImage` call gives us the swapchain image index, and will signal the
        /// given simaphores when presentation work on that image is done, including the wait on
        /// `QueuePresent` wait semaphore. So, the solution is that we correspond a semaphore with each
        /// swapchain image. Once we can acquire one, we will know that the corresponding semaphore can later
        /// be reused.
        ///
        /// See https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html
        std::vector<vk::raii::Semaphore> ReadyForPresent;
    };

    /// @brief Creates the native swapchain and all per-image resources.
    [[nodiscard]] static auto CreateResources(const VulkanResourceContext& Context)
        -> std::expected<Resources, ErrorMessage>;

    /// @brief Releases the native resources in dependency order.
    auto ReleaseResources() -> void;

    /// @brief Replaces the native resources and updates the texture metadata on the RHI thread.
    [[nodiscard]] auto Recreate() -> std::expected<void, ErrorMessage>;

    const VulkanResourceContext* m_Context   = nullptr;
    Resources                    m_Resources = {};
    mutable std::shared_mutex    m_SurfacePropertiesMutex; ///< Guards extent and format across Render and RHI.
    RHIRef<RHITexture>           m_BackBuffer   = {};
    Uint32                       m_CurrentIndex = 0; ///< Image index assigned by the frame's successful acquisition.
    bool m_IsRecreationNeeded                   = false; ///< Rebuild the swapchain before acquiring the next image.
};

} // namespace SoulEngine
