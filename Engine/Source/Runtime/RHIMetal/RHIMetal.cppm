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
