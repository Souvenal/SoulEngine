module;

// Required while Scene exposes entt::registry in its object layout. EngineLoop owns Application and can
// instantiate the Scene lifetime chain when replacing applications.
#include <entt/entt.hpp>
#include <imgui_threaded_rendering.h>

export module Launch;

import Core;
import WindowSystem;
import Editor;
import RHI;
import Scene;
import Renderer;
import std;
import EditorTypes;

namespace SoulEngine {

/// @brief Per-frame slot state in the triple-buffered Game→Render→RHI pipeline.
export enum class SlotState {
    Unknown = 0,
    Empty,
    GameReady,
    RenderReady,
};

/// @brief One element of the triple buffer.
export struct FrameSlot {
    std::mutex               Mutex;
    std::condition_variable  Cv;
    SlotState                State = SlotState::Empty;
    GameSnapshot             GameData;
    EditorSnapshot           EditorData;
    SPtr<IRenderer>          Renderer = nullptr;
    RenderResult             RenderPacket;
    UPtr<ImDrawDataSnapshot> ImGuiSnapshot           = nullptr;
    // Zero means this slot has not submitted GPU work yet, so its first RenderPacket does not need a timeline
    // wait before replacement.
    RHIFrameCompletion       Completion              = {};
    // RHIThread flips this false only while it may still read RenderPacket. RenderThread must observe true
    // before replacing that packet.
    bool                     RhiConsumedRenderPacket = true;
};

constexpr Uint32 kSlotCount = 3;

/// @brief Own the process-wide engine runtime from startup through destruction on the Game thread.
export class EngineLoop {
  public:
    /// @brief On the Game thread, stop the engine threads and release services acquired during startup.
    ~EngineLoop();

    /// @brief Process command-line arguments and load engine configuration.
    /// @details Currently only loads the engine configuration file; no
    /// command-line argument handling is implemented yet.
    [[nodiscard]] auto PreInit(std::span<char*> CmdLineArgs) -> std::expected<void, ErrorMessage>;

    /// @brief Attempt runtime startup once on the Game thread; acquired services live until destruction.
    [[nodiscard]] auto Init() -> std::expected<void, ErrorMessage>;

    /// @brief Spawn worker threads and run the main-thread game loop.
    auto Run() -> void;

  private:
    /// @brief Broadcast fatal error to all loops and trigger teardown.
    auto SignalFatalError() -> void;
    // Loops

    auto GameLoop() -> void;

    auto RenderLoop(std::stop_token Stop) -> void;

    auto RHILoop(std::stop_token Stop) -> void;
    // State

    Editor                                m_Editor;
    // The window's platform backend uses the Editor's ImGui context during reverse-order destruction.
    UPtr<IWindowSystem>                   m_WindowSystem;
    std::chrono::steady_clock::time_point m_LastTickTime;

    std::array<FrameSlot, kSlotCount> m_Slots           = {};
    Uint32                            m_GameSlotIndex   = 0;
    Uint32                            m_RenderSlotIndex = 0;
    Uint32                            m_RHISlotIndex    = 0;

    std::atomic<bool> m_FatalError = false;

    std::jthread m_RenderThread;
    std::jthread m_RHIThread;
};

} // namespace SoulEngine
