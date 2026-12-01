module;

// Clang 22 named-modules bug: concepts are shadowed through the std re-export chain (import Core/RHI);
// textual include restores them.
#include <concepts>

// magic_enum::enum_flags_test is not exported by the v0.9.8 module.
#include <magic_enum/magic_enum_flags.hpp>

export module RenderGraph.Builder;

import RenderGraph.Types;
import RHI;
import Core;
import std;

namespace SoulEngine {

// Keep the pass traits and validation definitions here so they are reachable when AddPass is instantiated.

template <RHIPassType Type>
struct RGPassTraits;

template <>
struct RGPassTraits<RHIPassType::Graphics> {
    using CommandList                          = RHIGraphicsCommandList;
    using PipelineRequest                      = GraphicsPipelineRequest;
    using Pipeline                             = RHIGraphicsPipeline;
    static constexpr RHISyncStage DefaultStage = RHISyncStage::AllGraphics;
};

template <>
struct RGPassTraits<RHIPassType::Compute> {
    using CommandList                          = RHIComputeCommandList;
    using PipelineRequest                      = ComputePipelineRequest;
    using Pipeline                             = RHIComputePipeline;
    static constexpr RHISyncStage DefaultStage = RHISyncStage::ComputeShader;
};

template <>
struct RGPassTraits<RHIPassType::Transfer> {
    using CommandList                          = RHITransferCommandList;
    using PipelineRequest                      = void;
    static constexpr RHISyncStage DefaultStage = RHISyncStage::AllTransfer;
};

template <>
struct RGPassTraits<RHIPassType::RayTracing> {
    using CommandList                          = RHIRayTracingCommandList;
    using PipelineRequest                      = RayTracingPipelineRequest;
    using Pipeline                             = RHIRayTracingPipeline;
    static constexpr RHISyncStage DefaultStage = RHISyncStage::RayTracingShader;
};

template <typename TPass>
concept RGPassHasParameterPipelineRequest =
    requires(const typename TPass::Parameter& Params) { TPass::BuildPipelineRequest(Params); };

template <typename TPass>
    requires RGPassHasParameterPipelineRequest<TPass> || requires { TPass::BuildPipelineRequest(); }
[[nodiscard]] auto BuildRGPassPipelineRequest(const typename TPass::Parameter& Params) -> decltype(auto) {
    if constexpr (RGPassHasParameterPipelineRequest<TPass>)
        return TPass::BuildPipelineRequest(Params);
    else
        return TPass::BuildPipelineRequest();
}

template <typename TPass>
[[nodiscard]] consteval auto ValidateRGPassType() -> bool {
    constexpr bool HasType = requires {
        requires std::same_as<decltype(TPass::Type), const RHIPassType>;
        typename std::integral_constant<RHIPassType, TPass::Type>;
    };
    if constexpr (!HasType) {
        static_assert(HasType, "RenderGraph Pass must declare static constexpr RHIPassType Type");
        return false;
    } else if constexpr (!requires { typename RGPassTraits<TPass::Type>::CommandList; }) {
        static_assert(false, "RenderGraph Pass Type must name a supported category");
        return false;
    } else if constexpr (!std::is_copy_constructible_v<typename TPass::Parameter>) {
        static_assert(std::is_copy_constructible_v<typename TPass::Parameter>,
                      "RenderGraph Pass Parameter must be copy-constructible for the compile callback");
        return false;
    } else {
        using Traits                     = RGPassTraits<TPass::Type>;
        using RecordResult               = std::expected<typename Traits::CommandList, ErrorMessage>;
        using Request                    = typename Traits::PipelineRequest;
        constexpr bool HasMatchingRecord = requires(const typename TPass::Parameter& Params) {
            { TPass::Record(Params) } -> std::same_as<RecordResult>;
        };
        static_assert(HasMatchingRecord,
                      "RenderGraph Pass Record() must return the command list for its declared Type");

        constexpr bool HasPipelineRequest =
            requires(const typename TPass::Parameter& Params) { BuildRGPassPipelineRequest<TPass>(Params); };
        if constexpr (std::same_as<Request, void>) {
            static_assert(!HasPipelineRequest, "RenderGraph Transfer Pass must omit BuildPipelineRequest()");
            return HasMatchingRecord && !HasPipelineRequest;
        } else if constexpr (!HasPipelineRequest) {
            static_assert(HasPipelineRequest,
                          "RenderGraph Pass must provide BuildPipelineRequest() for its declared Type");
            return false;
        } else {
            constexpr bool HasMatchingPipeline = requires(const typename TPass::Parameter& Params) {
                { BuildRGPassPipelineRequest<TPass>(Params) } -> std::same_as<Request>;
            };
            static_assert(HasMatchingPipeline, "RenderGraph Pass pipeline request must match its declared Type");
            return HasMatchingRecord && HasMatchingPipeline;
        }
    }
}

// Aggregate walk

// Hand-rolled aggregate field enumeration (no reflection): probe the aggregate's brace-acceptance arity at
// compile time, then bind that many names with a structured binding. Direct views and elements of owned view
// vectors declare access. The aggregate supports up to 16 fields per Parameter.

struct FieldProbe {
    template <typename T>
    constexpr operator T&() const noexcept;
};

template <typename T, typename... Args>
concept AggregateBraceConstructible = requires { T{std::declval<Args>()...}; };

template <typename T, std::size_t N>
consteval auto AcceptsFieldCount() -> bool {
    if constexpr (N == 0)
        return AggregateBraceConstructible<T>;
    else
        return []<std::size_t... Is>(std::index_sequence<Is...>) consteval {
            return AggregateBraceConstructible<T, decltype((void)Is, FieldProbe{})...>;
        }(std::make_index_sequence<N>{});
}

/// @brief Highest arity the aggregate still accepts.
///
/// Fields all carry defaults, so the maximum constructible arity is exactly the field count.
template <typename T>
consteval auto CountFields() -> std::size_t {
    return []<std::size_t... Is>(std::index_sequence<Is...>) consteval {
        std::size_t Result = 0;
        ((AcceptsFieldCount<T, Is + 1>() ? Result = Is + 1 : Result), ...);
        return Result;
    }(std::make_index_sequence<16>{});
}

template <typename FieldT, typename FnT>
auto VisitField(FieldT&, FnT&) -> void {}

template <RHITextureUsage U, RHIAccess A, RHISyncStage S, typename FnT>
auto VisitField(RGTextureView<U, A, S>& Field, FnT& On) -> void {
    On(Field);
}

template <RHIBufferUsage U, RHIAccess A, RHISyncStage S, typename FnT>
auto VisitField(RGBufferView<U, A, S>& Field, FnT& On) -> void {
    On(Field);
}

/// @brief Registers each element of an owned dynamic view collection.
template <typename ViewT, typename FnT>
auto VisitField(std::vector<ViewT>& Views, FnT& On) -> void {
    if constexpr (requires(ViewT& View) {
                      View.BindResourceTable(std::declval<const std::vector<RGResourceEntry>&>());
                  }) {
        for (auto& View : Views)
            VisitField(View, On);
    }
}

// Boilerplate generator for the structured-binding arities of ForEachView. Macros cannot be exported from a
// module, and this one must never leak to consumers.
#define RG_FOREACH_VIEW_BRANCH(ARITY, ...)                                                                             \
    if constexpr (Arity == ARITY) {                                                                                    \
        auto& [__VA_ARGS__] = Value;                                                                                   \
        std::apply([&](auto&... Field) { (VisitField(Field, On), ...); }, std::forward_as_tuple(__VA_ARGS__));         \
    }

template <typename ParameterT, typename FnT>
auto ForEachView(ParameterT& Value, FnT&& On) -> void {
    constexpr std::size_t Arity = CountFields<std::remove_cvref_t<ParameterT>>();
    static_assert(Arity > 0, "RenderGraph Parameter must declare at least one field");
    if constexpr (Arity == 0) {
    } else
        RG_FOREACH_VIEW_BRANCH(1, M0)
    else RG_FOREACH_VIEW_BRANCH(
        2, M0, M1) else RG_FOREACH_VIEW_BRANCH(3, M0, M1, M2) else RG_FOREACH_VIEW_BRANCH(4,
                                                                                          M0,
                                                                                          M1,
                                                                                          M2,
                                                                                          M3) else RG_FOREACH_VIEW_BRANCH(5, M0, M1, M2, M3, M4) else RG_FOREACH_VIEW_BRANCH(6, M0, M1, M2, M3, M4, M5) else RG_FOREACH_VIEW_BRANCH(7, M0, M1, M2, M3, M4, M5, M6) else RG_FOREACH_VIEW_BRANCH(8, M0, M1, M2, M3, M4, M5, M6, M7) else RG_FOREACH_VIEW_BRANCH(9, M0, M1, M2, M3, M4, M5, M6, M7, M8) else RG_FOREACH_VIEW_BRANCH(10, M0, M1, M2, M3, M4, M5, M6, M7, M8, M9) else RG_FOREACH_VIEW_BRANCH(11,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M0,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M1,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M2,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M3,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M4,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M5,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M6,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M7,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M8,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M9,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         M10) else RG_FOREACH_VIEW_BRANCH(12,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M0,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M1,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M2,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M3,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M4,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M5,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M6,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M7,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M8,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M9,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M10,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          M11) else RG_FOREACH_VIEW_BRANCH(13,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M0,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M1,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M2,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M3,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M4,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M5,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M6,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M7,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M8,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M9,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M10,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M11,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           M12) else RG_FOREACH_VIEW_BRANCH(14,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M0,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M1,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M2,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M3,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M4,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M5,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M6,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M7,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M8,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M9,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M10,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M11,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M12,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            M13) else RG_FOREACH_VIEW_BRANCH(15,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M0,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M1,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M2,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M3,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M4,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M5,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M6,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M7,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M8,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M9,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M10,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M11,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M12,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M13,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             M14) else RG_FOREACH_VIEW_BRANCH(16,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M0,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M1,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M2,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M3,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M4,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M5,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M6,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M7,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M8,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M9,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M10,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M11,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M12,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M13,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M14,
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              M15) else {
        static_assert(Arity <= 16, "RenderGraph Parameter aggregate walk supports at most 16 fields");
    }
}

#undef RG_FOREACH_VIEW_BRANCH

template <typename ViewT>
[[nodiscard]] auto ViewResourceIndex(const ViewT& View) -> Uint32 {
    if constexpr (requires { View.Texture; })
        return View.Texture.Index;
    else if constexpr (requires { View.Buffer; })
        return View.Buffer.Index;
    else
        static_assert(false, "RenderGraph view must expose either .Texture or .Buffer");
}

/// @brief Per-frame render graph builder (the UE FRDGBuilder analogue).
///
/// Registration (Create*/Import/AddPass) records resources and constructs passes; a single Compile()
/// validates, orders, prunes, realizes live transients, binds surviving pipelines, and assembles the
/// surviving passes into an RHIPassGraph. Single-use: rebuild it every frame. Pooled transient texture refs
/// return to RGTexturePool when the builder is destroyed (end of Render) — the compiled pass list holds its
/// own copies, and reuse is safe by single-queue submission ordering plus per-frame image state
/// initialization.
export class RenderGraphBuilder {
  public:
    RenderGraphBuilder() noexcept;
    RenderGraphBuilder(const RenderGraphBuilder&)                    = delete;
    auto operator=(const RenderGraphBuilder&) -> RenderGraphBuilder& = delete;
    RenderGraphBuilder(RenderGraphBuilder&&)                         = delete;
    auto operator=(RenderGraphBuilder&&) -> RenderGraphBuilder&      = delete;

