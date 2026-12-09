module;

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

module RHIVulkan.SurfaceProvider;

import magic_enum;
import WindowSystem;
import WindowSystem.Glfw;
import RHI;
import vulkan;
import std;
import Core;

namespace SoulEngine {

/// @brief Creates Vulkan surfaces for a GLFW window.
class GlfwVulkanSurfaceProvider final : public IVulkanSurfaceProvider {
  public:
    /// @brief Borrow the GLFW window system for the lifetime of the surface provider.
    explicit GlfwVulkanSurfaceProvider(const GlfwWindowSystem& WindowSys);

    [[nodiscard]] auto GetRequiredInstanceExtensions() const
        -> std::expected<std::vector<const char*>, ErrorMessage> override;

    [[nodiscard]] auto CreateSurface(vk::raii::Instance& Instance)
        -> std::expected<vk::raii::SurfaceKHR, ErrorMessage> override;

    [[nodiscard]] auto GetFramebufferExtent() const -> FramebufferExtent override;

  private:
    const GlfwWindowSystem& m_WindowSystem;
};

GlfwVulkanSurfaceProvider::GlfwVulkanSurfaceProvider(const GlfwWindowSystem& WindowSys) : m_WindowSystem(WindowSys) {}

auto GlfwVulkanSurfaceProvider::GetRequiredInstanceExtensions() const
    -> std::expected<std::vector<const char*>, ErrorMessage> {
    uint32_t     Count      = 0;
    const char** Extensions = glfwGetRequiredInstanceExtensions(&Count);
    if (!Extensions) {
        const char* Desc = nullptr;
        glfwGetError(&Desc);
        return std::unexpected(ErrorMessage(Format("glfwGetRequiredInstanceExtensions failed: {}",
                                                   Desc ? Desc : "GLFW not initialized or no Vulkan support")));
    }
    return std::vector<const char*>(Extensions, Extensions + Count);
}

auto GlfwVulkanSurfaceProvider::CreateSurface(vk::raii::Instance& Instance)
    -> std::expected<vk::raii::SurfaceKHR, ErrorMessage> {
    VkSurfaceKHR RawSurface = VK_NULL_HANDLE;
    VkResult     Result     = glfwCreateWindowSurface(
        static_cast<VkInstance>(*Instance), m_WindowSystem.GetNativeHandle(), nullptr, &RawSurface);
    if (Result != VK_SUCCESS) {
        const char* Desc = nullptr;
        glfwGetError(&Desc);
        return std::unexpected(ErrorMessage(Format("glfwCreateWindowSurface failed ({}): {}",
                                                   vk::to_string(static_cast<vk::Result>(Result)),
                                                   Desc ? Desc : "unknown error")));
    }
    return vk::raii::SurfaceKHR(Instance, RawSurface);
}

auto GlfwVulkanSurfaceProvider::GetFramebufferExtent() const -> FramebufferExtent {
    return m_WindowSystem.GetFramebufferExtent();
}

auto CreateVulkanSurfaceProvider(IWindowSystem* WindowSys)
    -> std::expected<UPtr<IVulkanSurfaceProvider>, ErrorMessage> {
    if (!WindowSys || !WindowSys->IsValid())
        return std::unexpected(ErrorMessage("Window system is invalid — off-screen rendering is not supported"));

    switch (WindowSys->GetType()) {
    case WindowSystemType::Glfw: {
        const auto& GlfwWindow = static_cast<const GlfwWindowSystem&>(*WindowSys);
        return std::make_unique<GlfwVulkanSurfaceProvider>(GlfwWindow);
    }
    case WindowSystemType::Unknown:
        return std::unexpected(ErrorMessage("Window system type is unknown"));
    default:
        return std::unexpected(ErrorMessage(Format("Vulkan backend does not support window system type '{}' yet",
                                                   magic_enum::enum_name(WindowSys->GetType()))));
    }
}

} // namespace SoulEngine
