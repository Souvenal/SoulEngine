module;

export module RenderGraph.Types;

import Core;
import RHI;
import ShaderCompiler;

import std;

namespace SoulEngine {

export inline constexpr Uint32 kRGInvalidIndex = 0xFFFFFFFF;

/// @brief RenderGraph texture identity: a passive index into the graph's resource table.
///
/// Copying is cheap and the default value is invalid. The graph owns the resource through its table; the
/// identity only indexes it. Lifetime flavor (transient belt, pooled target, readback import) lives on the
/// resource entry, so identities of every flavor share this one shape.
export struct RGTexture {
    Uint32 Index = kRGInvalidIndex;

    [[nodiscard]] auto IsValid() const noexcept -> bool {
        return Index != kRGInvalidIndex;
    }
    [[nodiscard]] auto operator==(const RGTexture&) const noexcept -> bool = default;
};

/// @brief RenderGraph buffer identity: a passive index into the graph's resource table.
///
/// Same contract as RGTexture; the two kinds mirror the RHI resource convergence.
export struct RGBuffer {
    Uint32 Index = kRGInvalidIndex;

    [[nodiscard]] auto IsValid() const noexcept -> bool {
        return Index != kRGInvalidIndex;
    }
    [[nodiscard]] auto operator==(const RGBuffer&) const noexcept -> bool = default;
};

/// @brief Buffer-kind payload of a resource entry.
///
/// `Desc` and `OwnedInitialData` carry graph-created state that realize consumes at Compile; imported entries
/// hold `Resolved` alone.
export struct RGBufferProp {
    RHIBufferDesc          Desc             = {}; ///< creation desc; graph-created entries only
    /// @brief Graph-owned copy of CreateBuffer's InitialData.
    ///
    /// Callers may hand in spans over temporaries that die before Compile (realize forwards the bytes to the
    /// RHI), so the graph copies them at registration.
    std::vector<std::byte> OwnedInitialData = {};
    RHIRef<RHIBuffer>      Resolved         = nullptr; ///< imported at AddPass; realized at Compile
};

/// @brief Texture-kind payload of a resource entry.
///
/// `Desc` is the creation declaration a graph-created texture was registered with; the pool keys reuse and
/// return on it verbatim. Imported entries hold `Resolved` alone.
export struct RGTextureProp {
    RHITextureDesc     Desc     = {};
    /// @brief True once Compile acquired the texture from the pool.
    ///
    /// The builder destructor keys the pool return on this, not on ref readiness — a just-created ref may
    /// still be pending (or a null mock handle) when the builder dies.
    bool               FromPool = false;
    RHIRef<RHITexture> Resolved = nullptr; ///< imported at AddPass; acquired from the pool at Compile
};

/// @brief One registered resource.
///
/// Either imported (the caller owns the RHI object; the graph only reads the ref) or graph-created (realized
/// lazily during Compile, only if a surviving pass touches it). Kind lives in `Prop`; the constructors are
/// the only way in, so an entry is born complete.
export struct RGResourceEntry {
    // Imported entries hold the ref alone; the owner carries everything else.
    RGResourceEntry(String Name, RHIRef<RHITexture> Imported)
        : Name(std::move(Name)), IsImported(true), Prop(RGTextureProp{.Resolved = std::move(Imported)}) {}
    RGResourceEntry(String Name, RHIRef<RHIBuffer> Imported)
        : Name(std::move(Name)), IsImported(true), Prop(RGBufferProp{.Resolved = std::move(Imported)}) {}
    // Graph-created entries carry the creation desc; realize consumes it at Compile.
    RGResourceEntry(String Name, RHITextureDesc Desc) : Name(std::move(Name)), Prop(RGTextureProp{.Desc = Desc}) {}
    RGResourceEntry(String Name, RHIBufferDesc Desc, std::vector<std::byte> OwnedInitialData)
        : Name(std::move(Name)), Prop(RGBufferProp{.Desc = Desc, .OwnedInitialData = std::move(OwnedInitialData)}) {}

