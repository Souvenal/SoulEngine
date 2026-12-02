/// @file   PipelineRegistry.cpp
/// @brief Tests on-demand pipeline builds, cache reuse, and RenderGraph pruning.
///
///         All tests are device-free: they never publish a native RHI
///         payload, so no RHIRenderDevice is required (empty RHIRef payloads
///         release through the null-object early return).

#include <gtest/gtest.h>

import RenderGraph;
import RenderGraph.PipelineRegistry;
import RHI;
import TaskGraph;
import std;
import Core;
import ShaderCompiler;

using namespace SoulEngine;

/// @brief Shared fixture: registry starts clean and the process-global TaskGraph is stopped before every
/// test.
///
/// Tests that need the lazy-start Pending recipe call TaskGraph::Get().Init(0) themselves. TearDown stops
/// TaskGraph and clears the registry so no Pending/Failed payloads outlive a test.
class PipelineRegistryTest : public testing::Test {
  protected:
    auto SetUp() -> void override {
        TaskGraph::Get().Shutdown();
        PipelineRegistry::Get().Init();
    }

    auto TearDown() -> void override {
        TaskGraph::Get().Shutdown();
        PipelineRegistry::Get().Clear();
    }
};

/// @brief Graphics pass whose async pipeline stalls completion in these tests.
///
/// With the TaskGraph stopped, Ensure fails outright (Failed); with zero workers the compile is queued but
/// never runs (stays Pending).
struct AsyncGraphicsPass {
    static constexpr StringView  Name = "AsyncGraphics";
    static constexpr RHIPassType Type = RHIPassType::Graphics;

    struct Parameter {
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> Output;
        RHIFormat                                                      DepthFormat = RHIFormat::Unknown;
    };

    [[nodiscard]] static auto BuildPipelineRequest(const Parameter& Params) -> GraphicsPipelineRequest {
        return {.State = {.DepthFormat = Params.DepthFormat}};
    }

    [[nodiscard]] static auto BuildBindings(const Parameter&) -> RHIShaderBindings {
        return {};
    }

    [[nodiscard]] static auto BuildAttachments(const Parameter&) -> RHIGraphicsAttachments {
        return {};
    }

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHIGraphicsCommandList, ErrorMessage> {
        return RHIGraphicsCommandList{};
    }
};

/// Same recipe as a compute pass.
struct AsyncComputePass {
    static constexpr StringView  Name = "AsyncCompute";
    static constexpr RHIPassType Type = RHIPassType::Compute;

    [[nodiscard]] static auto BuildPipelineRequest() -> ComputePipelineRequest {
        return {};
    }

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Write> Output;
    };

    [[nodiscard]] static auto BuildBindings(const Parameter&) -> RHIShaderBindings {
        return {};
    }

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHIComputeCommandList, ErrorMessage> {
        return RHIComputeCommandList{};
    }
};

/// @brief Consumer: reads a storage buffer and writes an imported target.
///
/// The imported-target write is the side effect that anchors it in the frame.
struct ConsumerPass {
    static constexpr StringView  Name = "Consumer";
    static constexpr RHIPassType Type = RHIPassType::Transfer;

    struct Parameter {
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         Input;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> Output;
    };

    [[nodiscard]] static auto Record(const Parameter&) -> std::expected<RHITransferCommandList, ErrorMessage> {
        return RHITransferCommandList{};
    }
};

TEST_F(PipelineRegistryTest, EqualRequestsReuseThePendingPipelineAcrossPassNames) {
    TaskGraph::Get().Init(0);
    auto& Registry = PipelineRegistry::Get();

    const auto  First    = Registry.GetOrRequestPipeline(ComputePipelineRequest{}, "FirstPass");
    const auto  Second   = Registry.GetOrRequestPipeline(ComputePipelineRequest{}, "SecondPass");
    const auto& Pipeline = std::get<RHIRef<RHIComputePipeline>>(First);
    EXPECT_EQ(Pipeline.GetState(), RHIRefState::RhiCommitting);
    EXPECT_EQ(First, Second);
}

TEST_F(PipelineRegistryTest, ShaderDefinesDistinguishPipelineRequests) {
    TaskGraph::Get().Init(0);
    auto&                         Registry = PipelineRegistry::Get();
    const GraphicsPipelineRequest Default;
    auto                          Variant = Default;
    Variant.Shader.Fragment.Defines       = {{"USE_TEXTURE", "1"}};

    const auto Baseline = Registry.GetOrRequestPipeline(Default, "VariantPass");
    const auto Selected = Registry.GetOrRequestPipeline(Variant, "VariantPass");
    EXPECT_NE(Baseline, Selected);
    EXPECT_EQ(Selected, Registry.GetOrRequestPipeline(Variant, "OtherPass"));
}

TEST_F(PipelineRegistryTest, SpecializationConstantBitsDistinguishRequests) {
    TaskGraph::Get().Init(0);
    auto&      Registry = PipelineRegistry::Get();
    const auto Check    = [&]<typename Request>(Request Positive) -> void {
        auto Negative = Positive;
        Positive.State.AddSpecializationConstant("Scale", 0.0f);
        Negative.State.AddSpecializationConstant("Scale", -0.0f);

        const auto First  = Registry.GetOrRequestPipeline(Positive, "VariantPass");
        const auto Second = Registry.GetOrRequestPipeline(Negative, "VariantPass");
        EXPECT_NE(First, Second);
        EXPECT_EQ(First, Registry.GetOrRequestPipeline(Positive, "OtherPass"));
    };
    Check(GraphicsPipelineRequest{});
    Check(ComputePipelineRequest{});
    Check(RayTracingPipelineRequest{});
}

