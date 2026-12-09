/// @file   RenderGraph.cpp
/// @brief  gtest coverage for the RenderGraph Parameter-API orchestration:
///         last-writer ordering, side-effect pruning, pipeline pruning,
///         transient realization, and the single-call Compile contract.
///
/// Each mock declares its category and its resource accesses through the view fields of its Parameter.
/// Transfer command lists let the mocks exercise graph orchestration without a pipeline.

#include <entt/entt.hpp>
#include <gtest/gtest.h>
#include <magic_enum/magic_enum_flags.hpp>

import RenderGraph;
import RenderGraph.PipelineRegistry;
import RenderGraph.SyncPlan;
import RHI;
import TaskGraph;
import WindowSystem;
import std;
import Core;

using namespace SoulEngine;

// Test device
// Inherits the base RHIRenderDevice defaults (every other method logs "not implemented" and fails) except the
// three transient-create calls the graph's realize step makes — those succeed with an empty RHIRef, so
// Compile can walk a graph full of transients without a GPU. Each call is counted so tests can assert what
// was and was not realized.

class MockRenderDevice final : public RHIRenderDevice {
  public:
    Uint32 CreatedComputePipelines = 0;

    Uint32                 CreatedTargets         = 0;
    Uint32                 CreatedStorageBuffers  = 0;
    Uint32                 CreatedConstantBuffers = 0;
    /// Usage bits of the last realized render target — lets tests assert the graph's derived usage.
    RHITextureUsage        LastTargetUsage        = RHITextureUsage::None;
    /// @brief Bytes the last transient upload carried.
    ///
    /// Lets tests assert what realize actually forwarded to the RHI.
    std::vector<std::byte> LastUpload             = {};

    [[nodiscard]] auto Initialize(IWindowSystem*) -> std::expected<void, ErrorMessage> override {
        return {};
    }
    [[nodiscard]] auto CreateTexture(StringView, const RHITextureDesc& Desc)
        -> std::expected<RHIRef<RHITexture>, ErrorMessage> override {
        ++CreatedTargets;
        LastTargetUsage = Desc.Usage;
        return RHIRef<RHITexture>{};
    }
    [[nodiscard]] auto CreateBuffer(StringView, const RHIBufferDesc& Desc)
        -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> override {
        if (Desc.Usage == RHIBufferUsage::Constant) {
            ++CreatedConstantBuffers;
        } else {
            ++CreatedStorageBuffers;
        }
        return RHIRef<RHIBuffer>{};
    }
    [[nodiscard]] auto UploadBuffer(RHIRef<RHIBuffer>, std::span<const std::byte> Data)
        -> std::expected<void, ErrorMessage> override {
        LastUpload.assign(Data.begin(), Data.end());
        return {};
    }
    [[nodiscard]] auto CreateComputePipeline(StringView Name, const RHIComputePipelineDesc& Desc)
        -> std::expected<RHIRef<RHIComputePipeline>, ErrorMessage> override {
        ++CreatedComputePipelines;
        return RHIRenderDevice::CreateComputePipeline(Name, Desc);
    }
};

/// @brief Minimal window system: satisfies the non-null check in RHIRenderDevice::Create.
///
/// The mock device never touches it.
class MockWindowSystem final : public IWindowSystem {
  public:
    [[nodiscard]] auto GetType() const -> WindowSystemType override {
        return WindowSystemType::Unknown;
    }
    [[nodiscard]] auto IsValid() const -> bool override {
        return true;
    }
    [[nodiscard]] auto Tick() -> bool override {
        return true;
    }
    [[nodiscard]] auto GetEventDispatcher() -> entt::dispatcher& override {
        return m_Dispatcher;
    }
    [[nodiscard]] auto GetFramebufferExtent() const -> FramebufferExtent override {
        return {};
    }
    auto SetCursorMode(CursorMode) -> void override {}

  private:
    entt::dispatcher m_Dispatcher{};
};

/// @brief Registers the mock backend and creates it through the normal Create()/factory path before main()
/// runs.
///
/// Every test in this binary sees the mock device through RHIRenderDevice::Get(). The device is intentionally
/// leaked: at static-destruction time the logger and allocators may already be gone, and the OS reclaims the
/// memory either way.
struct DeviceInjector {
    DeviceInjector() {
        RHIBackendFactory::Get().Register<MockRenderDevice>("Test");
        static auto Window = MockWindowSystem{};
        const auto  Result = RHIRenderDevice::Create("Test", &Window);
        (void)Result;
    }
    [[nodiscard]] static auto Get() -> MockRenderDevice& {
        return static_cast<MockRenderDevice&>(RHIRenderDevice::Get());
    }
};
const auto G_InjectDevice = DeviceInjector{};

// Mock passes
// Selected mocks count recordings. Tests inspect surviving nodes and resource realization after Compile.

struct WriteColorPass {
    static constexpr StringView  Name     = "WriteColor";
    static constexpr RHIPassType Type     = RHIPassType::Transfer;
    static inline Uint32         Recorded = 0;

    struct Parameter {
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> Output;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        ++Recorded;
        return RHITransferCommandList{};
    }
};

struct ReadColorPass {
    static constexpr StringView  Name = "ReadColor";
    static constexpr RHIPassType Type = RHIPassType::Transfer;

