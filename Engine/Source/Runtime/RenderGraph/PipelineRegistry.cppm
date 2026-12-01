export module RenderGraph.PipelineRegistry;

import Core;
import RHI;
import RenderGraph.Types;
import std;

namespace SoulEngine {

/// @brief Cross-frame cache of asynchronously built pipelines keyed by request contents.
///
/// Request and query pipelines on the Render thread. The cache is mutex-protected, and async completion
/// publishes through RHIRef.
export class PipelineRegistry final : public Singleton<PipelineRegistry> {
    friend class Singleton<PipelineRegistry>;

    // Lifecycle (Launch calls these explicitly)
  public:
    /// Clear and reset (idempotent; call before SelectRenderer).
    auto Init() -> void;

    /// @brief Release every entry (pipeline RHIRefs drop to empty).
    ///
    /// Must run before `RHIRenderDevice::Destroy()` — payload destruction needs a live queue.
    auto Clear() -> void;

    /// @brief Returns the cached pipeline reference or starts an asynchronous build for a new request.
    [[nodiscard]] auto GetOrRequestPipeline(const RGPipelineRequest& Request, StringView Name) -> RGPipelineRef;

  private:
    PipelineRegistry()  = default;
    ~PipelineRegistry() = default;

    struct Entry {
        RGPipelineRequest Request  = {};
        RGPipelineRef     Pipeline = {};
    };

    std::mutex         m_Mutex   = {};
    std::vector<Entry> m_Entries = {};
};

} // namespace SoulEngine
