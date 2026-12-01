module;

// Clang 22 named-modules bug: concepts are shadowed through the std re-export chain (import Core/RHI);
// textual include restores them.
#include <concepts>

module RenderGraph.PipelineRegistry;

import Core;
import RHI;
import ShaderCompiler;
import TaskGraph;
import std;

namespace SoulEngine {

template <typename PipelineT, typename PipelineDescT, typename CreateFn>
auto PublishPipelineOnRhiThread(RHIRef<PipelineT> PipelineRef,
                                String            Name,
                                PipelineDescT     PipelineDesc,
                                CreateFn&&        Create) -> void {
    auto       Created = std::forward<CreateFn>(Create)(Name, PipelineDesc);
    const auto Publish = [&PipelineRef](RHIRef<PipelineT>&& Source) -> std::expected<void, ErrorMessage> {
        return PipelineRef.Publish(std::move(Source), RHIRefState::Ready);
    };
    if (auto Result = std::move(Created).and_then(Publish); !Result)
        PipelineRef.MarkFailed(Result.error());
}

/// Async create (moved from ResourcePipeline; logic equivalent).
[[nodiscard]] auto StartGraphicsAsyncLocked(String Name, GraphicsPipelineRequest Desc) -> RHIRef<RHIGraphicsPipeline> {
    auto PipelineRef = RHIRef<RHIGraphicsPipeline>::Create();

    // The background closure owns the descriptor through shader compilation.

    auto EnqueueResult =
        TaskGraph::Get().EnqueueBackground([Desc = std::move(Desc), Name = std::move(Name), PipelineRef]() mutable {
            Desc.Shader.IncludeDirs.push_back(EnginePaths::Get().EngineShadersDirPath());
            auto Program = ShaderCompiler::Get().CompileGraphics(Desc.Shader);
            if (!Program) {
                auto Error = Program.error().Append(Format("Graphics pipeline shaders '{}'/'{}' + '{}'/'{}'",
                                                           Desc.Shader.Vertex.SourcePath.string(),
                                                           Desc.Shader.Vertex.EntryPoint,
                                                           Desc.Shader.Fragment.SourcePath.string(),
                                                           Desc.Shader.Fragment.EntryPoint));
                LogError("Failed to prepare graphics pipeline: {}", Error.ToString());
                PipelineRef.MarkFailed(std::move(Error));
                return;
            }

            auto PipelineDesc = RHIGraphicsPipelineDesc{
                .Program = std::move(*Program),
                .State   = std::move(Desc.State),
            };
            auto EnqueueResult = TaskGraph::Get().EnqueueTask(
                ThreadQueue::RHI,
                [PipelineRef, Name = std::move(Name), PipelineDesc = std::move(PipelineDesc)]() mutable {
                    PublishPipelineOnRhiThread(
                        PipelineRef,
                        std::move(Name),
                        std::move(PipelineDesc),
                        [](const String& PipelineName, const RHIGraphicsPipelineDesc& PipelineDescArg) {
                            return RHIRenderDevice::Get().CreateGraphicsPipeline(PipelineName, PipelineDescArg);
                        });
                });
            if (!EnqueueResult)
                PipelineRef.MarkFailed(EnqueueResult.error());
        });
    if (!EnqueueResult)
        PipelineRef.MarkFailed(EnqueueResult.error());
    return PipelineRef;
}

[[nodiscard]] auto StartComputeAsyncLocked(String Name, ComputePipelineRequest Desc) -> RHIRef<RHIComputePipeline> {
    auto PipelineRef = RHIRef<RHIComputePipeline>::Create();

    auto EnqueueResult =
        TaskGraph::Get().EnqueueBackground([Desc = std::move(Desc), Name = std::move(Name), PipelineRef]() mutable {
            Desc.Shader.IncludeDirs.push_back(EnginePaths::Get().EngineShadersDirPath());
            auto Program = ShaderCompiler::Get().CompileCompute(Desc.Shader);
            if (!Program) {
                auto Error = Program.error().Append(Format("Compute pipeline shader '{}'/'{}'",
                                                           Desc.Shader.Compute.SourcePath.string(),
                                                           Desc.Shader.Compute.EntryPoint));
                LogError("Failed to prepare compute pipeline: {}", Error.ToString());
                PipelineRef.MarkFailed(std::move(Error));
                return;
            }

            auto PipelineDesc = RHIComputePipelineDesc{
                .Program = std::move(*Program),
                .State   = std::move(Desc.State),
            };
            auto EnqueueResult = TaskGraph::Get().EnqueueTask(
                ThreadQueue::RHI,
                [PipelineRef, Name = std::move(Name), PipelineDesc = std::move(PipelineDesc)]() mutable {
                    PublishPipelineOnRhiThread(
                        PipelineRef,
                        std::move(Name),
                        std::move(PipelineDesc),
                        [](const String& PipelineName, const RHIComputePipelineDesc& PipelineDescArg) {
                            return RHIRenderDevice::Get().CreateComputePipeline(PipelineName, PipelineDescArg);
                        });
                });
            if (!EnqueueResult)
                PipelineRef.MarkFailed(EnqueueResult.error());
        });
    if (!EnqueueResult)
        PipelineRef.MarkFailed(EnqueueResult.error());
    return PipelineRef;
}

/// Async create (logic moved from the retired Resource:Pipeline workflow).
[[nodiscard]] auto StartRayTracingAsyncLocked(String Name, RayTracingPipelineRequest Desc)
    -> RHIRef<RHIRayTracingPipeline> {
    auto PipelineRef = RHIRef<RHIRayTracingPipeline>::Create();

    auto EnqueueResult =
        TaskGraph::Get().EnqueueBackground([Desc = std::move(Desc), Name = std::move(Name), PipelineRef]() mutable {
            Desc.Shader.IncludeDirs.push_back(EnginePaths::Get().EngineShadersDirPath());
            auto Program = ShaderCompiler::Get().CompileRayTracing(Desc.Shader);
            if (!Program) {
                auto Error = Program.error().Append(
                    Format("Ray-tracing pipeline shader '{}'", Desc.Shader.RayGeneration.SourcePath.string()));
                LogError("Failed to prepare ray-tracing pipeline: {}", Error.ToString());
                PipelineRef.MarkFailed(std::move(Error));
                return;
            }

            auto PipelineDesc = RHIRayTracingPipelineDesc{
                .Program = std::move(*Program),
                .State   = std::move(Desc.State),
            };
            auto EnqueueResult = TaskGraph::Get().EnqueueTask(
                ThreadQueue::RHI,
                [PipelineRef, Name = std::move(Name), PipelineDesc = std::move(PipelineDesc)]() mutable {
                    PublishPipelineOnRhiThread(
                        PipelineRef,
                        std::move(Name),
                        std::move(PipelineDesc),
                        [](const String& PipelineName, const RHIRayTracingPipelineDesc& PipelineDescArg) {
                            return RHIRenderDevice::Get().CreateRayTracingPipeline(PipelineName, PipelineDescArg);
                        });
                });
            if (!EnqueueResult)
                PipelineRef.MarkFailed(EnqueueResult.error());
        });
    if (!EnqueueResult)
        PipelineRef.MarkFailed(EnqueueResult.error());
    return PipelineRef;
}

auto PipelineRegistry::Init() -> void {
    std::scoped_lock Lock(m_Mutex);
    m_Entries.clear();
}

auto PipelineRegistry::Clear() -> void {
    std::scoped_lock Lock(m_Mutex);
    // Dropping every entry releases the last RHIRef on each pipeline and enqueues payload destruction
    // onto GDeferredDeletionQueue (RHIRef.cppm:89-95). The caller (Launch Shutdown) must keep Clear()
    // ahead of RHIRenderDevice::Destroy() (D4).
    m_Entries.clear();
}

[[nodiscard]] auto PipelineRegistry::GetOrRequestPipeline(const RGPipelineRequest& Request, StringView Name)
    -> RGPipelineRef {
    std::scoped_lock Lock(m_Mutex);
    for (const auto& Cached : m_Entries) {
        if (Cached.Request == Request)
            return Cached.Pipeline;
    }

    auto Pipeline = std::visit(
        [Name](const auto& Desc) -> RGPipelineRef {
            using RequestType = std::remove_cvref_t<decltype(Desc)>;
            if constexpr (std::same_as<RequestType, GraphicsPipelineRequest>)
                return StartGraphicsAsyncLocked(String(Name), Desc);
            else if constexpr (std::same_as<RequestType, ComputePipelineRequest>)
                return StartComputeAsyncLocked(String(Name), Desc);
            else if constexpr (std::same_as<RequestType, RayTracingPipelineRequest>)
                return StartRayTracingAsyncLocked(String(Name), Desc);
            else
                return std::monostate{};
        },
        Request);
    if (!std::holds_alternative<std::monostate>(Pipeline))
        m_Entries.push_back({.Request = Request, .Pipeline = Pipeline});
    return Pipeline;
}

} // namespace SoulEngine