    ~RenderGraphBuilder();

    /// @brief Transient buffer registration.
    ///
    /// InitialData is graph-level sugar: the graph owns a copy and realize issues CreateBuffer +
    /// UploadBuffer.
    [[nodiscard]] auto
    CreateBuffer(StringView Name, const RHIBufferDesc& Desc, std::span<const std::byte> InitialData = {}) -> RGBuffer;

    [[nodiscard]] auto CreateTexture(StringView Name, const RHITextureDesc& Desc) -> RGTexture;

    /// @brief Import an externally-owned texture.
    ///
    /// Imported resources are realized by their owner; their RHI identity is available immediately.
    [[nodiscard]] auto Import(const RHIRef<RHITexture>& Target) -> RGTexture;

    /// @brief Import an externally-owned buffer.
    [[nodiscard]] auto Import(const RHIRef<RHIBuffer>& Buffer) -> RGBuffer;

    /// @brief Register a typed pass.
    ///
    /// The Parameter IS the resource declaration: every view-typed field contributes one access to the
    /// ordering chain. The graph owns the Parameter. Compile resolves its views and records the surviving
    /// passes.
    template <typename TPass>
    auto AddPass(typename TPass::Parameter&& In) -> void {
        if constexpr (ValidateRGPassType<TPass>())
            AddValidatedPass<TPass>(std::move(In));
    }

