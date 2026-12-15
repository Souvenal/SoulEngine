module;

#include <vk_mem_alloc.h>

export module RHIVulkan.Pipeline;

import vulkan;

import RHI;
import Shader;
import std;

import RHIVulkan.Types;
import RHIVulkan.Descriptor;
import RHIVulkan.PipelineLayout;
import RHIVulkan.Context;
import RHIVulkan.Staging;
import Core;

namespace SoulEngine {

/// @brief Owns the resolved vertex state through native pipeline creation.
export struct VulkanVertexInputLayout {
    std::vector<vk::VertexInputBindingDescription>   Bindings   = {};
    std::vector<vk::VertexInputAttributeDescription> Attributes = {};
};

/// @brief Matches CPU storage to the locations consumed by the compiled vertex shader.
export [[nodiscard]] auto ResolveVulkanVertexInputLayout(const RHIVertexInputLayoutDesc&             Layout,
                                                         std::span<const ShaderVertexInputAttribute> Inputs,
                                                         Uint32 MaxVertexInputBindings)
    -> std::expected<VulkanVertexInputLayout, ErrorMessage>;

/// @brief Owns the Vulkan specialization data through native pipeline creation.
export struct VulkanSpecializationData {
    std::vector<vk::SpecializationMapEntry> MapEntries = {};
    std::vector<std::byte>                  Bytes      = {};

    /// @brief Returns the Vulkan view, which borrows the entries and bytes from this object.
    [[nodiscard]] auto GetInfo() const -> std::optional<vk::SpecializationInfo>;
};

/// @brief Validates overrides against shader reflection and packs their Vulkan payloads.
export [[nodiscard]] auto BuildVulkanSpecializationData(std::span<const RHISpecializationConstant> Values,
                                                        const ShaderReflection&                    Reflection)
    -> std::expected<VulkanSpecializationData, ErrorMessage>;

export class VulkanGraphicsPipeline final : public RHIGraphicsPipeline {
  public:
    explicit VulkanGraphicsPipeline(String Name, VulkanPipelineLayout Layout)
        : RHIGraphicsPipeline(std::move(Name)), m_Layout(std::move(Layout)) {}

    [[nodiscard]] auto PrepareBindings(const RHIShaderBindings& Bindings) const
        -> std::expected<VulkanPipelineBindings, ErrorMessage> {
        return m_Layout.PrepareBindings(Bindings);
    }

    ~VulkanGraphicsPipeline() override = default;

    VulkanGraphicsPipeline(const VulkanGraphicsPipeline&)                    = delete;
    auto operator=(const VulkanGraphicsPipeline&) -> VulkanGraphicsPipeline& = delete;

    /// @brief Create a Vulkan graphics pipeline from an RHI descriptor.
    ///
    /// Shader modules are transient — destroyed when this function returns.
    [[nodiscard]] static auto Create(const VulkanResourceContext&   Context,
                                     VulkanDescriptorManager&       Descriptors,
                                     StringView                     Name,
                                     const RHIGraphicsPipelineDesc& Desc)
        -> std::expected<UPtr<VulkanGraphicsPipeline>, ErrorMessage>;

    /// @brief Returns the consecutive buffer span needed to cover all consumed attribute slots.
    [[nodiscard]] auto RequiredVertexBufferSlots() const -> Uint32 {
        return m_RequiredVertexBufferSlots;
    }

    /// Return the native VkPipeline handle.
    [[nodiscard]] auto Get() const -> vk::Pipeline {
        return *m_VkPipeline;
    }

    [[nodiscard]] auto IsCompatibleWith(std::span<const RHIFormat> ColorFormats, RHIFormat DepthFormat) const -> bool {
        return std::ranges::equal(m_ColorFormats, ColorFormats) && m_DepthFormat == DepthFormat;
    }

  private:
    Uint32                 m_RequiredVertexBufferSlots = 0;
    VulkanPipelineLayout   m_Layout;
    vk::raii::Pipeline     m_VkPipeline   = nullptr;
    std::vector<RHIFormat> m_ColorFormats = {};
    RHIFormat              m_DepthFormat  = RHIFormat::Unknown;
};

// VulkanComputePipeline — concrete Vulkan compute pipeline.

export class VulkanComputePipeline final : public RHIComputePipeline {
  public:
    explicit VulkanComputePipeline(String Name, VulkanPipelineLayout Layout)
        : RHIComputePipeline(std::move(Name)), m_Layout(std::move(Layout)) {}

    [[nodiscard]] auto PrepareBindings(const RHIShaderBindings& Bindings) const
        -> std::expected<VulkanPipelineBindings, ErrorMessage> {
        return m_Layout.PrepareBindings(Bindings);
    }

    ~VulkanComputePipeline() override = default;

    VulkanComputePipeline(const VulkanComputePipeline&)                    = delete;
    auto operator=(const VulkanComputePipeline&) -> VulkanComputePipeline& = delete;

    [[nodiscard]] static auto Create(const VulkanResourceContext&  Context,
                                     VulkanDescriptorManager&      Descriptors,
                                     StringView                    Name,
                                     const RHIComputePipelineDesc& Desc)
        -> std::expected<UPtr<VulkanComputePipeline>, ErrorMessage>;

