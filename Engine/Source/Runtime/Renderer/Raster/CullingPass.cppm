module;

#include <hlsl++.h>

export module Renderer.Raster.CullingPass;

import Core;
import RHI;
import RenderGraph;
import Scene;

import std;
import ShaderCompiler;

namespace SoulEngine {

export struct CullingPushConstants {
    Uint32 InstanceCount = 0;
    Uint32 CommandCount  = 0;
};

/// @brief Per-view culling pass (placeholder: copies instances one-to-one).
///
/// Future: frustum-culls instances into ViewInstanceBuffer via atomic append and regenerates
/// ViewIndirectBuffer grouped by geometryID on the GPU.
export class CullingPass {
  public:
    static constexpr StringView  Name = "CullingPass";
    static constexpr RHIPassType Type = RHIPassType::Compute;

    /// @brief Describes the pipeline built asynchronously on the first required use.
    [[nodiscard]] static auto BuildPipelineRequest() -> ComputePipelineRequest {
        const auto ShaderPath = EnginePaths::Get().EngineShadersDirPath() / "Raster" / "CullingCompute.slang";
        return ComputePipelineRequest{
            .Shader =
                {
                    .Compute = {.SourcePath = ShaderPath, .EntryPoint = "cullMain"},
                },
        };
    }

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Write> ViewInstances;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Write> ViewIndirect;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Write> ViewCounter;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>  SceneInstances;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>  SceneIndirect;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>  GeometryTable;
        Uint32                                                  InstanceCount = 0; ///< CPU passthrough: dispatch size.
        Uint32                                                  CommandCount  = 0;
    };

    [[nodiscard]] static auto BuildBindings(const Parameter& Params) -> RHIShaderBindings {
        RHIShaderBindings Bindings;
        Bindings.SetBuffer("g_cullPass.sceneInstances", Params.SceneInstances.ResolvedView());
        Bindings.SetBuffer("g_cullPass.sceneIndirectCommands", Params.SceneIndirect.ResolvedView());
        Bindings.SetBuffer("g_cullPass.geometryTable.records", Params.GeometryTable.ResolvedView());
        Bindings.SetBuffer("g_cullPass.viewInstances", Params.ViewInstances.ResolvedView());
        Bindings.SetBuffer("g_cullPass.viewIndirectCommands", Params.ViewIndirect.ResolvedView());
        Bindings.SetBuffer("g_cullPass.viewCounter", Params.ViewCounter.ResolvedView());

        Bindings.AddPushConstants("push",
                                  CullingPushConstants{
                                      .InstanceCount = Params.InstanceCount,
                                      .CommandCount  = Params.CommandCount,
                                  });

        return Bindings;
    }

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHIComputeCommandList, ErrorMessage> {
        if (Params.InstanceCount == 0)
            return std::unexpected(ErrorMessage("Culling pass instance count is zero"));

        RHIComputeCommandList Commands;
        Commands.Dispatch((std::max(Params.InstanceCount, Params.CommandCount) + 63) / 64);
        return Commands;
    }
};

} // namespace SoulEngine
