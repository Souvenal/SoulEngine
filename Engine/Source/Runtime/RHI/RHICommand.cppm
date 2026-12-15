export module RHI.Command;

export import RHI.Types;
export import RHI.Pipeline;
import RHI.Ref;
import Core;

import std;

namespace SoulEngine {

/// @brief Set viewport rectangle.
export struct RHISetViewportCmd {
    Float32 X        = 0.0f;
    Float32 Y        = 0.0f;
    Float32 Width    = 0.0f;
    Float32 Height   = 0.0f;
    Float32 MinDepth = 0.0f;
    Float32 MaxDepth = 1.0f;
};

/// @brief Set scissor rectangle.
export struct RHISetScissorCmd {
    Int32  X      = 0;
    Int32  Y      = 0;
    Uint32 Width  = 0;
    Uint32 Height = 0;
};

/// @brief GPU argument record for a non-indexed indirect draw.
export struct alignas(16) RHIDrawIndirectArgs {
    Uint32 VertexCount   = 0;
    Uint32 InstanceCount = 1;
    Uint32 FirstVertex   = 0;
    Uint32 FirstInstance = 0;
};

/// @brief GPU argument record for an indexed indirect draw.
export struct RHIDrawIndexedIndirectArgs {
    Uint32 IndexCount    = 0;
    Uint32 InstanceCount = 1;
    Uint32 FirstIndex    = 0;
    Int32  VertexOffset  = 0;
    Uint32 FirstInstance = 0;
};

/// @brief Draw non-indexed primitives, with three vertices by default for fullscreen triangles.
export struct RHIDrawCmd {
    std::vector<RHIBufferView> VertexBuffers = {};
    Uint32                     VertexCount   = 3;
    Uint32                     InstanceCount = 1;
    Uint32                     FirstVertex   = 0;
    Uint32                     FirstInstance = 0;
};

/// @brief Draw instances using consecutive vertex bindings and 32-bit indices relative to the vertex views.
export struct RHIDrawIndexedCmd {
    std::vector<RHIBufferView> VertexBuffers = {};
    RHIBufferView              Indices       = {};
    Uint32                     IndexCount    = 0;
    Uint32                     InstanceCount = 1;
    Uint32                     FirstIndex    = 0;
    Int32                      VertexOffset  = 0;
    Uint32                     FirstInstance = 0;
};

/// @brief Draw non-indexed primitives from GPU-written indirect commands.
export struct RHIDrawIndirectCmd {
    std::vector<RHIBufferView> VertexBuffers = {};
    RHIBufferView              Arguments     = {};
    Uint32                     DrawCount     = 1;
    Uint32                     Stride        = sizeof(RHIDrawIndirectArgs);
};

/// @brief Draw indexed primitives from argument records sharing the same vertex and index views.
export struct RHIDrawIndexedIndirectCmd {
    std::vector<RHIBufferView> VertexBuffers = {};
    RHIBufferView              Indices       = {};
    RHIBufferView              Arguments     = {};
    Uint32                     DrawCount     = 1;
    Uint32                     Stride        = sizeof(RHIDrawIndexedIndirectArgs);
};

/// @brief Dispatch compute workgroups.
export struct RHIDispatchCmd {
    Uint32 GroupCountX = 1;
    Uint32 GroupCountY = 1;
    Uint32 GroupCountZ = 1;
};

/// @brief Dispatch hardware rays through the pipeline-owned shader binding table.
export struct RHITraceRaysCmd {
    Uint32 Width  = 0;
    Uint32 Height = 0;
    Uint32 Depth  = 1;
};

/// @brief Read back a texel region from a render target into a readback. The backend picks an internal ring
/// position and stamps it with the submission's timeline value.
export struct RHIReadbackTextureCmd {
    RHIRef<RHITexture>  Source    = nullptr;
    Uint32              SrcX      = 0;
    Uint32              SrcY      = 0;
    Uint32              SrcWidth  = 1;
    Uint32              SrcHeight = 1;
    RHIRef<RHIReadback> Target    = nullptr;
};

/// @brief Blits a whole source mip into a target pixel rectangle using nearest filtering.
export struct RHIBlitCmd {
    RHITextureView Source = {};
    RHITextureView Target = {};
    Rect<Uint64>   Region = {}; ///< Edges in target mip texels with exclusive maximum coordinates.
};

/// @brief Blits a whole source mip into a normalized target rectangle using nearest filtering.
export struct RHIBlitNormalizedCmd {
    RHITextureView Source = {};
    RHITextureView Target = {};
    Rect<Float32>  Region = {.MaxX = 1.0f, .MaxY = 1.0f}; ///< Edges from top left (0, 0) to bottom right (1, 1).
};

/// @brief All command types dispatched via std::visit.
export using RHICommand = std::variant<RHISetViewportCmd,
                                       RHISetScissorCmd,
                                       RHIDrawCmd,
                                       RHIDrawIndexedCmd,
                                       RHIDrawIndirectCmd,
                                       RHIDrawIndexedIndirectCmd,
                                       RHIDispatchCmd,
                                       RHITraceRaysCmd,
                                       RHIReadbackTextureCmd,
                                       RHIBlitCmd,
                                       RHIBlitNormalizedCmd>;

export class RHIGraphicsCommandList {
  public:
    [[nodiscard]] auto GetCommands() const noexcept -> std::span<const RHICommand> {
        return m_Commands;
    }