    struct Parameter {
        RGTextureView<RHITextureUsage::Sampled, RHIAccess::Read> Input;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

struct WriteStoragePass {
    static constexpr StringView  Name = "WriteStorage";
    static constexpr RHIPassType Type = RHIPassType::Transfer;

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Write> Output;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

struct ReadStoragePass {
    static constexpr StringView  Name = "ReadStorage";
    static constexpr RHIPassType Type = RHIPassType::Transfer;

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read> Input;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

/// NeverPrune variant: pruning must keep this pass even with no downstream consumers.
struct KeepReadStoragePass {
    static constexpr StringView  Name       = "KeepReadStorage";
    static constexpr RHIPassType Type       = RHIPassType::Transfer;
    static constexpr bool        NeverPrune = true;

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read> Input;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

/// @brief Mock pass mixing views and passthrough CPU scalars.
///
/// The aggregate walk must declare access for the views only and leave the scalars untouched.
struct FilterPass {
    static constexpr StringView  Name     = "Filter";
    static constexpr RHIPassType Type     = RHIPassType::Transfer;
    static inline Uint32         Recorded = 0;
    static inline Uint32         LastTag  = 0;

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>  Input;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Write> Output;
        Uint32                                                  Tag   = 0;
        Float32                                                 Scale = 1.0f;
    };

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHITransferCommandList, ErrorMessage> {
        ++Recorded;
        LastTag = Params.Tag;
        return RHITransferCommandList{};
    }
};

struct KeepFilterPass {
    static constexpr StringView  Name       = "KeepFilter";
    static constexpr RHIPassType Type       = RHIPassType::Transfer;
    static constexpr bool        NeverPrune = true;

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>  Input;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Write> Output;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

struct ReadConstantPass {
    static constexpr StringView  Name       = "ReadConstant";
    static constexpr RHIPassType Type       = RHIPassType::Transfer;
    static constexpr bool        NeverPrune = true;

    struct Parameter {
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read> Input;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

struct CopyPass {
    static constexpr StringView  Name = "Copy";
    static constexpr RHIPassType Type = RHIPassType::Transfer;

    struct Parameter {
        RGTextureView<RHITextureUsage::TransferSrc, RHIAccess::Read> Source;
        RGBufferView<RHIBufferUsage::TransferDst, RHIAccess::Write>  Target;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

/// @brief Mock pass mixing a storage read with an imported color write.
///
/// The imported write is the side effect that anchors its producer chain.
struct BridgePass {
    static constexpr StringView  Name = "Bridge";
    static constexpr RHIPassType Type = RHIPassType::Transfer;

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         Input;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> Output;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

/// Depth-attachment writer mock: contributes DepthStencil to the texture's derived usage.
struct WriteDepthPass {
    static constexpr StringView  Name = "WriteDepth";
    static constexpr RHIPassType Type = RHIPassType::Transfer;

    struct Parameter {
        RGTextureView<RHITextureUsage::DepthStencil, RHIAccess::Write> Depth;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

/// Storage-image writer mock: contributes Storage to the texture's derived usage while it survives pruning.
struct WriteStorageTexturePass {
    static constexpr StringView  Name = "WriteStorageTexture";
    static constexpr RHIPassType Type = RHIPassType::Transfer;