    /// @brief The texture payload when graph-created; nullptr for imported entries and buffers.
    [[nodiscard]] auto AsGraphTexture() -> RGTextureProp* {
        return IsImported ? nullptr : std::get_if<RGTextureProp>(&Prop);
    }
    /// @brief The texture payload when graph-created; nullptr for imported entries and buffers.
    [[nodiscard]] auto AsGraphTexture() const -> const RGTextureProp* {
        return IsImported ? nullptr : std::get_if<RGTextureProp>(&Prop);
    }
    /// @brief The buffer payload when graph-created; nullptr for imported entries and textures.
    [[nodiscard]] auto AsGraphBuffer() -> RGBufferProp* {
        return IsImported ? nullptr : std::get_if<RGBufferProp>(&Prop);
    }
    /// @brief The buffer payload when graph-created; nullptr for imported entries and textures.
    [[nodiscard]] auto AsGraphBuffer() const -> const RGBufferProp* {
        return IsImported ? nullptr : std::get_if<RGBufferProp>(&Prop);
    }

    String Name       = {};
    bool   IsImported = false;

    /// @brief Kind-specific state: buffer or texture, never both.
    std::variant<RGBufferProp, RGTextureProp> Prop = {};

    // Registration-time ordering bookkeeping (last-writer chain).
    Uint32              LastWriter        = kRGInvalidIndex; ///< pass index of the latest writer
    std::vector<Uint32> ReadersSinceWrite = {};              ///< readers of the latest written state
};

/// @brief A pass's texture view with usage, access, and optional stage specified by its type.
///
/// The wiring site supplies the resource identity and can select a mip range. Registration associates the
/// view with its resource table, which it reads during pass compilation to produce the RHI view.
export template <RHITextureUsage U, RHIAccess A, RHISyncStage S = RHISyncStage::None>
struct RGTextureView {
    static constexpr RHITextureUsage Usage  = U;
    static constexpr RHIAccess       Access = A;
    static constexpr RHISyncStage    Stage  = S;

    RGTexture           Texture = {};
    RHISubresourceRange Range   = {};

    RGTextureView() = default;
    RGTextureView(RGTexture In) : Texture(In) {}

    /// @brief Associate the view with the builder's resource table at registration.
    auto BindResourceTable(const std::vector<RGResourceEntry>& Resources) -> void {
        m_Resources = &Resources;
    }

    /// @brief Read the realized reference and return an owning RHI view during pass compilation.
    [[nodiscard]] auto ResolvedView() const -> RHITextureView {
        RHITextureView Result{.Access = Access, .Usage = Usage, .Range = Range};
        if (m_Resources && Texture.Index < m_Resources->size())
            if (const auto* Prop = std::get_if<RGTextureProp>(&(*m_Resources)[Texture.Index].Prop))
                Result.Texture = Prop->Resolved;
        return Result;
    }

  private:
    const std::vector<RGResourceEntry>* m_Resources = nullptr;
};

/// @brief A pass's buffer view with usage, access, and optional stage specified by its type.
///
/// Registration associates the view with its resource table for lookup during pass compilation.
export template <RHIBufferUsage U, RHIAccess A, RHISyncStage S = RHISyncStage::None>
struct RGBufferView {
    static constexpr RHIBufferUsage Usage  = U;
    static constexpr RHIAccess      Access = A;
    static constexpr RHISyncStage   Stage  = S;

    RGBuffer Buffer = {};
    Uint64   Offset = 0;
    Uint64   Range  = kRHIWholeBuffer;

    RGBufferView() = default;
    RGBufferView(RGBuffer In, Uint64 InOffset = 0, Uint64 InRange = kRHIWholeBuffer)
        : Buffer(In), Offset(InOffset), Range(InRange) {}

    /// @brief Associate the view with the builder's resource table at registration.
    auto BindResourceTable(const std::vector<RGResourceEntry>& Resources) -> void {
        m_Resources = &Resources;
    }

