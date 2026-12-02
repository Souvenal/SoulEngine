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

/// @brief Compile on a worker, then queue native creation and publish failures through the pending reference.
template <typename TPipeline,
          typename TNativeDesc,
          typename TRequest,
          typename TCompile,
          typename TCreate,
          typename TAddContext>
[[nodiscard]] auto StartPipelineAsync(
    String Name, TRequest Desc, StringView Kind, TCompile Compile, TCreate Create, TAddContext AddContext)
    -> RHIRef<TPipeline> {
    auto PipelineRef = RHIRef<TPipeline>::Create();

    // The background closure owns the descriptor through shader compilation.

    auto Enqueued = TaskGraph::Get().EnqueueBackground(
        [Desc = std::move(Desc), Name = std::move(Name), PipelineRef, Kind, Compile, Create, AddContext]() mutable {
            Desc.Shader.IncludeDirs.push_back(EnginePaths::Get().EngineShadersDirPath());
            const auto QueueNative = [&](auto&& Program) -> std::expected<void, ErrorMessage> {
                auto NativeDesc = TNativeDesc{
                    .Program = std::move(Program),
                    .State   = std::move(Desc.State),
                };
                return TaskGraph::Get().EnqueueTask(
                    ThreadQueue::RHI,
                    [PipelineRef, Name = std::move(Name), NativeDesc = std::move(NativeDesc), Create]() mutable {
                        PublishPipelineOnRhiThread(
                            PipelineRef,
                            std::move(Name),
                            std::move(NativeDesc),
                            [Create](const String&      PipelineName,
                                     const TNativeDesc& DescArg) -> std::expected<RHIRef<TPipeline>, ErrorMessage> {
                                return std::invoke(Create, RHIRenderDevice::Get(), PipelineName, DescArg);
                            });
                    });
            };
            auto Program =
                std::invoke(Compile, ShaderCompiler::Get(), Desc.Shader)
                    .transform_error([&](const ErrorMessage& Error) { return AddContext(Error, Desc.Shader); });
            const bool Compiled = Program.has_value();
            if (auto Queued = std::move(Program).and_then(QueueNative); !Queued) {
                if (!Compiled)
                    LogError("Failed to prepare {} pipeline: {}", Kind, Queued.error().ToString());
                PipelineRef.MarkFailed(std::move(Queued.error()));
            }
        });
    if (!Enqueued)
        PipelineRef.MarkFailed(std::move(Enqueued.error()));
    return PipelineRef;
}

/// Async create (moved from ResourcePipeline; logic equivalent).
[[nodiscard]] auto StartGraphicsAsyncLocked(String Name, GraphicsPipelineRequest Desc) -> RHIRef<RHIGraphicsPipeline> {
    return StartPipelineAsync<RHIGraphicsPipeline, RHIGraphicsPipelineDesc>(
        std::move(Name),
        std::move(Desc),
        "graphics",
        &ShaderCompiler::CompileGraphics,
        &RHIRenderDevice::CreateGraphicsPipeline,
        [](const ErrorMessage& Error, const GraphicsCompileDesc& Shader) -> ErrorMessage {
            return Error.Append(Format("Graphics pipeline shaders '{}'/'{}' + '{}'/'{}'",
                                       Shader.Vertex.SourcePath.string(),
                                       Shader.Vertex.EntryPoint,
                                       Shader.Fragment.SourcePath.string(),
                                       Shader.Fragment.EntryPoint));
        });
}

[[nodiscard]] auto StartComputeAsyncLocked(String Name, ComputePipelineRequest Desc) -> RHIRef<RHIComputePipeline> {
    return StartPipelineAsync<RHIComputePipeline, RHIComputePipelineDesc>(
        std::move(Name),
        std::move(Desc),
        "compute",
        &ShaderCompiler::CompileCompute,
        &RHIRenderDevice::CreateComputePipeline,
        [](const ErrorMessage& Error, const ComputeCompileDesc& Shader) -> ErrorMessage {
            return Error.Append(Format(
                "Compute pipeline shader '{}'/'{}'", Shader.Compute.SourcePath.string(), Shader.Compute.EntryPoint));
        });
}

/// Async create (logic moved from the retired Resource:Pipeline workflow).
[[nodiscard]] auto StartRayTracingAsyncLocked(String Name, RayTracingPipelineRequest Desc)
    -> RHIRef<RHIRayTracingPipeline> {
    return StartPipelineAsync<RHIRayTracingPipeline, RHIRayTracingPipelineDesc>(
        std::move(Name),
        std::move(Desc),
        "ray-tracing",
        &ShaderCompiler::CompileRayTracing,
        &RHIRenderDevice::CreateRayTracingPipeline,
        [](const ErrorMessage& Error, const RayTracingCompileDesc& Shader) -> ErrorMessage {
            return Error.Append(Format("Ray-tracing pipeline shader '{}'", Shader.RayGeneration.SourcePath.string()));
        });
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