    struct Parameter {
        RGTextureView<RHITextureUsage::Storage, RHIAccess::Write> Output;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

/// NeverPrune storage reader used as the frame anchor in ordering tests.
struct AnchorPass {
    static constexpr StringView  Name       = "Anchor";
    static constexpr RHIPassType Type       = RHIPassType::Transfer;
    static constexpr bool        NeverPrune = true;

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read> Input;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

auto ResetMockCounters() -> void {
    WriteColorPass::Recorded                     = 0;
    FilterPass::Recorded                         = 0;
    DeviceInjector::Get().CreatedTargets         = 0;
    DeviceInjector::Get().CreatedStorageBuffers  = 0;
    DeviceInjector::Get().CreatedConstantBuffers = 0;
    DeviceInjector::Get().LastUpload.clear();
    // Cross-frame pool state must not leak between tests.
    RenderGraph::Get().GetPool().Clear();
}

/// Pass names in compiled order — the observable result of ordering + pruning.
[[nodiscard]] auto PassNames(const RHIPassGraph& List) -> std::vector<StringView> {
    std::vector<StringView> Names;
    Names.reserve(List.Nodes.size());
    for (const auto& Node : List.Nodes)
        Names.push_back(Node.Name);
    return Names;
}

[[nodiscard]] auto MakeStorage(RenderGraphBuilder& Graph, StringView Name, Uint64 SizeBytes = 16) -> RGBuffer {
    return Graph.CreateBuffer(
        Name,
        RHIBufferDesc{.SizeBytes = SizeBytes, .Usage = RHIBufferUsage::Storage, .Lifetime = RHILifetime::Transient});
}

TEST(RenderGraphPipelineRegistry, ShaderCompileFailurePreservesContextWithoutNativeCreation) {
    auto& Tasks    = TaskGraph::Get();
    auto& Registry = PipelineRegistry::Get();
    Registry.Init();
    Tasks.Init(1);

    const auto  Before   = DeviceInjector::Get().CreatedComputePipelines;
    const auto  Ref      = Registry.GetOrRequestPipeline(ComputePipelineRequest{}, "InvalidCompute");
    const auto& Pipeline = std::get<RHIRef<RHIComputePipeline>>(Ref);

    // One worker drains the compile request before the marker in the same queue.
    const auto Marker          = std::make_shared<std::promise<void>>();
    auto       Completed       = Marker->get_future();
    const auto Enqueued        = Tasks.EnqueueBackground([Marker]() -> void { Marker->set_value(); });
    const bool CompileFinished = Enqueued && Completed.wait_for(std::chrono::seconds{5}) == std::future_status::ready;
    if (CompileFinished)
        Tasks.DrainTasks(ThreadQueue::RHI);
    Tasks.Shutdown();
    Registry.Clear();

    ASSERT_TRUE(CompileFinished);
    EXPECT_EQ(DeviceInjector::Get().CreatedComputePipelines, Before);
    EXPECT_EQ(Pipeline.GetState(), RHIRefState::Failed);
    const auto Error = Pipeline.GetError();
    ASSERT_TRUE(Error);
    const auto Message = Error->ToString();
    EXPECT_TRUE(Message.starts_with("Compute pipeline shader"));
    EXPECT_TRUE(Message.contains("Compute shader compile requires a non-empty entry point"));
}

// Ordering

TEST(RenderGraphOrder, IndependentPassesKeepRegistrationOrder) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         X = MakeStorage(Graph, "X");
    const auto         Y = MakeStorage(Graph, "Y");
    Graph.AddPass<WriteStoragePass>({.Output = X});
    Graph.AddPass<WriteStoragePass>({.Output = Y});
    // A NeverPrune reader anchors both producers in the frame.
    Graph.AddPass<KeepFilterPass>({.Input = X, .Output = Y});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(PassNames(*List), (std::vector<StringView>{"WriteStorage", "WriteStorage", "KeepFilter"}));
}

TEST(RenderGraphOrder, ReaderOrdersAfterLastWriterOnly) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         X = MakeStorage(Graph, "X");
    const auto         Y = MakeStorage(Graph, "Y");
    Graph.AddPass<WriteStoragePass>({.Output = X}); // X writer
    Graph.AddPass<FilterPass>({.Input  = X,         // reads X, writes Y
                               .Output = Y});
    Graph.AddPass<KeepFilterPass>({.Input  = Y, // depends on Filter only
                                   .Output = X});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(PassNames(*List), (std::vector<StringView>{"WriteStorage", "Filter", "KeepFilter"}));
}

TEST(RenderGraphOrder, MultipleWritersChainInRegistrationOrder) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         X = MakeStorage(Graph, "X");
    Graph.AddPass<WriteStoragePass>({.Output = X});
    Graph.AddPass<FilterPass>({.Input = X, .Output = X});
    Graph.AddPass<KeepReadStoragePass>({.Input = X});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(PassNames(*List), (std::vector<StringView>{"WriteStorage", "Filter", "KeepReadStorage"}));
}
// Pruning

TEST(RenderGraphPrune, DeadProducerIsNeverRealized) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         Dead = MakeStorage(Graph, "Dead");
    const auto         Live = MakeStorage(Graph, "Live");
    Graph.AddPass<WriteStoragePass>({.Output = Dead}); // nobody reads Dead
    Graph.AddPass<KeepReadStoragePass>({.Input = Live});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(PassNames(*List), (std::vector<StringView>{"KeepReadStorage"}));
    // Dead's producer is pruned: only Live is realized.
    EXPECT_EQ(DeviceInjector::Get().CreatedStorageBuffers, 1u);
}

TEST(RenderGraphPrune, PruneIsTransitiveOverTheDependencyChain) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         X = MakeStorage(Graph, "X");
    const auto         Y = MakeStorage(Graph, "Y");
    Graph.AddPass<WriteStoragePass>({.Output = X});
    Graph.AddPass<FilterPass>({.Input = X, .Output = Y});
    Graph.AddPass<ReadStoragePass>({.Input = Y}); // no side effect
    // Independent side-effect pass keeps the frame non-empty.
    const auto Imported = Graph.Import(RHIRef<RHITexture>{});
    Graph.AddPass<WriteColorPass>({.Output = Imported});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(PassNames(*List), (std::vector<StringView>{"WriteColor"}));
    // The whole pruned chain realizes nothing.
    EXPECT_EQ(DeviceInjector::Get().CreatedStorageBuffers, 0u);
}

TEST(RenderGraphPrune, ImportedWriteKeepsItsProducerChainAlive) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         X        = MakeStorage(Graph, "X");
    const auto         Imported = Graph.Import(RHIRef<RHITexture>{});
    const auto         Dead     = MakeStorage(Graph, "Dead");
    Graph.AddPass<WriteStoragePass>({.Output = Dead});
    Graph.AddPass<WriteStoragePass>({.Output = X});
    Graph.AddPass<FilterPass>({.Input = X, .Output = X});
    // Reads X and writes an imported target: the write is visible outside the graph, so the whole chain
    // survives.
    Graph.AddPass<BridgePass>({.Input = X, .Output = Imported});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(PassNames(*List), (std::vector<StringView>{"WriteStorage", "Filter", "Bridge"}));
    ASSERT_EQ(List->Nodes.size(), 3u);
    EXPECT_TRUE(List->Nodes[0].Predecessors.empty());
    EXPECT_EQ(List->Nodes[1].Predecessors, (std::vector<Uint32>{0}));
    EXPECT_EQ(List->Nodes[2].Predecessors, (std::vector<Uint32>{1}));
    EXPECT_EQ(DeviceInjector::Get().CreatedStorageBuffers, 1u);
}
TEST(RenderGraphOrdering, FrameKeepsEachViewGraphInOrderWithLocalNodeIndices) {
    ResetMockCounters();
    RenderGraphBuilder FirstView;
    RenderGraphBuilder SecondView;
    const auto         FirstScratch = MakeStorage(FirstView, "Scratch");
    FirstView.AddPass<WriteStoragePass>({.Output = FirstScratch});
    FirstView.AddPass<KeepReadStoragePass>({.Input = FirstScratch});
    const auto SecondScratch = MakeStorage(SecondView, "Scratch");
    SecondView.AddPass<WriteStoragePass>({.Output = SecondScratch});
    SecondView.AddPass<AnchorPass>({.Input = SecondScratch});

    auto First  = FirstView.Compile();
    auto Second = SecondView.Compile();
    ASSERT_TRUE(First);
    ASSERT_TRUE(Second);
    RenderResult Frame = {};
    Frame.PassGraphs.push_back(std::move(*First));
    Frame.PassGraphs.push_back(std::move(*Second));

    ASSERT_EQ(Frame.PassGraphs.size(), 2u);
    EXPECT_EQ(PassNames(Frame.PassGraphs[0]), (std::vector<StringView>{"WriteStorage", "KeepReadStorage"}));
    EXPECT_EQ(PassNames(Frame.PassGraphs[1]), (std::vector<StringView>{"WriteStorage", "Anchor"}));
    for (const auto& Graph : Frame.PassGraphs) {
        ASSERT_EQ(Graph.Nodes.size(), 2u);
        EXPECT_TRUE(Graph.Nodes[0].Predecessors.empty());
        EXPECT_EQ(Graph.Nodes[1].Predecessors, (std::vector<Uint32>{0}));
    }
}

/// @brief Generic non-prunable transfer pass used to anchor graph behavior tests.
struct NeverPruneTransferPass {
    static constexpr StringView  Name       = "NeverPruneTransfer";
    static constexpr RHIPassType Type       = RHIPassType::Transfer;
    static constexpr bool        NeverPrune = true;