    /// @brief Read the realized reference and return an owning RHI view during pass compilation.
    [[nodiscard]] auto ResolvedView() const -> RHIBufferView {
        RHIBufferView Result{.Access = Access, .Usage = Usage, .Offset = Offset, .Range = Range};
        if (m_Resources && Buffer.Index < m_Resources->size())
            if (const auto* Prop = std::get_if<RGBufferProp>(&(*m_Resources)[Buffer.Index].Prop))
                Result.Buffer = Prop->Resolved;
        return Result;
    }

  private:
    const std::vector<RGResourceEntry>* m_Resources = nullptr;
};

/// @brief Buffer access declared by one registered view.
export struct RGBufferViewDeclaration {
    RGBuffer       Buffer = {};
    RHIBufferUsage Usage  = RHIBufferUsage::Unknown;
    RHIAccess      Access = RHIAccess::None;
    RHISyncStage   Stage  = RHISyncStage::None;
    Uint64         Offset = 0;
    Uint64         Range  = kRHIWholeBuffer;
};

/// @brief Texture access and subresource range declared by one registered view.
export struct RGTextureViewDeclaration {
    RGTexture           Texture = {};
    RHITextureUsage     Usage   = RHITextureUsage::None;
    RHIAccess           Access  = RHIAccess::None;
    RHISyncStage        Stage   = RHISyncStage::None;
    RHISubresourceRange Range   = {};
};

/// @brief Shader compilation and creation state for a graphics pipeline.
export struct GraphicsPipelineRequest {
    GraphicsCompileDesc      Shader = {};
    RHIGraphicsPipelineState State  = {};

    [[nodiscard]] auto operator==(const GraphicsPipelineRequest&) const -> bool = default;
};

/// @brief Shader compilation and creation state for a compute pipeline.
export struct ComputePipelineRequest {
    ComputeCompileDesc      Shader = {};
    RHIComputePipelineState State  = {};

    [[nodiscard]] auto operator==(const ComputePipelineRequest&) const -> bool = default;
};

/// @brief Shader compilation and creation state for a ray-tracing pipeline.
export struct RayTracingPipelineRequest {
    RayTracingCompileDesc      Shader = {};
    RHIRayTracingPipelineState State  = {};

    [[nodiscard]] auto operator==(const RayTracingPipelineRequest&) const -> bool = default;
};

/// @brief Describes the pipeline to build and identifies it in the cache. Transfer passes use monostate.
export using RGPipelineRequest =
    std::variant<std::monostate, GraphicsPipelineRequest, ComputePipelineRequest, RayTracingPipelineRequest>;

/// @brief Holds the typed pipeline reference through asynchronous construction and pass compilation.
export using RGPipelineRef = std::
    variant<std::monostate, RHIRef<RHIGraphicsPipeline>, RHIRef<RHIComputePipeline>, RHIRef<RHIRayTracingPipeline>>;

/// @brief Pass declarations and recording callback used during graph compilation.
export struct RGPassNode {
    String Name = {};

    // Pass-type static markers, read from TPass at AddPass.
    bool NeverPrune = false; ///< TPass::NeverPrune — pruning must never drop this pass

    /// @brief Owns the Parameter and records the compiled pass.
    ///
    /// The current Clang/libc++ toolchain uses std::function with a copyable Parameter capture. Switch to
    /// std::move_only_function for exclusive capture ownership when libc++ provides it.
    std::function<std::expected<RHIPassPayload, ErrorMessage>(RGPipelineRef)> CompilePayload = {};

    /// @brief Buffer view declarations collected from the Parameter at registration.
    std::vector<RGBufferViewDeclaration>  Buffers  = {};
    /// @brief Texture view declarations collected from the Parameter at registration.
    std::vector<RGTextureViewDeclaration> Textures = {};

    /// @brief Synchronization stage used by views that inherit the Pass category's default.
    RHISyncStage DefaultStage = RHISyncStage::None;

    /// @brief Pass indices that must execute before this one (last-writer chain).
    std::vector<Uint32> Dependencies = {};

    /// @brief Pipeline request selected for this pass instance. Empty for Transfer passes.
    RGPipelineRequest PipelineRequest = {};
};

} // namespace SoulEngine