TEST_F(PipelineRegistryTest, EnqueueFailureWithStoppedTaskGraphMapsToFailed) {
    // The fixture stopped the TaskGraph: GetOrRequestPipeline cannot enqueue the async compile, so the entry
    // fails immediately and carries an error.
    const auto  Ref      = PipelineRegistry::Get().GetOrRequestPipeline(GraphicsPipelineRequest{}, "AsyncGraphics");
    const auto& Pipeline = std::get<RHIRef<RHIGraphicsPipeline>>(Ref);
    EXPECT_EQ(Pipeline.GetState(), RHIRefState::Failed);
    EXPECT_TRUE(Pipeline.GetError().has_value());
}

TEST_F(PipelineRegistryTest, ShaderCompileFailurePreservesContextWithoutNativeCreation) {
    auto& Tasks = TaskGraph::Get();
    Tasks.Init(1);
    const auto  Ref      = PipelineRegistry::Get().GetOrRequestPipeline(ComputePipelineRequest{}, "InvalidCompute");
    const auto& Pipeline = std::get<RHIRef<RHIComputePipeline>>(Ref);

    // One worker drains the compile request before the marker in the same queue.
    const auto Marker    = std::make_shared<std::promise<void>>();
    auto       Completed = Marker->get_future();
    ASSERT_TRUE(Tasks.EnqueueBackground([Marker]() -> void { Marker->set_value(); }));
    ASSERT_EQ(Completed.wait_for(std::chrono::seconds{5}), std::future_status::ready);

    EXPECT_EQ(Pipeline.GetState(), RHIRefState::Failed);
    const auto Error = Pipeline.GetError();
    ASSERT_TRUE(Error);
    const auto Message = Error->ToString();
    EXPECT_TRUE(Message.starts_with("Compute pipeline shader"));
    EXPECT_TRUE(Message.contains("Compute shader compile requires a non-empty entry point"));
}

TEST_F(PipelineRegistryTest, PassParameterSelectsThePipelineRequest) {
    auto&      Registry = PipelineRegistry::Get();
    const auto Failed   = Registry.GetOrRequestPipeline(GraphicsPipelineRequest{}, "PreviouslyRequested");
    ASSERT_EQ(std::get<RHIRef<RHIGraphicsPipeline>>(Failed).GetState(), RHIRefState::Failed);
    TaskGraph::Get().Init(0);

    RenderGraphBuilder Graph;
    const auto         Target = Graph.Import(RHIRef<RHITexture>{});
    Graph.AddPass<AsyncGraphicsPass>({.Output = Target, .DepthFormat = RHIFormat::D32_SFLOAT});

    auto Result = Graph.Compile();
    ASSERT_TRUE(Result);
    EXPECT_TRUE(Result->Nodes.empty());
}

TEST_F(PipelineRegistryTest, PendingPipelineDropsTheSideEffectChainAsAnEmptyFrame) {
    // Zero workers: the pipeline stays Pending at Compile. The pass writes an imported target (a side
    // effect), so dropping it means the frame cannot produce its required output — the whole frame compiles
    // to an empty list.
    TaskGraph::Get().Init(0);
    RenderGraphBuilder Graph;
    const auto         Target = Graph.Import(RHIRef<RHITexture>{});
    Graph.AddPass<AsyncGraphicsPass>({.Output = Target});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_TRUE(List->Nodes.empty());
}

TEST_F(PipelineRegistryTest, PendingPipelineCascadesToDependents) {
    // The compute producer is Pending; the consumer depends on its output and is dropped with it.
    // The consumer carries the side effect, so the frame is empty — not an error, the soft-degrade contract.
    TaskGraph::Get().Init(0);
    RenderGraphBuilder Graph;
    const auto         Scratch = Graph.CreateBuffer(
        "Scratch",
        RHIBufferDesc{.SizeBytes = 16, .Usage = RHIBufferUsage::Storage, .Lifetime = RHILifetime::Transient});
    const auto Target = Graph.Import(RHIRef<RHITexture>{});
    Graph.AddPass<AsyncComputePass>({.Output = Scratch});
    Graph.AddPass<ConsumerPass>({.Input = Scratch, .Output = Target});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_TRUE(List->Nodes.empty());
}

TEST_F(PipelineRegistryTest, DeadPipelinePassIsPrunedBeforeAnyPipelineLookup) {
    // The pass writes an unread transient. The graph drops it before requesting its pipeline.
    RenderGraphBuilder Graph;
    const auto         Scratch = Graph.CreateTexture(
        "Scratch",
        RHITextureDesc{
            .Width = 8, .Height = 8, .Format = RHIFormat::B8G8R8A8_UNORM, .Usage = RHITextureUsage::RenderTarget});
    Graph.AddPass<AsyncGraphicsPass>({.Output = Scratch});

    auto List = Graph.Compile();
    ASSERT_TRUE(List);
    EXPECT_TRUE(List->Nodes.empty());
    TaskGraph::Get().Init(0);
    const auto Ref = PipelineRegistry::Get().GetOrRequestPipeline(GraphicsPipelineRequest{}, "AsyncGraphics");
    EXPECT_EQ(std::get<RHIRef<RHIGraphicsPipeline>>(Ref).GetState(), RHIRefState::RhiCommitting);
}

TEST_F(PipelineRegistryTest, FailedPipelineOnARequiredPassIsAFrameError) {
    // The fixture's stopped TaskGraph makes Ensure fail immediately. The pass writes an imported target, so
    // it cannot be pruned: the frame is a hard error and names the pass.
    RenderGraphBuilder Graph;
    const auto         Target = Graph.Import(RHIRef<RHITexture>{});
    Graph.AddPass<AsyncGraphicsPass>({.Output = Target});

    auto List = Graph.Compile();
    ASSERT_FALSE(List);
    EXPECT_NE(List.error().ToString().find("AsyncGraphics"), String::npos);
}