    struct Parameter {
        RGTextureView<RHITextureUsage::TransferSrc, RHIAccess::Read> Source;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

// Generic transfer-pass anchoring

TEST(RenderGraphTransfer, NeverPruneSurvivesWithoutConsumers) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         Target = Graph.Import(RHIRef<RHITexture>{});
    Graph.AddPass<NeverPruneTransferPass>({.Source = Target});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    ASSERT_EQ(List->Nodes.size(), 1u);
    EXPECT_EQ(List->Nodes.front().Name, "NeverPruneTransfer");
}

TEST(RenderGraphTransfer, OrdersAfterTheSourceWriter) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto Target = Graph.CreateTexture("SceneColor",
                                            {.Width  = 8,
                                             .Height = 8,
                                             .Format = RHIFormat::B8G8R8A8_UNORM,
                                             .Usage  = RHITextureUsage::RenderTarget | RHITextureUsage::TransferSrc});
    Graph.AddPass<WriteColorPass>({.Output = Target});
    Graph.AddPass<NeverPruneTransferPass>({.Source = Target});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(PassNames(*List), (std::vector<StringView>{"WriteColor", "NeverPruneTransfer"}));
}

struct BlitToImportedTexturePass {
    static constexpr StringView  Name = "BlitToImportedTexture";
    static constexpr RHIPassType Type = RHIPassType::Transfer;