    [[nodiscard]] auto Get() const -> vk::Pipeline {
        return *m_VkPipeline;
    }

  private:
    VulkanPipelineLayout m_Layout;
    vk::raii::Pipeline   m_VkPipeline = nullptr;
};

/// Backend-independent layout for the immutable shader-binding-table payload.
struct VulkanShaderBindingTableRegionLayout {
    Uint64 Offset      = 0;
    Uint64 Stride      = 0;
    Uint64 Size        = 0;
    Uint32 RecordCount = 0;
};

/// SBT allocation layout derived from Vulkan ray-tracing pipeline properties.
struct VulkanShaderBindingTableLayout {
    Uint64                               HandleSize    = 0;
    Uint64                               RecordStride  = 0;
    Uint64                               TotalSize     = 0;
    VulkanShaderBindingTableRegionLayout RayGeneration = {};
    VulkanShaderBindingTableRegionLayout Miss          = {};
    VulkanShaderBindingTableRegionLayout Hit           = {};
    VulkanShaderBindingTableRegionLayout Callable      = {};
};

/// Calculate SBT offsets while preserving Vulkan's handle and base-alignment invariants.
export [[nodiscard]] auto VulkanCreateShaderBindingTableLayout(Uint32 HandleSize,
                                                               Uint32 HandleAlignment,
                                                               Uint32 BaseAlignment,
                                                               Uint32 MaxShaderGroupStride,
                                                               Uint32 RayGenerationRecordCount,
                                                               Uint32 MissRecordCount,
                                                               Uint32 HitRecordCount,
                                                               Uint32 CallableRecordCount)
    -> std::expected<VulkanShaderBindingTableLayout, ErrorMessage>;

/// @brief Vulkan realization of a ray-tracing pipeline and its immutable shader-binding table.
///
/// The SBT lives in self-owned device-local storage created with the pipeline (the base address is aligned to
/// shaderGroupBaseAlignment at creation, so the strided regions bake synchronously); the packed bytes stage
/// through the device-owned staging belt via a frame-affined task and land in the frame-start upload batch,
/// so a same-frame trace pass is safe by submission order (the GpuOnly buffer contract).
export class VulkanRayTracingPipeline final : public RHIRayTracingPipeline {
  public:
    explicit VulkanRayTracingPipeline(String Name, VulkanPipelineLayout Layout)
        : RHIRayTracingPipeline(std::move(Name)), m_Layout(std::move(Layout)) {}

    [[nodiscard]] auto PrepareBindings(const RHIShaderBindings& Bindings) const
        -> std::expected<VulkanPipelineBindings, ErrorMessage> {
        return m_Layout.PrepareBindings(Bindings);
    }

    /// @brief The SBT buffer's native destruction rides the backend deferred deletion queue.
    ///
    /// A virtual timeline event keeps it valid until the submission that referenced it has drained.
    ~VulkanRayTracingPipeline() override;

    VulkanRayTracingPipeline(const VulkanRayTracingPipeline&)                    = delete;
    auto operator=(const VulkanRayTracingPipeline&) -> VulkanRayTracingPipeline& = delete;

    [[nodiscard]] static auto Create(const VulkanResourceContext&     Context,
                                     VulkanDescriptorManager&         Descriptors,
                                     VulkanStagingBelt&               Staging,
                                     StringView                       Name,
                                     const RHIRayTracingPipelineDesc& Desc)
        -> std::expected<UPtr<VulkanRayTracingPipeline>, ErrorMessage>;

    [[nodiscard]] auto Get() const -> vk::Pipeline {
        return *m_VkPipeline;
    }

    [[nodiscard]] auto GetRayGenerationRegion() const -> const vk::StridedDeviceAddressRegionKHR& {
        return m_RayGenerationRegion;
    }

    [[nodiscard]] auto GetMissRegion() const -> const vk::StridedDeviceAddressRegionKHR& {
        return m_MissRegion;
    }

    [[nodiscard]] auto GetHitRegion() const -> const vk::StridedDeviceAddressRegionKHR& {
        return m_HitRegion;
    }

    [[nodiscard]] auto GetCallableRegion() const -> const vk::StridedDeviceAddressRegionKHR& {
        return m_CallableRegion;
    }

  private:
    VulkanPipelineLayout              m_Layout;
    vk::raii::Pipeline                m_VkPipeline          = nullptr;
    VulkanDeferredDeletionQueue*      m_DeferredQueue       = nullptr; ///< borrowed; owned by the resource context
    vk::Buffer                        m_SbtBuffer           = nullptr; ///< device-local shader binding table storage
    VmaAllocation                     m_SbtAllocation       = nullptr;
    vk::StridedDeviceAddressRegionKHR m_RayGenerationRegion = {};
    vk::StridedDeviceAddressRegionKHR m_MissRegion          = {};
    vk::StridedDeviceAddressRegionKHR m_HitRegion           = {};
    vk::StridedDeviceAddressRegionKHR m_CallableRegion      = {};
};

} // namespace SoulEngine
