module;

export module RHIVulkan.PipelineLayout;

import RHI;
import Shader;
import vulkan;
import std;

import RHIVulkan.Context;
import RHIVulkan.Descriptor;
import RHIVulkan.Types;
import Core;

namespace SoulEngine {

struct VulkanPushConstantWrite {
    Uint32                 Offset = 0;
    std::vector<std::byte> Data   = {};
};

/// @brief Validates the requested push constants and resolves their byte offsets.
export [[nodiscard]] auto ResolveVulkanPushConstants(const ShaderReflection&  Reflection,
                                                     const RHIShaderBindings& Bindings)
    -> std::expected<std::vector<VulkanPushConstantWrite>, ErrorMessage>;

export struct VulkanPipelineBindings {
    vk::PipelineLayout                   Layout         = nullptr;
    vk::ShaderStageFlags                 Stages         = {};
    std::vector<vk::DescriptorSet>       DescriptorSets = {};
    std::vector<Uint32>                  DynamicOffsets = {};
    std::vector<VulkanPushConstantWrite> PushConstants  = {};
};

/// @brief Pipeline-owned Vulkan layouts and reflection for resolving pass bindings at recording time.
export class VulkanPipelineLayout final {
  public:
    /// @brief Creates native set layouts and the pipeline layout from shader reflection.
    [[nodiscard]] static auto Create(const ShaderReflection&      Reflection,
                                     ShaderStage                  Stages,
                                     const VulkanResourceContext& Context,
                                     VulkanDescriptorManager&     Descriptors,
                                     StringView Name) -> std::expected<VulkanPipelineLayout, ErrorMessage>;

    [[nodiscard]] auto Get() const -> vk::PipelineLayout;

    /// @brief Resolves one pass's bindings through the descriptor pool on the RHI thread.
    ///
    /// Uses reflection for parameter locations and validates every batch before borrowing descriptors.
    /// Returns the set handles, dynamic offsets, and push constant writes for command recording.
    [[nodiscard]] auto PrepareBindings(const RHIShaderBindings& Bindings) const
        -> std::expected<VulkanPipelineBindings, ErrorMessage>;

  private:
    explicit VulkanPipelineLayout(VulkanDescriptorManager& Descriptors) : m_Descriptors(Descriptors) {}

    /// @brief Validate and acquire descriptor sets after resolving the push constants.
    [[nodiscard]] auto PrepareDescriptorBindings(const RHIShaderBindings&             Bindings,
                                                 std::vector<VulkanPushConstantWrite> PushConstants) const
        -> std::expected<VulkanPipelineBindings, ErrorMessage>;

    VulkanDescriptorManager&               m_Descriptors;
    ShaderReflection                       m_Reflection     = {};
    vk::ShaderStageFlags                   m_Stages         = {};
    /// @brief Stores owned layouts by set index, with an empty entry for the shared bindless layout.
    std::vector<VulkanDescriptorSetLayout> m_SetLayouts     = {};
    vk::raii::PipelineLayout               m_PipelineLayout = nullptr;
};

} // namespace SoulEngine