    struct Parameter {
        RGTextureView<RHITextureUsage::TransferSrc, RHIAccess::Read>  Source;
        RGTextureView<RHITextureUsage::TransferDst, RHIAccess::Write> Target;
    };

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHITransferCommandList, ErrorMessage> {
        RHITransferCommandList Commands;
        Commands.Blit(Params.Source.ResolvedView(), Params.Target.ResolvedView(), {.MaxX = 4, .MaxY = 4});
        return Commands;
    }
};

TEST(RenderGraphTransfer, BlitsToOneImportedTargetKeepTheirWriteOrder) {
    class MockTexture final : public RHITexture {
      public:
        MockTexture(String Name, RHITextureUsage Usage, Uint32 MipLevels = 1)
            : RHITexture(std::move(Name),
                         RHITextureDesc{.Width = 4, .Height = 4, .MipLevels = MipLevels, .Usage = Usage}) {}
    };

    auto Source = RHIRef<RHITexture>::Create();
    auto Target = RHIRef<RHITexture>::Create();
    ASSERT_TRUE(
        Source.Publish(std::make_unique<MockTexture>("Color", RHITextureUsage::TransferSrc, 2), RHIRefState::Ready));
    ASSERT_TRUE(
        Target.Publish(std::make_unique<MockTexture>("BackBuffer", RHITextureUsage::TransferDst), RHIRefState::Ready));

    RenderGraphBuilder                   Graph;
    const auto                           From = Graph.Import(Source);
    const auto                           To   = Graph.Import(Target);
    BlitToImportedTexturePass::Parameter Params{.Source = From, .Target = To};
    Params.Source.Range = {.BaseMipLevel = 1, .MipLevelCount = 1};
    Graph.AddPass<BlitToImportedTexturePass>(BlitToImportedTexturePass::Parameter{Params});
    for (Uint32 I = 0; I < 64; ++I)
        static_cast<void>(Graph.Import(Source));
    Graph.AddPass<BlitToImportedTexturePass>(std::move(Params));

    const auto Compiled = Graph.Compile();
    ASSERT_TRUE(Compiled);
    ASSERT_EQ(Compiled->Nodes.size(), 2u);
    EXPECT_TRUE(Compiled->Nodes.front().Predecessors.empty());
    EXPECT_EQ(Compiled->Nodes.back().Predecessors, (std::vector<Uint32>{0}));
    for (const auto& Node : Compiled->Nodes) {
        const auto& Commands = std::get<RHITransferPassPayload>(Node.Payload).Commands.GetCommands();
        ASSERT_EQ(Commands.size(), 1u);
        const auto* Blit = std::get_if<RHIBlitCmd>(&Commands.front());
        ASSERT_NE(Blit, nullptr);
        EXPECT_EQ(Blit->Source.Texture, Source);
        EXPECT_EQ(Blit->Source.Range.BaseMipLevel, 1u);
        EXPECT_EQ(Blit->Source.Range.MipLevelCount, 1u);
        EXPECT_EQ(Blit->Target.Texture, Target);
        const auto SourceTransition = std::ranges::find_if(
            Node.Prologue.Textures, [&](const RHITextureTransition& Entry) { return Entry.View.Texture == Source; });
        ASSERT_NE(SourceTransition, Node.Prologue.Textures.end());
        EXPECT_EQ(SourceTransition->View.Range.BaseMipLevel, 1u);
        EXPECT_EQ(SourceTransition->View.Range.MipLevelCount, 1u);
        const auto Transition = std::ranges::find_if(
            Node.Prologue.Textures, [&](const RHITextureTransition& Entry) { return Entry.View.Texture == Target; });
        ASSERT_NE(Transition, Node.Prologue.Textures.end());
        EXPECT_EQ(Transition->View.Usage, RHITextureUsage::TransferDst);
        EXPECT_EQ(Transition->View.Access, RHIAccess::Write);
        EXPECT_EQ(Transition->Stage, RHISyncStage::AllTransfer);
    }
}

TEST(RenderGraphTransfer, BlitCommandsKeepDestinationUnitsUntilBackendRecording) {
    const RHITextureView   Source{.Texture = RHIRef<RHITexture>::Create(), .Usage = RHITextureUsage::TransferSrc};
    const RHITextureView   Target{.Texture = RHIRef<RHITexture>::Create(), .Usage = RHITextureUsage::TransferDst};
    RHITransferCommandList Commands;
    Commands.Blit(Source, Target, {.MinX = 3, .MinY = 5, .MaxX = 14, .MaxY = 18});
    Commands.BlitNormalized(Source, Target, {.MinX = 0.5f, .MaxX = 1.0f, .MaxY = 0.75f});
    Commands.BlitNormalized(Source, Target);

    const auto Recorded = Commands.GetCommands();
    ASSERT_EQ(Recorded.size(), 3u);
    ASSERT_TRUE(std::holds_alternative<RHIBlitCmd>(Recorded[0]));
    const auto& Pixel = std::get<RHIBlitCmd>(Recorded[0]).Region;
    EXPECT_EQ(Pixel.MinX, 3u);
    EXPECT_EQ(Pixel.MinY, 5u);
    EXPECT_EQ(Pixel.MaxX, 14u);
    EXPECT_EQ(Pixel.MaxY, 18u);

    ASSERT_TRUE(std::holds_alternative<RHIBlitNormalizedCmd>(Recorded[1]));
    const auto& Normalized = std::get<RHIBlitNormalizedCmd>(Recorded[1]).Region;
    EXPECT_EQ(Normalized.MinX, 0.5f);
    EXPECT_EQ(Normalized.MaxY, 0.75f);

    ASSERT_TRUE(std::holds_alternative<RHIBlitNormalizedCmd>(Recorded[2]));
    const auto& Default = std::get<RHIBlitNormalizedCmd>(Recorded[2]).Region;
    EXPECT_EQ(Default.MinX, 0.0f);
    EXPECT_EQ(Default.MinY, 0.0f);
    EXPECT_EQ(Default.MaxX, 1.0f);
    EXPECT_EQ(Default.MaxY, 1.0f);
}

TEST(RenderGraphSync, ExplicitStageOverridesUsageAndUnspecifiedShaderStageUsesPassDefault) {
    std::vector<RGResourceEntry> Resources;
    Resources.emplace_back("Color", RHIRef<RHITexture>{});
    Resources.emplace_back("Storage", RHIRef<RHIBuffer>{});

    RGPassNode Node{.DefaultStage = RHISyncStage::AllGraphics};
    Node.Textures.push_back({.Texture = {.Index = 0},
                             .Usage   = RHITextureUsage::RenderTarget,
                             .Access  = RHIAccess::Write,
                             .Stage   = RHISyncStage::AllGraphics});
    Node.Buffers.push_back({.Buffer = {.Index = 1}, .Usage = RHIBufferUsage::Storage, .Access = RHIAccess::Read});

    const auto Prologue = BuildPassPrologue(Node, Resources);
    ASSERT_EQ(Prologue.Textures.size(), 1u);
    EXPECT_EQ(Prologue.Textures.front().Stage, RHISyncStage::AllGraphics);
    ASSERT_EQ(Prologue.Buffers.size(), 1u);
    EXPECT_EQ(Prologue.Buffers.front().Stage, RHISyncStage::AllGraphics);
}

// Creation usage
// Usage is declared at creation and flows to the device verbatim; every surviving view's role is checked
// against it at Compile.

TEST(RenderGraphCreationUsage, CreationUsageFlowsThroughVerbatim) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto Target = Graph.CreateTexture("SceneColor",
                                            {.Width  = 8,
                                             .Height = 8,
                                             .Format = RHIFormat::B8G8R8A8_UNORM,
                                             .Usage  = RHITextureUsage::RenderTarget | RHITextureUsage::TransferSrc});
    Graph.AddPass<WriteColorPass>({.Output = Target});
    Graph.AddPass<NeverPruneTransferPass>({.Source = Target});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    ASSERT_EQ(List->Nodes.size(), 2u);
    ASSERT_EQ(List->Nodes[0].Prologue.Textures.size(), 1u);
    EXPECT_EQ(List->Nodes[0].Prologue.Textures.front().Stage, RHISyncStage::ColorAttachmentOutput);
    ASSERT_EQ(List->Nodes[1].Prologue.Textures.size(), 1u);
    EXPECT_EQ(List->Nodes[1].Prologue.Textures.front().Stage, RHISyncStage::AllTransfer);
    ASSERT_EQ(DeviceInjector::Get().CreatedTargets, 1u);
    const auto Usage = DeviceInjector::Get().LastTargetUsage;
    EXPECT_TRUE(magic_enum::enum_flags_test(Usage, RHITextureUsage::RenderTarget));
    EXPECT_TRUE(magic_enum::enum_flags_test(Usage, RHITextureUsage::TransferSrc));
    EXPECT_FALSE(magic_enum::enum_flags_test(Usage, RHITextureUsage::Storage));
}

TEST(RenderGraphCreationUsage, SurvivingViewOutsideCreationUsageIsAFrameError) {
    // The transfer pass is NeverPrune, so its TransferSrc read always survives — and the texture was created
    // RenderTarget-only. Compile must say why.
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         Target = Graph.CreateTexture(
        "SceneColor",
        {.Width = 8, .Height = 8, .Format = RHIFormat::B8G8R8A8_UNORM, .Usage = RHITextureUsage::RenderTarget});
    Graph.AddPass<WriteColorPass>({.Output = Target});
    Graph.AddPass<NeverPruneTransferPass>({.Source = Target});

    auto List = Graph.Compile();
    ASSERT_FALSE(List);
    EXPECT_NE(List.error().ToString().find("creation usage"), String::npos);
}

TEST(RenderGraphCreationUsage, PrunedPassEscapesTheUsageCheck) {
    // A dead pass may declare a role the creation usage does not cover: it never runs, so its declaration is
    // not checked.
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto Target = Graph.CreateTexture("SceneColor",
                                            {.Width  = 8,
                                             .Height = 8,
                                             .Format = RHIFormat::B8G8R8A8_UNORM,
                                             .Usage  = RHITextureUsage::RenderTarget | RHITextureUsage::TransferSrc});
    Graph.AddPass<WriteColorPass>({.Output = Target});
    // No side effect and nothing required depends on it: this sampled read is dead code; Sampled is outside
    // the creation usage but unchecked.
    Graph.AddPass<ReadColorPass>({.Input = Target});
    Graph.AddPass<NeverPruneTransferPass>({.Source = Target});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    ASSERT_EQ(DeviceInjector::Get().CreatedTargets, 1u);
    const auto Usage = DeviceInjector::Get().LastTargetUsage;
    EXPECT_FALSE(magic_enum::enum_flags_test(Usage, RHITextureUsage::Sampled));
}
// Render-target pool

TEST(RenderGraphPool, ReusesAcrossBuilderLifetimes) {
    ResetMockCounters();
    const auto MakeFrame = [] {
        RenderGraphBuilder Graph;
        const auto         Target =
            Graph.CreateTexture("SceneColor",
                                {.Width  = 8,
                                 .Height = 8,
                                 .Format = RHIFormat::B8G8R8A8_UNORM,
                                 .Usage  = RHITextureUsage::RenderTarget | RHITextureUsage::TransferSrc});
        Graph.AddPass<WriteColorPass>({.Output = Target});
        Graph.AddPass<NeverPruneTransferPass>({.Source = Target});
        auto List = Graph.Compile();
        EXPECT_TRUE(List);
        // Builder dies here: pooled refs return immediately (no GPU gate).
    };
    MakeFrame();
    MakeFrame();
    // Second frame's identical desc must hit the pool: no new creation.
    EXPECT_EQ(DeviceInjector::Get().CreatedTargets, 1u);
}

TEST(RenderGraphPool, KeyDistinguishesCreationUsage) {
    ResetMockCounters();
    const auto MakeFrame = [](bool Storage) {
        RenderGraphBuilder Graph;
        const auto         Target =
            Graph.CreateTexture("Shared",
                                {.Width  = 8,
                                 .Height = 8,
                                 .Format = RHIFormat::B8G8R8A8_UNORM,
                                 .Usage  = (Storage ? RHITextureUsage::Storage : RHITextureUsage::RenderTarget) |
                                           RHITextureUsage::TransferSrc});
        if (Storage)
            Graph.AddPass<WriteStorageTexturePass>({.Output = Target});
        else
            Graph.AddPass<WriteColorPass>({.Output = Target});
        Graph.AddPass<NeverPruneTransferPass>({.Source = Target});
        auto List = Graph.Compile();
        EXPECT_TRUE(List);
    };
    MakeFrame(false); // RenderTarget | TransferSrc
    MakeFrame(true);  // Storage | TransferSrc — different bucket
    EXPECT_EQ(DeviceInjector::Get().CreatedTargets, 2u);
}

TEST(RenderGraphPool, TickEvictsIdleEntries) {
    ResetMockCounters();
    {
        RenderGraphBuilder Graph;
        const auto         Target =
            Graph.CreateTexture("SceneColor",
                                {.Width  = 8,
                                 .Height = 8,
                                 .Format = RHIFormat::B8G8R8A8_UNORM,
                                 .Usage  = RHITextureUsage::RenderTarget | RHITextureUsage::TransferSrc});
        Graph.AddPass<WriteColorPass>({.Output = Target});
        Graph.AddPass<NeverPruneTransferPass>({.Source = Target});
        auto List = Graph.Compile();
        ASSERT_TRUE(List);
    }
    ASSERT_EQ(RenderGraph::Get().GetPool().GetFreeEntryCount(), 1u);
    // kRGEvictIdleFrames is module-internal (RenderGraph:TexturePool is not re-exported); this mirror must
    // match RGTexturePool.cppm.
    constexpr Uint32 EvictIdleFrames = 10;
    for (Uint32 I = 0; I < EvictIdleFrames; ++I)
        RenderGraph::Get().Tick();
    EXPECT_EQ(RenderGraph::Get().GetPool().GetFreeEntryCount(), 0u);
    // After eviction the same desc is a miss again.
    {
        RenderGraphBuilder Graph;
        const auto         Target =
            Graph.CreateTexture("SceneColor",
                                {.Width  = 8,
                                 .Height = 8,
                                 .Format = RHIFormat::B8G8R8A8_UNORM,
                                 .Usage  = RHITextureUsage::RenderTarget | RHITextureUsage::TransferSrc});
        Graph.AddPass<WriteColorPass>({.Output = Target});
        Graph.AddPass<NeverPruneTransferPass>({.Source = Target});
        auto List = Graph.Compile();
        ASSERT_TRUE(List);
    }
    EXPECT_EQ(DeviceInjector::Get().CreatedTargets, 2u);
}

TEST(RenderGraphCreationUsage, DepthAttachmentCreationUsageFlowsThrough) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto Target = Graph.CreateTexture("Depth",
                                            {.Width  = 8,
                                             .Height = 8,
                                             .Format = RHIFormat::D32_SFLOAT,
                                             .Usage  = RHITextureUsage::DepthStencil | RHITextureUsage::TransferSrc});
    Graph.AddPass<WriteDepthPass>({.Depth = Target});
    // A depth write alone is dead code; the NeverPrune reader anchors it.
    Graph.AddPass<NeverPruneTransferPass>({.Source = Target});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    ASSERT_EQ(DeviceInjector::Get().CreatedTargets, 1u);
    const auto Usage = DeviceInjector::Get().LastTargetUsage;
    EXPECT_TRUE(magic_enum::enum_flags_test(Usage, RHITextureUsage::DepthStencil));
    EXPECT_FALSE(magic_enum::enum_flags_test(Usage, RHITextureUsage::RenderTarget));
}

TEST(RenderGraphCreationUsage, StorageImageCreationUsageFlowsThrough) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         Target = Graph.CreateTexture("RT/Output",
                                                    {.Width  = 8,
                                                     .Height = 8,
                                                     .Format = RHIFormat::B8G8R8A8_UNORM,
                                                     .Usage = RHITextureUsage::Storage | RHITextureUsage::TransferSrc});
    Graph.AddPass<WriteStorageTexturePass>({.Output = Target});
    Graph.AddPass<NeverPruneTransferPass>({.Source = Target});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    ASSERT_EQ(DeviceInjector::Get().CreatedTargets, 1u);
    const auto Usage = DeviceInjector::Get().LastTargetUsage;
    EXPECT_TRUE(magic_enum::enum_flags_test(Usage, RHITextureUsage::Storage));
    EXPECT_TRUE(magic_enum::enum_flags_test(Usage, RHITextureUsage::TransferSrc));
    EXPECT_FALSE(magic_enum::enum_flags_test(Usage, RHITextureUsage::RenderTarget));
}
// Realization

TEST(RenderGraphRealize, DeadTransientsAreNeverRealized) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         Dead = MakeStorage(Graph, "Dead");
    const auto         Live = MakeStorage(Graph, "Live");
    Graph.AddPass<WriteStoragePass>({.Output = Dead});
    Graph.AddPass<KeepReadStoragePass>({.Input = Live});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(DeviceInjector::Get().CreatedStorageBuffers, 1u);
}

TEST(RenderGraphRealize, TransientWithInitialDataIsReadableWithoutAWriter) {
    ResetMockCounters();
    RenderGraphBuilder                         Graph;
    static constexpr std::array<std::byte, 16> Payload{};
    const auto Buffer = Graph.CreateBuffer("UploadTable",
                                           RHIBufferDesc{.SizeBytes = Payload.size(),
                                                         .Usage     = RHIBufferUsage::Storage,
                                                         .Lifetime  = RHILifetime::Transient},
                                           std::span<const std::byte>{Payload});
    Graph.AddPass<KeepReadStoragePass>({.Input = Buffer});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(PassNames(*List), (std::vector<StringView>{"KeepReadStorage"}));
    EXPECT_EQ(DeviceInjector::Get().CreatedStorageBuffers, 1u);
}

TEST(RenderGraphRealize, TransientWithoutInitialDataIsAlsoReadableWithoutAWriter) {
    // No InitialData means undefined scratch contents; the graph does not police that — the reader simply
    // reads whatever the GPU left there.
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         Scratch = MakeStorage(Graph, "Scratch");
    Graph.AddPass<KeepReadStoragePass>({.Input = Scratch});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(DeviceInjector::Get().CreatedStorageBuffers, 1u);
}

TEST(RenderGraphRealize, ConstantBufferWithInitialDataRealizesOnce) {
    ResetMockCounters();
    RenderGraphBuilder                         Graph;
    static constexpr std::array<std::byte, 32> Payload{};
    const auto CB = Graph.CreateBuffer("FrameConstants",
                                       RHIBufferDesc{.SizeBytes = Payload.size(),
                                                     .Usage     = RHIBufferUsage::Constant,
                                                     .Lifetime  = RHILifetime::Transient},
                                       std::span<const std::byte>{Payload});
    Graph.AddPass<ReadConstantPass>({.Input = CB});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(DeviceInjector::Get().CreatedConstantBuffers, 1u);
}

TEST(RenderGraphRealize, InitialDataBytesOutliveTheirSourceSpan) {
    // The descriptor's InitialData may point at a temporary that dies before Compile; the graph copies the
    // bytes at registration, so realize still uploads the original content, never freed or reused memory.
    ResetMockCounters();
    RenderGraphBuilder Graph;
    {
        const std::vector<std::byte> Temporary(16, std::byte{0xAB});
        const auto                   Buffer = Graph.CreateBuffer("TemporaryInit",
                                                                 RHIBufferDesc{.SizeBytes = Temporary.size(),
                                                                               .Usage     = RHIBufferUsage::Storage,
                                                                               .Lifetime  = RHILifetime::Transient},
                                                                 std::span<const std::byte>{Temporary});
        Graph.AddPass<KeepReadStoragePass>({.Input = Buffer});
    }
    // Best-effort reuse of the freed block so a dangling span would read different bytes.
    const std::vector<std::byte> Reuse(64, std::byte{0x00});
    (void)Reuse;

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    const std::vector<std::byte> Expected(16, std::byte{0xAB});
    EXPECT_EQ(DeviceInjector::Get().LastUpload, Expected);
}

TEST(RenderGraphRealize, InitialDataSizeMismatchReturnsAnInvalidHandle) {
    ResetMockCounters();
    RenderGraphBuilder                        Graph;
    static constexpr std::array<std::byte, 8> Payload{};
    const auto                                Bad = Graph.CreateBuffer(
        "Bad",
        RHIBufferDesc{.SizeBytes = 16, .Usage = RHIBufferUsage::Storage, .Lifetime = RHILifetime::Transient},
        std::span<const std::byte>{Payload});
    EXPECT_FALSE(Bad.IsValid());
}
// Parameter walk

TEST(RenderGraphParameter, PassthroughFieldsSurviveTheAggregateWalkUntouched) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         X = MakeStorage(Graph, "X");
    const auto         Y = MakeStorage(Graph, "Y");
    Graph.AddPass<KeepFilterPass>({.Input = X, .Output = Y});
    Graph.AddPass<FilterPass>({.Input = Y, .Output = X, .Tag = 42, .Scale = 0.5f});
    // Anchor reads Filter's output, so the whole chain is required.
    Graph.AddPass<AnchorPass>({.Input = X});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(FilterPass::LastTag, 42u);
    EXPECT_EQ(FilterPass::Recorded, 1u);
}
// Transfer passes

TEST(RenderGraphTransfer, CopyPassBuildsWithoutAPipeline) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         EntityId = Graph.Import(RHIRef<RHITexture>{});
    const auto         Readback = Graph.Import(RHIRef<RHIBuffer>{});
    Graph.AddPass<WriteColorPass>({.Output = EntityId});
    Graph.AddPass<CopyPass>({.Source = EntityId, .Target = Readback});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(PassNames(*List), (std::vector<StringView>{"WriteColor", "Copy"}));
    EXPECT_TRUE(std::holds_alternative<RHITransferPassPayload>(List->Nodes.back().Payload));
}
// Compile contract

TEST(RenderGraphContract, CompileIsSingleUse) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         Imported = Graph.Import(RHIRef<RHITexture>{});
    Graph.AddPass<WriteColorPass>({.Output = Imported});

    auto First = Graph.Compile();
    ASSERT_TRUE(First);
    auto Second = Graph.Compile();
    ASSERT_FALSE(Second);
}

TEST(RenderGraphContract, InvalidHandleIsRejectedAtCompile) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    Graph.AddPass<KeepReadStoragePass>({.Input = {}});

    auto List = Graph.Compile();
    ASSERT_FALSE(List);
    EXPECT_NE(List.error().ToString().find("invalid resource handle"), String::npos);
}

TEST(RenderGraphContract, AddPassAfterCompileIsIgnored) {
    ResetMockCounters();
    RenderGraphBuilder Graph;
    const auto         Imported = Graph.Import(RHIRef<RHITexture>{});
    Graph.AddPass<WriteColorPass>({.Output = Imported});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_EQ(List->Nodes.size(), 1u);

    // A late AddPass logs and is ignored; the compiled list is untouched.
    Graph.AddPass<WriteColorPass>({.Output = Imported});
    EXPECT_EQ(WriteColorPass::Recorded, 1u);
}
