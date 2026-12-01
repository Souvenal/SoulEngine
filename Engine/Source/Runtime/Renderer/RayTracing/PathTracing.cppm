export module Renderer.RayTracing.PathTracing;

import Core;
import RHI;
import RenderGraph;

import std;
import ShaderCompiler;
import Shader;

namespace SoulEngine {

/// @brief Trace dimensions for one frame (CPU passthrough, declared as one
/// aggregate field to stay within the Parameter arity cap).
export struct PathTracingExtent {
    Uint32 Width  = 0;
    Uint32 Height = 0;
};

/// @brief The path-tracing pass: binds the frame's TLAS and tables, then
/// dispatches rays.
///
/// Acceleration-structure builds no longer live in the graph: the device
/// executes the pending BLAS batch and the TLAS rebuild (carried by RenderResult) at the start of the frame's
/// execution, ahead of every pass. All table buffers are graph-created transients resolved at Compile.
export class PathTracingPass {
  public:
    static constexpr StringView  Name = "PathTracingPass";
    static constexpr RHIPassType Type = RHIPassType::RayTracing;

    /// @brief Describes the pipeline built asynchronously on the first required use.
    [[nodiscard]] static auto BuildPipelineRequest() -> RayTracingPipelineRequest {
        const auto ShaderPath = EnginePaths::Get().EngineShadersDirPath() / "RayTracing" / "RayTracing.slang";
        return RayTracingPipelineRequest{
            .Shader =
                {
                    .RayGeneration = {.SourcePath = ShaderPath, .EntryPoint = "rayGenMain"},
                    .MissEntries =
                        {
                            {.SourcePath = ShaderPath, .EntryPoint = "missMain"},
                            {.SourcePath = ShaderPath, .EntryPoint = "shadowMissMain"},
                        },
                    .HitGroups =
                        {
                            {.Type       = ShaderRayTracingHitGroupType::Triangles,
                             .ClosestHit = ShaderEntry{.SourcePath = ShaderPath, .EntryPoint = "closestHitMain"}},
                            {.Type       = ShaderRayTracingHitGroupType::Triangles,
                             .ClosestHit = ShaderEntry{.SourcePath = ShaderPath, .EntryPoint = "shadowClosestHitMain"}},
                        },
                },
        };
    }

    struct Parameter {
        RGTextureView<RHITextureUsage::Storage, RHIAccess::Write> Output;
        RGTextureView<RHITextureUsage::Storage, RHIAccess::Write> PrimaryNormal;
        RGTextureView<RHITextureUsage::Storage, RHIAccess::Write> PrimaryEntityId;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>    Instances;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>    Geometries;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>    Materials;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>    Lights;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>   Frame;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>   View;
        // Passthrough (declare no access)
        /// The frame's TLAS, bound for the trace; built by the frame-start AS phase, not by this pass.
        RHIRef<RHITopLevelAccelerationStructure>                  TlasRef       = nullptr;
        RHIRef<RHISampler>                                        LinearSampler = nullptr;
        PathTracingExtent                                         Extent        = {};
    };

    [[nodiscard]] static auto BuildBindings(const Parameter& Params) -> RHIShaderBindings {
        RHIShaderBindings Bindings;
        Bindings.SetTlas("g_rayTracing.tlas", RHITlasView{.Tlas = Params.TlasRef});
        Bindings.SetTexture("g_rayTracing.output", Params.Output.ResolvedView());
        Bindings.SetTexture("g_rayTracing.primaryNormal", Params.PrimaryNormal.ResolvedView());
        Bindings.SetTexture("g_rayTracing.primaryEntityId", Params.PrimaryEntityId.ResolvedView());
        Bindings.SetBuffer("g_rayTracing.instances", Params.Instances.ResolvedView());
        Bindings.SetBuffer("g_rayTracing.geometryTable.records", Params.Geometries.ResolvedView());
        Bindings.SetBuffer("g_rayTracing.materials", Params.Materials.ResolvedView());
        Bindings.SetBuffer("g_rayTracing.lights", Params.Lights.ResolvedView());
        Bindings.SetBuffer("g_rayTracing.frame", Params.Frame.ResolvedView());
        Bindings.SetBuffer("g_rayTracing.view", Params.View.ResolvedView());
        Bindings.SetSampler("g_rayTracing.linearSampler", RHISamplerView{.Sampler = Params.LinearSampler});

        return Bindings;
    }

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHIRayTracingCommandList, ErrorMessage> {
        if (Params.Extent.Width == 0 || Params.Extent.Height == 0)
            return std::unexpected(ErrorMessage("Path tracing pass extent is empty"));

        RHIRayTracingCommandList Commands;
        Commands.TraceRays(Params.Extent.Width, Params.Extent.Height);
        return Commands;
    }
};

} // namespace SoulEngine
