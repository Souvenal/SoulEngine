module;

// magic_enum::enum_flags_test is not exported by the v0.9.8 module.
#include <magic_enum/magic_enum_flags.hpp>

module RenderGraph.Builder;

import Core;
import RHI;
import RenderGraph.PipelineRegistry;
import RenderGraph.Runtime;
import RenderGraph.SyncPlan;
import RenderGraph.Types;
import std;

namespace SoulEngine {

RenderGraphBuilder::RenderGraphBuilder() noexcept = default;

RenderGraphBuilder::~RenderGraphBuilder() {
    // Return pooled transient textures immediately (RenderThread frame-end semantics). Graph-created
    // textures always come from the pool; imported resources are external and never touch the pool.
    auto& Pool = RenderGraph::Get().GetPool();
    for (auto& Resource : m_Resources) {
        if (auto* T = Resource.AsGraphTexture(); T && T->FromPool)
            Pool.Release(std::move(T->Resolved), T->Desc);
    }
}

[[nodiscard]] auto RenderGraphBuilder::CreateBuffer(StringView                 Name,
                                                    const RHIBufferDesc&       Desc,
                                                    std::span<const std::byte> InitialData) -> RGBuffer {
    if (m_Compiled) {
        LogError("RenderGraph: CreateBuffer('{}') called after Compile(); the graph is immutable "
                 "after Compile — rebuild it each frame",
                 Name);
        return {};
    }
    if (Desc.Usage == RHIBufferUsage::Unknown) {
        LogError("RenderGraph: buffer '{}': Usage must be declared at creation — what the resource "
                 "may be used for is the creator's call; views' roles are checked against it",
                 Name);
        return {};
    }
    if (Desc.SizeBytes == 0) {
        LogError("RenderGraph: buffer '{}': SizeBytes must be non-zero", Name);
        return {};
    }
    if (!InitialData.empty() && InitialData.size_bytes() != Desc.SizeBytes) {
        LogError("RenderGraph: buffer '{}': InitialData is {} bytes but SizeBytes is {}",
                 Name,
                 InitialData.size_bytes(),
                 Desc.SizeBytes);
        return {};
    }
    // Until the graph grows a cross-frame buffer pool, a graph buffer is an RHI-transient belt slice —
    // declared by the caller, checked here.
    if (Desc.Lifetime != RHILifetime::Transient) {
        LogError("RenderGraph: buffer '{}': Lifetime must be Transient (belt slice) — graph buffer pooling "
                 "does not exist yet",
                 Name);
        return {};
    }
    // The span may point at a temporary that dies before Compile; realize uploads this owned copy instead.
    std::vector<std::byte> Owned;
    if (!InitialData.empty())
        Owned.assign(InitialData.begin(), InitialData.end());
    m_Resources.emplace_back(String(Name), Desc, std::move(Owned));
    return {.Index = static_cast<uint32_t>(m_Resources.size() - 1)};
}

[[nodiscard]] auto RenderGraphBuilder::CreateTexture(StringView Name, const RHITextureDesc& Desc) -> RGTexture {
    if (m_Compiled) {
        LogError("RenderGraph: CreateTexture('{}') called after Compile(); the graph is immutable after "
                 "Compile — rebuild it each frame",
                 Name);
        return {};
    }
    if (Desc.Usage == RHITextureUsage::None) {
        LogError("RenderGraph: texture '{}': Usage must be declared at creation — what the resource "
                 "may be used for is the creator's call; views' roles are checked against it",
                 Name);
        return {};
    }
    if (Desc.Width == 0 || Desc.Height == 0 || Desc.Format == RHIFormat::Unknown) {
        LogError("RenderGraph: texture '{}' has an invalid descriptor", Name);
        return {};
    }
    m_Resources.emplace_back(String(Name), Desc);
    return {.Index = static_cast<Uint32>(m_Resources.size() - 1)};
}

[[nodiscard]] auto RenderGraphBuilder::Import(const RHIRef<RHITexture>& Target) -> RGTexture {
    if (m_Compiled) {
        LogError("RenderGraph: Import() called after Compile(); the graph is immutable after Compile — "
                 "rebuild it each frame");
        return {};
    }
    const auto Name = Target ? String(Target->GetName()) : Format("ImportedTarget#{}", m_Resources.size());
    m_Resources.emplace_back(Name, Target);
    return {.Index = static_cast<Uint32>(m_Resources.size() - 1)};
}

[[nodiscard]] auto RenderGraphBuilder::Import(const RHIRef<RHIBuffer>& Buffer) -> RGBuffer {
    if (m_Compiled) {
        LogError("RenderGraph: Import() called after Compile(); the graph is immutable after Compile — "
                 "rebuild it each frame");
        return {};
    }
    const auto Name = Buffer ? String(Buffer->GetName()) : Format("ImportedBuffer#{}", m_Resources.size());
    m_Resources.emplace_back(Name, Buffer);
    return {.Index = static_cast<Uint32>(m_Resources.size() - 1)};
}

[[nodiscard]] auto RenderGraphBuilder::Compile() -> std::expected<RHIPassGraph, ErrorMessage> {
    if (m_Compiled)
        return std::unexpected(
            ErrorMessage("RenderGraph: Compile() may only be called once per graph — rebuild it each frame"));
    m_Compiled = true;
    if (!m_PendingError.empty())
        return std::unexpected(ErrorMessage(std::move(m_PendingError)));

    const auto PassCount = static_cast<Uint32>(m_Passes.size());

    // Step 1: topological order over the last-writer dependencies (repeated lowest-ready-index scan keeps
    // the order deterministic: independent passes run in registration order). Dependencies always point
    // at earlier passes, but the leftover check is the graph's only structural validation — a leftover
    // pass means the chain is broken.
    std::vector<Uint32> Order;
    Order.reserve(PassCount);
    {
        std::vector<bool> Done(PassCount, false);
        for (Uint32 Added = 0; Added < PassCount; ++Added) {
            bool Progress = false;
            for (Uint32 I = 0; I < PassCount; ++I) {
                if (Done[I])
                    continue;
                const bool Ready = std::ranges::all_of(m_Passes[I].Dependencies, [&](Uint32 D) { return Done[D]; });
                if (!Ready)
                    continue;
                Done[I] = true;
                Order.push_back(I);
                Progress = true;
                break;
            }
            if (!Progress) {
                String Stuck;
                for (Uint32 I = 0; I < PassCount; ++I) {
                    if (!Done[I])
                        Stuck += (Stuck.empty() ? "" : ", ") + m_Passes[I].Name;
                }
                return std::unexpected(
                    ErrorMessage(Format("RenderGraph: dependency cycle detected among passes: {}", Stuck)));
            }
        }
    }

    // Side-effect predicate, shared by Step 2 and Step 3: the pass must not be pruned (NeverPrune), or
    // writes an imported resource (the write is visible outside the graph).
    const auto IsSideEffect = [&](Uint32 I) -> bool {
        const auto& Node = m_Passes[I];
        if (Node.NeverPrune)
            return true;
        const auto WritesImported = [&](const auto& Views) {
            return std::ranges::any_of(Views, [&](const auto& V) {
                return magic_enum::enum_flags_test(V.Access, RHIAccess::Write) &&
                       m_Resources[ViewResourceIndex(V)].IsImported;
            });
        };
        return WritesImported(Node.Buffers) || WritesImported(Node.Textures);
    };

    // Step 2: prune. Everything a side-effect pass transitively depends on is required; every other pass
    // is dead code for this frame.
    std::vector<std::vector<Uint32>> Dependents(PassCount);
    for (Uint32 I = 0; I < PassCount; ++I)
        for (const auto D : m_Passes[I].Dependencies)
            Dependents[D].push_back(I);

    std::vector<bool>   Required(PassCount, false);
    std::vector<Uint32> Stack;
    for (Uint32 I = 0; I < PassCount; ++I) {
        if (IsSideEffect(I)) {
            Required[I] = true;
            Stack.push_back(I);
        }
    }
    while (!Stack.empty()) {
        const auto J = Stack.back();
        Stack.pop_back();
        for (const auto D : m_Passes[J].Dependencies) {
            if (!Required[D]) {
                Required[D] = true;
                Stack.push_back(D);
            }
        }
    }

    // Step 3: pipeline prune. A pipeline pass whose async pipeline is not Ready yet is dropped, and every
    // required pass depending on it drops with it (its outputs never materialize). Dropping a side-effect
    // pass means the frame cannot produce its required output: return an empty list, not an error. Failed
    // pipelines are hard frame errors.
    std::vector<bool>          Pruned(PassCount, false);
    std::vector<RGPipelineRef> Pipelines(PassCount);
    for (Uint32 I = 0; I < PassCount; ++I) {
        const auto& Node = m_Passes[I];
        if (!Required[I] || Pruned[I] || std::holds_alternative<std::monostate>(Node.PipelineRequest))
            continue;

        Pipelines[I] = PipelineRegistry::Get().GetOrRequestPipeline(Node.PipelineRequest, Node.Name);
        auto Ready   = std::visit(
            [](const auto& Pipeline) -> std::expected<bool, ErrorMessage> {
                using Ref = std::remove_cvref_t<decltype(Pipeline)>;
                if constexpr (std::same_as<Ref, std::monostate>) {
                    return std::unexpected(ErrorMessage("Pipeline request returned an empty reference"));
                } else {
                    const auto State = Pipeline.GetState();
                    if (State == RHIRefState::Failed)
                        return std::unexpected(Pipeline.GetError().value_or(ErrorMessage("pipeline compile failed")));
                    return State == RHIRefState::Ready;
                }
            },
            Pipelines[I]);
        if (!Ready)
            return std::unexpected(
                Ready.error().Append(Format("RenderGraph: pipeline for pass '{}' failed to compile", Node.Name)));
        if (*Ready)
            continue;

        std::vector<Uint32> Drop{I};
        bool                DroppedSideEffect = false;
        for (std::size_t K = 0; K < Drop.size(); ++K) {
            const auto J = Drop[K];
            if (Pruned[J])
                continue;
            Pruned[J] = true;
            if (IsSideEffect(J))
                DroppedSideEffect = true;
            for (const auto Dep : Dependents[J]) {
                if (Required[Dep] && !Pruned[Dep])
                    Drop.push_back(Dep);
            }
        }
        if (DroppedSideEffect)
            return RHIPassGraph{};
    }

    // Step 4: realize the graph-created transients that surviving passes touch. Imported resources
    // already carry their RHI object; dead transients are never allocated. Creation usage is the caller's
    // explicit declaration; every surviving view's role is checked against it here — a pass touching a
    // resource in a way its creation did not allow is a hard frame error, not a validation-layer surprise.
    std::vector<bool> Live(m_Resources.size(), false);
    // Kind is statically typed per vector — no unwrapping. The creation usage a view is checked against
    // comes from the registered desc for graph-created resources and from the realized RHI object for
    // imported ones; an import whose ref is not Ready yet skips the check (the owner validated its own
    // creation, and the prologue reports the not-ready ref at emission).
    const auto CheckBufferUsage = [&](Uint32 I, const RGBufferViewDeclaration& V) -> std::expected<void, ErrorMessage> {
        auto&       Resource = m_Resources[V.Buffer.Index];
        const auto* Prop     = std::get_if<RGBufferProp>(&Resource.Prop);
        if (!Prop)
            return std::unexpected(ErrorMessage(
                Format("RenderGraph: pass '{}' views a buffer handle over a texture entry", m_Passes[I].Name)));
        RHIBufferUsage Allowed = RHIBufferUsage::Unknown;
        Uint64         Size    = 0;
        if (Resource.IsImported) {
            const auto* Resolved = Prop->Resolved.TryGet();
            if (!Resolved)
                return {};
            Allowed = Resolved->GetUsage();
            Size    = Resolved->GetSize();
        } else {
            Live[V.Buffer.Index] = true;
            Allowed              = Prop->Desc.Usage;
            Size                 = Prop->Desc.SizeBytes;
        }
        if (V.Offset >= Size || V.Range == 0 || (V.Range != kRHIWholeBuffer && V.Range > Size - V.Offset))
            return std::unexpected(ErrorMessage(Format(
                "RenderGraph: pass '{}' views an invalid range of buffer '{}'", m_Passes[I].Name, Resource.Name)));
        if ((static_cast<Uint32>(V.Usage) & ~static_cast<Uint32>(Allowed)) != 0)
            return std::unexpected(
                ErrorMessage(Format("RenderGraph: pass '{}' touches buffer '{}' in a way its creation usage does "
                                    "not allow — declare the usage union at creation",
                                    m_Passes[I].Name,
                                    Resource.Name)));
        return {};
    };
    const auto CheckTextureUsage = [&](Uint32                          I,
                                       const RGTextureViewDeclaration& V) -> std::expected<void, ErrorMessage> {
        auto&       Resource = m_Resources[V.Texture.Index];
        const auto* Prop     = std::get_if<RGTextureProp>(&Resource.Prop);
        if (!Prop)
            return std::unexpected(ErrorMessage(
                Format("RenderGraph: pass '{}' views a texture handle over a buffer entry", m_Passes[I].Name)));
        RHITextureUsage Allowed = RHITextureUsage::None;
        if (Resource.IsImported) {
            const auto* Resolved = Prop->Resolved.TryGet();
            if (!Resolved)
                return {};
            Allowed = Resolved->GetUsage();
        } else {
            Live[V.Texture.Index] = true;
            Allowed               = Prop->Desc.Usage;
        }
        if ((static_cast<Uint32>(V.Usage) & ~static_cast<Uint32>(Allowed)) != 0)
            return std::unexpected(
                ErrorMessage(Format("RenderGraph: pass '{}' touches texture '{}' in a way its creation usage does "
                                    "not allow — declare the usage union at creation",
                                    m_Passes[I].Name,
                                    Resource.Name)));
        return {};
    };
    for (Uint32 I = 0; I < PassCount; ++I) {
        if (!Required[I] || Pruned[I])
            continue;
        for (const auto& V : m_Passes[I].Buffers)
            if (auto R = CheckBufferUsage(I, V); !R)
                return std::unexpected(std::move(R.error()));
        for (const auto& V : m_Passes[I].Textures)
            if (auto R = CheckTextureUsage(I, V); !R)
                return std::unexpected(std::move(R.error()));
    }
    // Live is set only for graph-created resources, so any live entry needs realization.
    const bool NeedsDevice = std::ranges::any_of(Live, std::identity{});
    if (NeedsDevice) {
        // The device is touched only when a live transient exists: a graph of imported-only resources
        // never needs one. Transient textures come from the cross-frame pool; the device is hit only on a
        // pool miss.
        auto& Device = RHIRenderDevice::Get();
        auto& Pool   = RenderGraph::Get().GetPool();
        for (std::size_t R = 0; R < m_Resources.size(); ++R) {
            auto& Resource = m_Resources[R];
            if (!Live[R])
                continue;
            if (auto* T = Resource.AsGraphTexture()) {
                // The registered desc flows through verbatim — usage included (declared at creation).
                auto Desc        = T->Desc;
                Desc.MemoryUsage = RHIMemoryUsage::GpuOnly;
                auto Created     = Pool.Acquire(Resource.Name, Desc);
                if (!Created)
                    return std::unexpected(Created.error().Append(
                        Format("RenderGraph: failed to realize transient texture '{}'", Resource.Name)));
                T->Resolved = std::move(*Created);
                T->FromPool = true;
            } else if (auto* B = Resource.AsGraphBuffer()) {
                auto Desc        = B->Desc;
                // The graph owns placement: transient buffers are belt slices, hence CpuToGpu by
                // construction.
                Desc.MemoryUsage = RHIMemoryUsage::CpuToGpu;
                const auto ResolveAndUpload =
                    [&](const RHIRef<RHIBuffer>& Created) -> std::expected<void, ErrorMessage> {
                    B->Resolved = Created;
                    // InitialData rides the upload path: the transient slice materializes in the creation
                    // task and the upload task (same frame, FIFO) writes it.
                    if (B->OwnedInitialData.empty())
                        return {};
                    return Device.UploadBuffer(Created, B->OwnedInitialData)
                        .transform_error([&](const ErrorMessage& Error) {
                            return Error.Append(
                                Format("RenderGraph: failed to upload transient buffer '{}'", Resource.Name));
                        });
                };
                auto Ready = Device.CreateBuffer(Resource.Name, Desc)
                                 .transform_error([&](const ErrorMessage& Error) {
                                     return Error.Append(
                                         Format("RenderGraph: failed to realize transient buffer '{}'", Resource.Name));
                                 })
                                 .and_then(ResolveAndUpload);
                if (!Ready)
                    return std::unexpected(std::move(Ready.error()));
            }
        }
    }

    // Step 5: record the surviving passes against the realized table and remap their dependencies.
    RHIPassGraph        Result{};
    std::vector<Uint32> CompiledIndices(PassCount, kRGInvalidIndex);
    for (const auto Index : Order) {
        if (!Required[Index] || Pruned[Index])
            continue;
        auto& Node    = m_Passes[Index];
        auto  Payload = Node.CompilePayload(std::move(Pipelines[Index]));
        if (!Payload)
            return std::unexpected(
                Payload.error().Append(Format("RenderGraph: pass '{}' recording failed", Node.Name)));

        const auto CompiledIndex = static_cast<Uint32>(Result.Nodes.size());
        CompiledIndices[Index]   = CompiledIndex;
        auto& Compiled           = Result.Nodes.emplace_back(RHIPassNode{
            .Name     = std::move(Node.Name),
            .Prologue = BuildPassPrologue(Node, m_Resources),
            .Payload  = std::move(*Payload),
        });

        auto& Predecessors = Compiled.Predecessors;
        Predecessors.reserve(Node.Dependencies.size());
        for (const auto Dependency : Node.Dependencies)
            Predecessors.push_back(CompiledIndices[Dependency]);
        std::ranges::sort(Predecessors);
        const auto Duplicates = std::ranges::unique(Predecessors);
        Predecessors.erase(Duplicates.begin(), Duplicates.end());
    }
    return Result;
}

} // namespace SoulEngine
