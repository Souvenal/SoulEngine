module;

// Clang 22 named-modules bug: bare uint32_t is shadowed through the std re-export chain (import RHI); a
// textual include restores it.
#include <cstdint>

module RHIVulkan.Swapchain;

import RHI;

import vulkan;

import RHIVulkan.Debug;
import RHIVulkan.Context;
import RHIVulkan.FrameContext;
import RHIVulkan.Types;
import RHIVulkan.SurfaceProvider;
import RHIVulkan.Texture;
import Core;
import WindowSystem;

namespace SoulEngine {

auto ResolveSurfaceFormat(std::span<const vk::SurfaceFormatKHR> Formats) -> vk::SurfaceFormatKHR {
    for (auto& Fmt : Formats)
        if (Fmt.format == vk::Format::eB8G8R8A8Unorm && Fmt.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear)
            return Fmt;
    // The BackBuffer is exposed as an RHITexture, so its descriptor needs the matching RHIFormat.
    for (const auto& Format : Formats)
        if (ToRHIFormat(Format.format) != RHIFormat::Unknown)
            return Format;
    return {};
}

auto ResolvePresentMode(std::span<const vk::PresentModeKHR> Modes) -> vk::PresentModeKHR {
    // Vulkan present modes:
    //
    // eImmediate — frames are pushed to the display immediately; will tear.
    //
    // eFifo — swapchain is a queue. Display pops from the front at
    //                 vblank; application pushes to the back.  Blocks when full.
    //                 Equivalent to classic vsync.  Always available.
    //
    // eFifoRelaxed — like eFifo, but if the app was late and the queue is
    //                 empty at vblank, the image is transferred immediately upon
    //                 arrival instead of waiting for the next vblank.  May tear.
    //
    // eMailbox — like eFifo, but when the queue is full, new frames replace
    //                 the oldest queued frame instead of blocking.  Tear-free
    //                 while letting the app render as fast as possible ("triple
    //                 buffering").
    //
    // Prefer mailbox for low-latency tear-free presentation; fall back to fifo.
    for (auto& Mode : Modes)
        if (Mode == vk::PresentModeKHR::eMailbox)
            return Mode;
    return vk::PresentModeKHR::eFifo;
}

auto ResolveExtent(IVulkanSurfaceProvider& Provider, const vk::SurfaceCapabilitiesKHR& Caps) -> vk::Extent2D {
    // currentExtent is the window size in pixels, clamped to surface limits. When it equals UINT32_MAX the
    // surface doesn't dictate a size (e.g. some compositors) — we must query the framebuffer dimensions.
    //
    // GLFW has two coordinate systems:
    //
    //   glfwGetWindowSize()      → screen coordinates (e.g. 1280×720)
    //   glfwGetFramebufferSize() → physical pixels  (e.g. 2560×1440 on Retina)
    //
    // On high-DPI displays, screen coordinates and physical pixels differ because each screen point maps to
    // multiple pixels (e.g. 2× on Retina).
    //
    // Vulkan works in pixels. So we use the framebuffer pixel size.
    if (Caps.currentExtent.width != std::numeric_limits<Uint32>::max())
        return Caps.currentExtent;

    const auto Extent = Provider.GetFramebufferExtent();

    return vk::Extent2D{
        .width = std::clamp(static_cast<uint32_t>(Extent.Width), Caps.minImageExtent.width, Caps.maxImageExtent.width),
        .height =
            std::clamp(static_cast<uint32_t>(Extent.Height), Caps.minImageExtent.height, Caps.maxImageExtent.height),
    };
}

auto ResolveSwapImageCount(const vk::SurfaceCapabilitiesKHR& Caps) -> uint32_t {
    // Request at least one more than the surface minimum so the driver doesn't have to stall internally while
    // we acquire the next image.
    //
    // maxImageCount == 0 means the implementation has no upper bound.
    uint32_t Count = std::max(Caps.minImageCount + 1, 3u);

    if (Caps.maxImageCount > 0 && Count > Caps.maxImageCount)
        Count = Caps.maxImageCount;

    return Count;
}

VulkanSwapchain::VulkanSwapchain(VulkanSwapchain&& Other) noexcept {
    *this = std::move(Other);
}

auto VulkanSwapchain::operator=(VulkanSwapchain&& Other) noexcept -> VulkanSwapchain& {
    if (this == &Other)
        return *this;

    // A published BackBuffer keeps borrowing the swapchain address where it was created.
    if (m_BackBuffer || Other.m_BackBuffer)
        std::terminate();

    ReleaseResources();
    m_Context            = std::exchange(Other.m_Context, nullptr);
    m_Resources          = std::exchange(Other.m_Resources, Resources{});
    m_CurrentIndex       = std::exchange(Other.m_CurrentIndex, 0);
    m_IsRecreationNeeded = std::exchange(Other.m_IsRecreationNeeded, false);
    return *this;
}

auto VulkanSwapchain::Create(const VulkanResourceContext& Context) -> std::expected<VulkanSwapchain, ErrorMessage> {
    auto NativeResources = CreateResources(Context);
    if (!NativeResources)
        return std::unexpected(NativeResources.error());

    VulkanSwapchain Swapchain;
    Swapchain.m_Context   = &Context;
    Swapchain.m_Resources = std::move(*NativeResources);
    return Swapchain;
}

auto VulkanSwapchain::CreateBackBuffer() -> std::expected<void, ErrorMessage> {
    if (!m_Context || m_BackBuffer)
        return std::unexpected(ErrorMessage("BackBuffer creation requires a swapchain without a BackBuffer"));

    const RHITextureDesc Desc{
        .Usage       = RHITextureUsage::TransferDst | RHITextureUsage::RenderTarget,
        .MemoryUsage = RHIMemoryUsage::GpuOnly,
    };
    auto Texture    = std::make_unique<VulkanTexture>("BackBuffer", Desc, BackBufferTextureProp{std::cref(*this)});
    auto BackBuffer = RHIRef<RHITexture>::Create();
    if (auto Published = BackBuffer.Publish(std::move(Texture), RHIRefState::Ready); !Published)
        return std::unexpected(Published.error().Append("Failed to publish swapchain backbuffer"));
    m_BackBuffer = std::move(BackBuffer);
    return {};
}

auto VulkanSwapchain::CreateResources(const VulkanResourceContext& Context) -> std::expected<Resources, ErrorMessage> {
    Resources  Result;
    auto&      Device         = Context.GetDevice();
    auto&      PhysicalDevice = Context.GetPhysicalDevice();
    const auto Surface        = *Context.GetSurface();
    // Query surface capabilities

    auto CapsResult = PhysicalDevice.getSurfaceCapabilitiesKHR(Surface);
    if (CapsResult.result != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage("Failed to query surface capabilities"));

    auto FormatsResult = PhysicalDevice.getSurfaceFormatsKHR(Surface);
    if (FormatsResult.result != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage("Failed to query surface formats"));

    auto PresentResult = PhysicalDevice.getSurfacePresentModesKHR(Surface);
    if (PresentResult.result != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage("Failed to query surface present modes"));

    auto& Caps         = CapsResult.value;
    auto& Formats      = FormatsResult.value;
    auto& PresentModes = PresentResult.value;
    // Choose surface format and present mode

    vk::SurfaceFormatKHR ChosenFormat = ResolveSurfaceFormat(Formats);
    if (ChosenFormat.format == vk::Format::eUndefined)
        return std::unexpected(ErrorMessage("Surface has no swapchain format representable by RHI"));
    Result.Format                  = ChosenFormat;
    vk::PresentModeKHR PresentMode = ResolvePresentMode(PresentModes);
    LogInfo("Swapchain PresentMode: {}", vk::to_string(PresentMode));
    // Resolve extent

    Result.Extent = ResolveExtent(Context.GetSurfaceProvider(), Caps);
    // Resolve image count

    uint32_t ImageCount = ResolveSwapImageCount(Caps);

    LogInfo("Surface format: {}, color space: {}, present mode: {}, extent: {}x{}, image count: {}",
            vk::to_string(ChosenFormat.format),
            vk::to_string(ChosenFormat.colorSpace),
            vk::to_string(PresentMode),
            Result.Extent.width,
            Result.Extent.height,
            ImageCount);

    const auto RequiredUsage = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eColorAttachment;
    if ((Caps.supportedUsageFlags & RequiredUsage) != RequiredUsage)
        return std::unexpected(
            ErrorMessage("VulkanSwapchain does not support transfer-destination and color-attachment presentation"));
    // Create swapchain

    vk::SwapchainCreateInfoKHR SwapchainCI{
        .surface          = Surface,
        .minImageCount    = ImageCount,
        .imageFormat      = ChosenFormat.format,
        .imageColorSpace  = ChosenFormat.colorSpace,
        .imageExtent      = Result.Extent,
        // specifies the number of layers each image consists of, always 1 unless developing for stereoscopic
        // 3D applications.
        .imageArrayLayers = 1,
        .imageUsage       = RequiredUsage,
        // eExclusive means that an image is owned by one queue family at a time, and ownership must be
        // explicitly transferred before using the image in another queue family.
        //
        // eConcurrent means that images can be used across multiple queue families, without explicit
        // ownership transfers.
        //
        // Concurrent is a complex topic, we'll extend to it in the future.
        .imageSharingMode = vk::SharingMode::eExclusive,
        // we can do a 90-degree clockwise rotation or horizontal flip, or keep it as-is.
        .preTransform     = Caps.currentTransform,
        // Specifies if the alpha channel should be used for blending with other windows almost always eOpaque
        // for games.
        .compositeAlpha   = vk::CompositeAlphaFlagBitsKHR::eOpaque,
        .presentMode      = PresentMode,
        // When clipped is true, it means we don't care about the pixels that are obscured (e.g. by another
        // window or off-screen) and the implementation can optimize for that. Unless we want to read back the
        // pixels, we can enable it for better performance.
        .clipped          = vk::True,
        // for swapchain recreation; set to the current swapchain handle when recreating recreation is a
        // future topic, so we set it to nullptr for now
        .oldSwapchain     = nullptr,
    };

    auto [Res, SC] = Device.createSwapchainKHR(SwapchainCI);
    if (Res != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage(Format("Failed to create swapchain: {}", vk::to_string(Res))));
    Result.Handle = std::move(SC);
    Context.GetDebugUtils().SetObjectName(*Result.Handle, "Internal/Swapchain");
    // Retrieve swapchain images

    auto ImagesResult = Result.Handle.getImages();
    if (ImagesResult.result != vk::Result::eSuccess)
        return std::unexpected(
            ErrorMessage(Format("Failed to retrieve swapchain images: {}", vk::to_string(ImagesResult.result))));
    Result.Images = std::move(ImagesResult.value);
    for (Uint32 Index = 0; Index < Result.Images.size(); ++Index)
        Context.GetDebugUtils().SetObjectName(Result.Images[Index], Format("Internal/Image/Swapchain{}", Index));

    Result.ImageViews.reserve(Result.Images.size());
    Result.ImageViewIds.reserve(Result.Images.size());
    for (const auto Image : Result.Images) {
        vk::ImageViewCreateInfo ImageViewCI{
            .image    = Image,
            .viewType = vk::ImageViewType::e2D,
            .format   = Result.Format.format,
            .subresourceRange =
                {
                    .aspectMask     = vk::ImageAspectFlagBits::eColor,
                    .baseMipLevel   = 0,
                    .levelCount     = 1,
                    .baseArrayLayer = 0,
                    .layerCount     = 1,
                },
        };
        auto ViewResult = Device.createImageView(ImageViewCI);
        if (ViewResult.result != vk::Result::eSuccess)
            return std::unexpected(
                ErrorMessage(Format("Failed to create swapchain image view: {}", vk::to_string(ViewResult.result))));
        Context.GetDebugUtils().SetObjectName(*ViewResult.value,
                                              Format("Internal/ImageView/Swapchain{}", Result.ImageViews.size()));
        Result.ImageViews.emplace_back(std::move(ViewResult.value));
        Result.ImageViewIds.push_back(AllocateVulkanObjectId());
    }

    // Acquiring the same image again and waiting on ReadyForRender makes its present wait semaphore reusable.
    Result.ReadyForPresent.reserve(Result.Images.size());
    for (std::size_t i = 0; i < Result.Images.size(); ++i) {
        auto SemRes = Device.createSemaphore({});
        if (SemRes.result != vk::Result::eSuccess)
            return std::unexpected(ErrorMessage("Failed to create ready-for-present semaphore"));
        Context.GetDebugUtils().SetObjectName(*SemRes.value,
                                              Format("Internal/Semaphore/ReadyForPresent/Swapchain{}", i));
        Result.ReadyForPresent.emplace_back(std::move(SemRes.value));
    }

    // Register image state once all per-image resources have been created.
    for (const auto Image : Result.Images)
        Context.GetImageTracker().Seed(Image,
                                       1,
                                       SwapchainCI.imageArrayLayers,
                                       VulkanImageState{
                                           // Seed the initial state for the usual transfer blit.
                                           .stage = vk::PipelineStageFlagBits2::eTransfer,
                                       });

    LogInfo("VulkanSwapchain created: {}x{}, format={}, images={}",
            Result.Extent.width,
            Result.Extent.height,
            vk::to_string(Result.Format.format),
            static_cast<uint32_t>(Result.Images.size()));

    return Result;
}

auto VulkanSwapchain::ReleaseResources() -> void {
    for (const auto Image : m_Resources.Images)
        m_Context->GetImageTracker().Forget(Image);

    // Clear the views before replacing their parent swapchain handle.
    m_Resources.ImageViews.clear();
    m_Resources.ReadyForPresent.clear();
    m_Resources.ImageViewIds.clear();
    m_Resources.Images.clear();
    m_Resources.Handle.clear();
}

auto VulkanSwapchain::Cleanup() -> void {
    ReleaseResources();
    m_BackBuffer         = {};
    m_IsRecreationNeeded = false;
    m_Context            = nullptr;
}

auto VulkanSwapchain::Recreate() -> std::expected<void, ErrorMessage> {
    if (const auto Result = m_Context->GetDevice().waitIdle(); Result != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage(Format("Swapchain recreation wait failed: {}", vk::to_string(Result))));

    // Keep the last extent and format readable while the RHI thread replaces the native resources.
    ReleaseResources();
    auto NativeResources = CreateResources(*m_Context);
    if (!NativeResources)
        return std::unexpected(NativeResources.error().Append("Swapchain recreation failed"));
    {
        std::unique_lock Lock(m_SurfacePropertiesMutex);
        m_Resources = std::move(*NativeResources);
    }

    m_IsRecreationNeeded = false;
    return {};
}

auto VulkanSwapchain::AcquireNextImage(const VulkanFrameContext& Frame) -> std::expected<void, ErrorMessage> {
    if (m_IsRecreationNeeded) {
        if (auto Result = Recreate(); !Result)
            return std::unexpected(Result.error());
    }

    // An out-of-date acquire leaves the semaphore unsignaled, so retry with the same frame slot.
    const auto ReadyForRender = *Frame.ReadyForRender;
    const auto Timeout        = std::numeric_limits<Uint64>::max();
    auto       Acquired       = m_Resources.Handle.acquireNextImage(Timeout, ReadyForRender, nullptr);
    while (Acquired.result == vk::Result::eErrorOutOfDateKHR) {
        if (auto Recreated = Recreate(); !Recreated)
            return std::unexpected(Recreated.error().Append("AcquireNextImage reported an out-of-date swapchain"));
        Acquired = m_Resources.Handle.acquireNextImage(Timeout, ReadyForRender, nullptr);
    }
    const auto [Result, Index] = Acquired;
    if (Result != vk::Result::eSuccess && Result != vk::Result::eSuboptimalKHR)
        return std::unexpected(ErrorMessage(Format("AcquireNextImage failed: {}", vk::to_string(Result))));

    // A suboptimal acquire still provides a usable image. Submit and present it before rebuilding.
    m_IsRecreationNeeded = Result == vk::Result::eSuboptimalKHR;
    m_CurrentIndex       = Index;
    return {};
}

auto VulkanSwapchain::Present(vk::raii::Queue& PresentQueue) -> std::expected<void, ErrorMessage> {
    const vk::SwapchainKHR   Swapchain       = *m_Resources.Handle;
    const vk::Semaphore      ReadyForPresent = GetCurrentReadyForPresentSemaphore();
    const vk::PresentInfoKHR PresentInfo{
        .waitSemaphoreCount = 1,
        .pWaitSemaphores    = &ReadyForPresent,
        .swapchainCount     = 1,
        .pSwapchains        = &Swapchain,
        .pImageIndices      = &m_CurrentIndex,
    };

    const auto Result = PresentQueue.presentKHR(PresentInfo);
    if (Result == vk::Result::eErrorOutOfDateKHR || Result == vk::Result::eSuboptimalKHR)
        m_IsRecreationNeeded = true;
    else if (Result != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage(Format("Present failed: {}", vk::to_string(Result))));
    return {};
}

auto VulkanSwapchain::GetBackBuffer() const -> RHIRef<RHITexture> {
    return m_BackBuffer;
}

auto VulkanSwapchain::GetExtent() const noexcept -> vk::Extent2D {
    std::shared_lock Lock(m_SurfacePropertiesMutex);
    return m_Resources.Extent;
}

auto VulkanSwapchain::GetFormat() const noexcept -> vk::SurfaceFormatKHR {
    std::shared_lock Lock(m_SurfacePropertiesMutex);
    return m_Resources.Format;
}

auto VulkanSwapchain::GetImageCount() const -> uint32_t {
    return static_cast<uint32_t>(m_Resources.Images.size());
}

auto VulkanSwapchain::GetCurrentImage() const -> vk::Image {
    return m_Resources.Images[m_CurrentIndex];
}

auto VulkanSwapchain::GetCurrentImageView() const -> vk::ImageView {
    return *m_Resources.ImageViews[m_CurrentIndex];
}

auto VulkanSwapchain::GetCurrentImageViewId() const -> VulkanObjectId {
    return m_Resources.ImageViewIds[m_CurrentIndex];
}

auto VulkanSwapchain::GetCurrentReadyForPresentSemaphore() const -> vk::Semaphore {
    return *m_Resources.ReadyForPresent[m_CurrentIndex];
}

} // namespace SoulEngine