  private:
    template <typename TPass>
    auto AddValidatedPass(typename TPass::Parameter&& In) -> void {
        using Traits                  = RGPassTraits<TPass::Type>;
        constexpr StringView PassName = TPass::Name;
        if (m_Compiled) {
            LogError("RenderGraph: AddPass('{}') called after Compile(); the graph is immutable after Compile — "
                     "rebuild it each frame",
                     PassName);
            return;
        }

        const auto PassIndex = static_cast<Uint32>(m_Passes.size());
        auto&      Node      = m_Passes.emplace_back();
        Node.Name            = String(PassName);
        if constexpr (requires { TPass::NeverPrune; })
            Node.NeverPrune = TPass::NeverPrune;
        Node.DefaultStage = Traits::DefaultStage;

        ForEachView(In, [&](auto& Field) {
            const auto ResourceIndex = ViewResourceIndex(Field);
            if (ResourceIndex == kRGInvalidIndex || ResourceIndex >= static_cast<Uint32>(m_Resources.size())) {
                m_PendingError = Format("RenderGraph: pass '{}' touches an invalid resource handle", Node.Name);
                return;
            }
            // Each view declares a usage and access direction in the pass's Parameter.
            if (Field.Usage == decltype(Field.Usage){} || Field.Access == RHIAccess::None) {
                m_PendingError =
                    Format("RenderGraph: pass '{}' has a view declaring no usage/access — declare roles in the "
                           "pass Parameter and assign identities only at the wiring site",
                           Node.Name);
                return;
            }

            // Last-writer chain: a writer orders after the previous writer and after every reader of the
            // previous state; a reader orders after the latest writer only. A pass never depends on itself (a
            // view pair on one resource inside one pass is that pass's own sequencing concern, not the
            // graph's).
            auto& Resource = m_Resources[ResourceIndex];
            if (magic_enum::enum_flags_test(Field.Access, RHIAccess::Write)) {
                if (Resource.LastWriter != kRGInvalidIndex && Resource.LastWriter != PassIndex)
                    Node.Dependencies.push_back(Resource.LastWriter);
                for (const auto Reader : Resource.ReadersSinceWrite) {
                    if (Reader != PassIndex)
                        Node.Dependencies.push_back(Reader);
                }
                Resource.ReadersSinceWrite.clear();
                Resource.LastWriter = PassIndex;
            } else {
                if (Resource.LastWriter != kRGInvalidIndex && Resource.LastWriter != PassIndex)
                    Node.Dependencies.push_back(Resource.LastWriter);
                Resource.ReadersSinceWrite.push_back(PassIndex);
            }
            Field.BindResourceTable(m_Resources);
            if constexpr (requires { Field.Texture; }) {
                Node.Textures.push_back({.Texture = Field.Texture,
                                         .Usage   = Field.Usage,
                                         .Access  = Field.Access,
                                         .Stage   = Field.Stage,
                                         .Range   = Field.Range});
            } else {
                Node.Buffers.push_back({.Buffer = Field.Buffer,
                                        .Usage  = Field.Usage,
                                        .Access = Field.Access,
                                        .Stage  = Field.Stage,
                                        .Offset = Field.Offset,
                                        .Range  = Field.Range});
            }
        });

        if constexpr (TPass::Type != RHIPassType::Transfer)
            Node.PipelineRequest = BuildRGPassPipelineRequest<TPass>(In);

        Node.CompilePayload =
            [Params = std::move(In)](RGPipelineRef Pipeline) -> std::expected<RHIPassPayload, ErrorMessage> {
            if constexpr (TPass::Type == RHIPassType::Transfer) {
                return TPass::Record(Params).transform([](typename Traits::CommandList&& Commands) {
                    return RHIPassPayload{RHITransferPassPayload{.Commands = std::move(Commands)}};
                });
            } else {
                const auto BuildPayload =
                    [&](typename Traits::CommandList&& Commands) -> std::expected<RHIPassPayload, ErrorMessage> {
                    auto* Ready = std::get_if<RHIRef<typename Traits::Pipeline>>(&Pipeline);
                    if (!Ready || !*Ready)
                        return std::unexpected(ErrorMessage("Pipeline is unavailable after the readiness check"));

                    if constexpr (TPass::Type == RHIPassType::Graphics) {
                        auto Attachments = TPass::BuildAttachments(Params);
                        return RHIGraphicsPassPayload{
                            .Pipeline    = std::move(*Ready),
                            .Bindings    = TPass::BuildBindings(Params),
                            .Attachments = std::move(Attachments),
                            .Commands    = std::move(Commands),
                        };
                    } else if constexpr (TPass::Type == RHIPassType::Compute) {
                        return RHIComputePassPayload{
                            .Pipeline = std::move(*Ready),
                            .Bindings = TPass::BuildBindings(Params),
                            .Commands = std::move(Commands),
                        };
                    } else {
                        return RHIRayTracingPassPayload{
                            .Pipeline = std::move(*Ready),
                            .Bindings = TPass::BuildBindings(Params),
                            .Commands = std::move(Commands),
                        };
                    }
                };
                return TPass::Record(Params).and_then(BuildPayload);
            }
        };
    }

  public:
    /// @brief Validate, order, prune, realize, and assemble the frame's passes in one call.
    ///
    /// An empty RHIPassGraph is a valid soft-degrade result (the frame's required pass could not be built);
    /// an unexpected is a hard frame error. Single-use: a graph compiles exactly once.
    [[nodiscard]] auto Compile() -> std::expected<RHIPassGraph, ErrorMessage>;

  private:
    std::vector<RGResourceEntry> m_Resources    = {};
    std::vector<RGPassNode>      m_Passes       = {};
    bool                         m_Compiled     = false;
    String                       m_PendingError = {};
};

} // namespace SoulEngine
