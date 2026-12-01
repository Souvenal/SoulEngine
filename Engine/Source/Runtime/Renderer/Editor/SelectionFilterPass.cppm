module;

#include <hlsl++.h>

export module Renderer.EditorPasses.SelectionFilterPass;

import Core;
import RHI;
import RenderGraph;
import Scene;

import std;
import ShaderCompiler;

namespace SoulEngine {

/// @brief Filters culling output instances by entity ID for editor selection.
export class SelectionFilterPass {
    struct PushConstants {
        Uint32 SelectedEntityId = 0;
    };

  public:
    static constexpr StringView  Name = "SelectionFilterPass";
    static constexpr RHIPassType Type = RHIPassType::Compute;

    /// @brief Describes the pipeline built asynchronously on the first required use.
    [[nodiscard]] static auto BuildPipelineRequest() -> ComputePipelineRequest {
        const auto ShaderPath = EnginePaths::Get().EngineShadersDirPath() / "Editor" / "SelectionFilter.slang";
        return ComputePipelineRequest{
            .Shader =
                {
                    .Compute = {.SourcePath = ShaderPath, .EntryPoint = "filterMain"},
                },
        };
    }

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>                    ViewInstances;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>                    ViewIndirect;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Write>                   SelectedInstances;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Write>                   SelectedIndirect;
        /// @brief Per-command selected counts.
        ///
        /// Created with zero-initialized InitialData (historical crash fix): the filter accumulates
        /// per-command counts via InterlockedAdd — an RMW, hence the declared Read|Write.
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read | RHIAccess::Write> SelectedCounters;
        Uint32                                                                    CommandCount     = 0;
        Uint32                                                                    SelectedEntityId = 0;
    };

    [[nodiscard]] static auto BuildBindings(const Parameter& Params) -> RHIShaderBindings {
        RHIShaderBindings Bindings;
        Bindings.SetBuffer("g_selectionFilter.sceneInstances", Params.ViewInstances.ResolvedView());
        Bindings.SetBuffer("g_selectionFilter.sceneIndirectCommands", Params.ViewIndirect.ResolvedView());
        Bindings.SetBuffer("g_selectionFilter.selectedInstances", Params.SelectedInstances.ResolvedView());
        Bindings.SetBuffer("g_selectionFilter.selectedIndirectCommands", Params.SelectedIndirect.ResolvedView());
        Bindings.SetBuffer("g_selectionFilter.commandCounters", Params.SelectedCounters.ResolvedView());

        Bindings.AddPushConstants("push", PushConstants{.SelectedEntityId = Params.SelectedEntityId});

        return Bindings;
    }

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHIComputeCommandList, ErrorMessage> {
        if (Params.CommandCount == 0)
            return std::unexpected(ErrorMessage("Selection filter pass command count is zero"));

        RHIComputeCommandList Commands;
        Commands.Dispatch(Params.CommandCount);
        return Commands;
    }
};

} // namespace SoulEngine