    auto SetViewport(Float32 X, Float32 Y, Float32 W, Float32 H, Float32 MinDepth = 0.0f, Float32 MaxDepth = 1.0f)
        -> void;

    auto SetScissorRect(Int32 X, Int32 Y, Uint32 W, Uint32 H) -> void;

    /// @brief Record a non-indexed draw, defaulting to a fullscreen triangle.
    auto Draw(std::span<const RHIBufferView> VertexBuffers = {},
              Uint32                         VertexCount   = 3,
              Uint32                         InstanceCount = 1,
              Uint32                         FirstVertex   = 0,
              Uint32                         FirstInstance = 0) -> void;

    /// @brief Record a direct indexed draw with CPU-supplied index and instance arguments.
    auto DrawIndexed(std::span<const RHIBufferView> VertexBuffers,
                     RHIBufferView                  Indices,
                     Uint32                         IndexCount,
                     Uint32                         InstanceCount = 1,
                     Uint32                         FirstIndex    = 0,
                     Int32                          VertexOffset  = 0,
                     Uint32                         FirstInstance = 0) -> void;

    /// @brief Record non-indexed draws from an argument buffer view.
    auto DrawIndirect(std::span<const RHIBufferView> VertexBuffers,
                      RHIBufferView                  Arguments,
                      Uint32                         DrawCount = 1,
                      Uint32                         Stride    = sizeof(RHIDrawIndirectArgs)) -> void;

    /// @brief Record indexed draws from an argument buffer view.
    auto DrawIndexedIndirect(std::span<const RHIBufferView> VertexBuffers,
                             RHIBufferView                  Indices,
                             RHIBufferView                  Arguments,
                             Uint32                         DrawCount = 1,
                             Uint32                         Stride    = sizeof(RHIDrawIndexedIndirectArgs)) -> void;

  private:
    std::vector<RHICommand> m_Commands = {};
};

export class RHIComputeCommandList {
  public:
    [[nodiscard]] auto GetCommands() const noexcept -> std::span<const RHICommand> {
        return m_Commands;
    }

    auto Dispatch(Uint32 GroupCountX, Uint32 GroupCountY = 1, Uint32 GroupCountZ = 1) -> void;

  private:
    std::vector<RHICommand> m_Commands = {};
};

export class RHITransferCommandList {
  public:
    [[nodiscard]] auto GetCommands() const noexcept -> std::span<const RHICommand> {
        return m_Commands;
    }

    /// @brief Scales a whole source mip into the intersection of the pixel rectangle and the target mip.
    auto Blit(RHITextureView Source, RHITextureView Target, Rect<Uint64> Region) -> void;

    /// @brief Blits a whole source mip into a region defined by ordered target edges in [0, 1].
    ///
    /// The default region covers the target mip. RHI recording rounds edges to the nearest texel boundary
    /// and skips empty pixel rectangles.
    auto BlitNormalized(RHITextureView Source,
                        RHITextureView Target,
                        Rect<Float32>  Region = {.MaxX = 1.0f, .MaxY = 1.0f}) -> void;

    /// @brief Read back a texel region of a render target into a readback's backend ring.
    auto ReadbackTexture(RHIRef<RHITexture>  Source,
                         Uint32              SrcX,
                         Uint32              SrcY,
                         RHIRef<RHIReadback> Target,
                         Uint32              SrcWidth  = 1,
                         Uint32              SrcHeight = 1) -> void;

  private:
    std::vector<RHICommand> m_Commands = {};
};

export class RHIRayTracingCommandList {
  public:
    [[nodiscard]] auto GetCommands() const noexcept -> std::span<const RHICommand> {
        return m_Commands;
    }

    auto TraceRays(Uint32 Width, Uint32 Height, Uint32 Depth = 1) -> void;

  private:
    std::vector<RHICommand> m_Commands = {};
};

} // namespace SoulEngine
