module;

#include <Metal/Metal.hpp>

export module RHIMetal.RenderDevice;

import Core;
import RHI;
import WindowSystem;
import RHIMetal.Context;
import RHIMetal.FrameContext;
import RHIMetal.Swapchain;
import RHIMetal.ImGuiRenderer;
import RHIMetal.Binding;
import RHIMetal.Pipeline;
import RHIMetal.Command;
import std;

extern "C++" {
namespace MTL4 {
class CommandQueue;
}
}

namespace SoulEngine {

/// @brief Own the Metal device and queue between Initialize and Shutdown on the RHI thread.
export class MetalRenderDevice final : public RHIRenderDevice {
  public:
    /// @brief Construct an inactive factory instance.
    MetalRenderDevice();
    ~MetalRenderDevice() override;

    /// @brief Acquire the system GPU and its command queue.
    [[nodiscard]] auto Initialize(IWindowSystem* WindowSys) -> std::expected<void, ErrorMessage> override;
    /// @brief Identify this backend independently of device initialization.
    [[nodiscard]] auto GetBackendType() const -> RHIBackendType override;
    /// @brief Borrow the native queue for encoding while initialized, or return null when inactive.
    [[nodiscard]] auto GetCommandQueue() const -> MTL4::CommandQueue*;
    /// @brief Allocate buffer storage for a persistent or transient handle.
    [[nodiscard]] auto CreateBuffer(StringView Name, const RHIBufferDesc& Desc)
        -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> override;
    /// @brief Allocate a private texture with the declared roles.
    [[nodiscard]] auto CreateTexture(StringView Name, const RHITextureDesc& Desc)
        -> std::expected<RHIRef<RHITexture>, ErrorMessage> override;
    /// @brief Create immutable Metal sampling state.
    [[nodiscard]] auto CreateSampler(StringView Name, const RHISamplerDesc& Desc)
        -> std::expected<RHIRef<RHISampler>, ErrorMessage> override;
    /// @brief Allocate a shared ring for Game thread polling.
    [[nodiscard]] auto CreateReadback(StringView Name, Uint64 SizeBytes)
        -> std::expected<RHIRef<RHIReadback>, ErrorMessage> override;
    /// @brief Snapshot a complete buffer for the submitting frame.
    [[nodiscard]] auto UploadBuffer(RHIRef<RHIBuffer> Buffer, std::span<const std::byte> Data)
        -> std::expected<void, ErrorMessage> override;
    /// @brief Snapshot mip zero for the submitting frame.
    [[nodiscard]] auto UploadTexture(RHIRef<RHITexture> Texture, std::span<const std::byte> Data)
        -> std::expected<void, ErrorMessage> override;
    /// @brief Append sampled images on the submitting frame's RHI queue.
    [[nodiscard]] auto RegisterBindlessTextures(std::span<const RHIRef<RHITexture>> Textures)
        -> std::expected<void, ErrorMessage> override;
    /// @brief Look up a handle published by the RHI thread.
    [[nodiscard]] auto FindBindlessTextureHandle(const RHIRef<RHITexture>& Texture) const
        -> std::optional<RHIBindlessTextureHandle> override;
    /// @brief Create Metal raster state for the linked graphics program.
    [[nodiscard]] auto CreateGraphicsPipeline(StringView Name, const RHIGraphicsPipelineDesc& Desc)
        -> std::expected<RHIRef<RHIGraphicsPipeline>, ErrorMessage> override;
    /// @brief Translate a linked SPIR-V kernel into a Metal compute pipeline.
    [[nodiscard]] auto CreateComputePipeline(StringView Name, const RHIComputePipelineDesc& Desc)
        -> std::expected<RHIRef<RHIComputePipeline>, ErrorMessage> override;
    /// @brief Return the stable color target shared with Render.
    [[nodiscard]] auto GetBackBuffer() const -> RHIRef<RHITexture> override;
    /// @brief Acquire a drawable and start a command buffer on the RHI thread.
    [[nodiscard]] auto BeginFrame() -> std::expected<void, ErrorMessage> override;
    /// @brief Check the active frame after frame-affined tasks have drained.
    [[nodiscard]] auto Tick() -> std::expected<void, ErrorMessage> override;
    /// @brief Encode the packet's ordered passes into the active command buffer.
    [[nodiscard]] auto Execute(RenderResult& Result) -> std::expected<void, ErrorMessage> override;
    /// @brief Present and publish a completion token to Render.
    [[nodiscard]] auto EndFrame() -> std::expected<RHIFrameCompletion, ErrorMessage> override;
    /// @brief Wait for a submitted frame from Render or RHI.
    [[nodiscard]] auto WaitFinish(const RHIFrameCompletion& Completion) -> std::expected<void, ErrorMessage> override;
    /// @brief Return the active RHI slot index.
    [[nodiscard]] auto GetCurrentFrameIndex() const -> Uint32 override;
    /// @brief Wait for all previously committed work on the queue.
    [[nodiscard]] auto WaitIdle() -> std::expected<void, ErrorMessage> override;
    /// @brief Drain the queue and release the native objects. Repeated calls are safe.
    [[nodiscard]] auto Shutdown() -> std::expected<void, ErrorMessage> override;

  private:
    MetalContext                                                                       m_Context;
    MetalSwapchain                                                                     m_Swapchain;
    MetalImGuiRenderer                                                                 m_Overlay;
    MetalFrameContext*                                                                 m_Active = nullptr;
    std::vector<std::function<void(MetalFrameContext&, MTL4::ComputeCommandEncoder&)>> m_Uploads;
    MetalBlitPipelines                                                                 m_BlitPipelines;
    MetalTextureHeap                                                                   m_Heap;
    std::mutex                                                                         m_Mutex;
    std::vector<MetalFrameContext>                                                     m_Slots;
    std::vector<std::shared_future<bool>>                                              m_Published;
    Uint64                                                                             m_Submitted = 0;
};

} // namespace SoulEngine
