export module RHIMetal;

import Core;
import RHI;
import WindowSystem;
import std;

extern "C++" {
namespace MTL {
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
    [[nodiscard]] auto GetCommandQueue() const -> MTL::CommandQueue*;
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
    struct NativeState;
    UPtr<NativeState> m_State;
};

/// @brief Register Metal when the backend module loads.
RHIBackendFactory::AutoRegistrar<MetalRenderDevice> RegMetal{"Metal"};

} // namespace SoulEngine
