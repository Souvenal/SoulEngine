export module RHIVulkan.Command;

import Core;
import RHI;
import vulkan;
import std;

import RHIVulkan.Pipeline;

namespace SoulEngine {

export class VulkanGraphicsCmdVisitor final {
  public:
    VulkanGraphicsCmdVisitor(const VulkanGraphicsCmdVisitor&)                    = delete;
    auto operator=(const VulkanGraphicsCmdVisitor&) -> VulkanGraphicsCmdVisitor& = delete;
    /// @brief Transfers ownership of the active rendering scope.
    VulkanGraphicsCmdVisitor(VulkanGraphicsCmdVisitor&& Other) noexcept;
    ~VulkanGraphicsCmdVisitor();

    /// @brief Prepares the bindings and starts rendering with the pass attachments.
    [[nodiscard]] static auto Create(VulkanGraphicsPipeline&       Pipeline,
                                     const RHIShaderBindings&      Bindings,
                                     const RHIGraphicsAttachments& Attachments,
                                     vk::raii::CommandBuffer&      Buf)
        -> std::expected<VulkanGraphicsCmdVisitor, ErrorMessage>;

    /// @brief Returns the pass recording error, if any.
    [[nodiscard]] auto GetError() const -> const std::optional<ErrorMessage>& {
        return m_Error;
    }

    auto operator()(const RHISetViewportCmd& Cmd) -> void;

    auto operator()(const RHISetScissorCmd& Cmd) -> void;

    /// @brief Replace the vertex bindings for this rendering scope.
    auto operator()(const RHIBindVertexBuffersCmd& Cmd) -> void;

    /// @brief Bind an aligned UInt32 index view and retain its accessible index count.
    auto operator()(const RHIBindIndexBufferCmd& Cmd) -> void;

    /// @brief Record a direct draw with the pipeline vertex inputs.
    auto operator()(const RHIDrawCmd& Cmd) -> void;

    /// @brief Record a direct draw within the currently bound index view.
    auto operator()(const RHIDrawIndexedCmd& Cmd) -> void;

    /// @brief Record non-indexed draws from a validated argument range.
    auto operator()(const RHIDrawIndirectCmd& Cmd) -> void;

    /// @brief Record indexed draws sharing one index binding.
    auto operator()(const RHIDrawIndexedIndirectCmd& Cmd) -> void;

  private:
    /// @brief Check the current pass bindings before issuing a draw.
    [[nodiscard]] auto ValidateDrawBindings(bool Indexed) -> bool;

    /// @brief Takes ownership of the rendering scope already begun on InBuffer.
    VulkanGraphicsCmdVisitor(vk::raii::CommandBuffer& InBuffer, Uint32 RequiredSlots)
        : m_Buf(InBuffer), m_RequiredSlots(RequiredSlots) {}

    vk::raii::CommandBuffer&    m_Buf;
    Uint32                      m_RequiredSlots   = 0;
    Uint64                      m_BoundIndexCount = 0;
    std::vector<vk::Buffer>     m_VertexBuffers   = {};
    std::vector<vk::DeviceSize> m_VertexOffsets   = {};
    std::optional<ErrorMessage> m_Error           = std::nullopt;
    bool                        m_IsRendering     = true;
};

export class VulkanComputeCmdVisitor final {
  public:
    VulkanComputeCmdVisitor(const VulkanComputeCmdVisitor&)                    = delete;
    auto operator=(const VulkanComputeCmdVisitor&) -> VulkanComputeCmdVisitor& = delete;
    VulkanComputeCmdVisitor(VulkanComputeCmdVisitor&&) noexcept                = default;

    /// @brief Prepares and binds the compute pipeline's shader parameters before dispatch.
    [[nodiscard]] static auto
    Create(VulkanComputePipeline& Pipeline, const RHIShaderBindings& Bindings, vk::raii::CommandBuffer& Buf)
        -> std::expected<VulkanComputeCmdVisitor, ErrorMessage>;

    auto operator()(const RHIDispatchCmd& Cmd) -> void;

  private:
    /// @brief Borrows the command buffer with the compute pipeline already bound.
    explicit VulkanComputeCmdVisitor(vk::raii::CommandBuffer& InBuffer) : m_Buf(InBuffer) {}

    vk::raii::CommandBuffer& m_Buf;
};

export class VulkanRayTracingCmdVisitor final {
  public:
    VulkanRayTracingCmdVisitor(const VulkanRayTracingCmdVisitor&)                    = delete;
    auto operator=(const VulkanRayTracingCmdVisitor&) -> VulkanRayTracingCmdVisitor& = delete;
    VulkanRayTracingCmdVisitor(VulkanRayTracingCmdVisitor&&) noexcept                = default;

    /// @brief Prepares and binds the ray tracing pipeline's shader parameters before tracing rays.
    [[nodiscard]] static auto
    Create(VulkanRayTracingPipeline& Pipeline, const RHIShaderBindings& Bindings, vk::raii::CommandBuffer& Buf)
        -> std::expected<VulkanRayTracingCmdVisitor, ErrorMessage>;

    auto operator()(const RHITraceRaysCmd& Cmd) -> void;

  private:
    /// @brief Borrows the command buffer and the bound pipeline that supplies the shader binding table.
    VulkanRayTracingCmdVisitor(vk::raii::CommandBuffer& InBuffer, VulkanRayTracingPipeline& Pipeline)
        : m_Buf(InBuffer), m_Pipeline(Pipeline) {}

    vk::raii::CommandBuffer&  m_Buf;
    VulkanRayTracingPipeline& m_Pipeline;
};

export class VulkanTransferCmdVisitor final {
  public:
    VulkanTransferCmdVisitor(const VulkanTransferCmdVisitor&)                    = delete;
    auto operator=(const VulkanTransferCmdVisitor&) -> VulkanTransferCmdVisitor& = delete;

    /// @brief Records transfer commands into InBuffer.
    explicit VulkanTransferCmdVisitor(vk::raii::CommandBuffer& InBuffer) : m_Buf(InBuffer) {}

    /// @brief Returns the pass recording error, if any.
    [[nodiscard]] auto GetError() const -> const std::optional<ErrorMessage>& {
        return m_Error;
    }

    /// @brief Resolves and records the blit to the selected target mip on the RHI thread.
    auto operator()(const RHIBlitCmd& Cmd) -> void;

    /// @brief Records a blit using edges relative to the target mip on the RHI thread.
    auto operator()(const RHIBlitNormalizedCmd& Cmd) -> void;

    auto operator()(const RHIReadbackTextureCmd& Cmd) -> void;

  private:
    vk::raii::CommandBuffer&    m_Buf;
    std::optional<ErrorMessage> m_Error = std::nullopt;
};

} // namespace SoulEngine
