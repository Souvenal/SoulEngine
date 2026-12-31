/// @file   Shader.cppm
/// @brief  Shader module — owns types describing compiled shader artifacts.
///
/// This module is the data contract between ShaderCompiler (produces) and RHI (consumes). It is deliberately
/// independent of both: the types here describe *what a compiled shader is*, not how it is compiled or bound.
///
/// ShaderReflection model
///
/// ShaderReflection is normalized here into backend-agnostic data structures.
/// ShaderCompiler extracts that reflection from native compiler APIs, while RHI/backends consume it to derive
/// pipeline resource layouts, vertex input requirements, and later binding interfaces.

export module Shader;

import Core;
import magic_enum;

import std;

namespace SoulEngine {

/// Sentinel used by shader reflection for an unbounded/runtime-sized array.
export inline constexpr Uint32 kShaderReflectionArrayUnboundedSize = std::numeric_limits<Uint32>::max();

/// @brief Canonical pipeline stage flags.
///
/// Used by the compiler to describe what stage to compile for, by the RHI to select pipeline bind points, and
/// by reflection to label entry points. Backends (Slang, Vulkan) map to/from their native stage types. Values
/// are bit flags so multi-stage sets (e.g. a graphics program's vertex+fragment) compose with operator|.
export enum class ShaderStage : Uint16 {
    Unknown       = 0,
    Vertex        = 1 << 0,
    Fragment      = 1 << 1,
    Compute       = 1 << 2,
    Hull          = 1 << 3,
    Domain        = 1 << 4,
    Geometry      = 1 << 5,
    Mesh          = 1 << 6,
    Amplification = 1 << 7,
    RayGeneration = 1 << 8,
    Intersection  = 1 << 9,
    AnyHit        = 1 << 10,
    ClosestHit    = 1 << 11,
    Miss          = 1 << 12,
    Callable      = 1 << 13,
};

/// @brief Binary target format for a linked graphics or compute program.
export enum class ShaderTarget : Uint8 { Unknown = 0, SPIRV, DXIL, MetalLib };

/// @brief Scalar types represented in shader reflection.
export enum class ShaderScalarType : Uint8 {
    Unknown = 0,

    Int8,
    Int16,
    Int32,
    Int64,

    Uint8,
    Uint16,
    Uint32,
    Uint64,

    Float16,
    Float32,
    Float64,

    Bool,
};

/// @brief Minimal resource categories supported by the first reflection pass.
///
/// The kind axis splits only where backend descriptor types differ: one texture kind serves both sampled and
/// storage bindings (the access axis below carries that direction), while constant and storage buffers stay
/// distinct because the backends type their descriptors differently.
///
/// TODO: Extend this to cover more native resource kinds once the engine needs them (texel buffers, immutable
/// samplers, combined image samplers, etc.).
export enum class ShaderResourceType : Uint8 {
    Unknown               = 0,
    ConstantBuffer        = 1,
    StorageBuffer         = 2,
    /// Texture image descriptor of any access direction (DX: SRV or UAV).
    Texture               = 3,
    Sampler               = 4,
    /// Top-level acceleration structure used for hardware ray traversal.
    AccelerationStructure = 5,
};

/// @brief Shader-declared access direction of one resource binding.
///
/// Access is an axis independent of ShaderResourceType: it comes from the shader's own declaration (Texture2D
/// vs RWTexture2D, StructuredBuffer vs RWStructuredBuffer) and travels with the binding so consumers can
/// dispatch or validate on it without re-reading the kind.
export enum class ShaderBindingAccess : Uint8 {
    Unknown   = 0,
    /// The shader only reads through this binding.
    Read      = 1,
    /// The shader may read and write through this binding.
    ReadWrite = 2,
};

/// @brief Reflected scalar/vector/matrix shape for a shader-visible value.
export struct ShaderValueType {
    ShaderScalarType ScalarType  = ShaderScalarType::Unknown;
    Uint32           RowCount    = 1;
    Uint32           ColumnCount = 1;
};

/// @brief Reflected field layout inside a constant or storage buffer.
export struct ShaderBufferMember {
    String                                 ParameterPath = {};
    ShaderValueType                        ValueType     = {};
    Uint32                                 Offset        = 0;
    Uint32                                 Size = 0; ///< Byte size of the whole field, including any array dimensions.
    Uint32                                 Stride              = 0; ///< Byte stride of the whole field type.
    /// Array dimensions from outermost to innermost, each as (element count, element stride in bytes).
    std::vector<std::pair<Uint32, Uint32>> ArrayDimensions     = {};
    /// Innermost struct fields with element-relative offsets and [] per array dimension in their paths.
    std::vector<ShaderBufferMember>        ArrayElementMembers = {};
};

/// @brief Reflected byte layout of a shader buffer value.
export struct ShaderBufferLayout {
    Uint32                          Size    = 0;
    Uint32                          Stride  = 0;
    std::vector<ShaderBufferMember> Members = {};
};

/// @brief Reflected shader-visible resource binding.
export struct ShaderBinding {
    /// Shader parameter access path, e.g. "g_frame.cb"; not a resource key or file path.
    String                            ParameterPath = {};
    Uint32                            BindingIndex  = 0;
    ShaderResourceType                Type          = ShaderResourceType::Unknown;
    /// Shader-declared access direction; samplers and acceleration structures stay Unknown.
    ShaderBindingAccess               Access        = ShaderBindingAccess::Unknown;
    Uint32                            ArrayCount    = 1;
    /// Present for constant and storage buffers with a finite reflected layout.
    std::optional<ShaderBufferLayout> BufferLayout  = std::nullopt;
};

/// @brief Reflected resource bindings in one descriptor set.
export struct ShaderBindingSet {
    Uint32                     SetIndex = 0;  ///< Set index in the compiled shader.
    std::vector<ShaderBinding> Bindings = {}; ///< Bindings in ascending binding index order.

    /// @brief Finds a resource binding by path and borrows it from this set.
    [[nodiscard]] auto FindBinding(StringView ParameterPath) const
        -> std::optional<std::reference_wrapper<const ShaderBinding>>;
};

/// @brief Reflected path and byte range of a push-constant parameter block.
export struct ShaderPushConstant {
    String ParameterPath = {};
    Uint32 Offset        = 0; ///< Byte offset in the push-constant block.
    Uint32 Size          = 0; ///< Size in bytes.
};

/// @brief Resource and push-constant bindings used by one shader stage.
///
/// Contains entry-point parameters and push constants. Global program parameters remain in
/// ShaderReflection::BindingSets because Slang does not report their per-entry-point use.
export struct ShaderStageBindings {
    ShaderStage                     Stage         = ShaderStage::Unknown;
    std::vector<ShaderBindingSet>   BindingSets   = {};
    std::vector<ShaderPushConstant> PushConstants = {};
};

/// @brief Reflected specialization constant (Slang [SpecializationConstant]).
///
/// Host code looks values up by parameter path; ConstantId only exists in reflection and the Vulkan
/// layer. Defaults reflected through Slang's signed integer getter are available when representable as Int64.
export struct ShaderSpecializationConstant {
    String               ParameterPath = {};
    Uint32               ConstantId    = 0;
    ShaderScalarType     ScalarType    = ShaderScalarType::Unknown;
    std::optional<Int64> DefaultValue  = std::nullopt;
};

/// @brief Reflected shader-side vertex attribute requirement.
///
/// This describes what the shader consumes. It intentionally does not describe how CPU-side vertex buffers
/// are packed or streamed. TODO: introduce a distinct vertex-buffer stream-layout abstraction later if
/// multi-stream, per-instance, or packed/custom vertex formats require it.
export struct ShaderVertexInputAttribute {
    String                SemanticName  = {};
    Uint32                SemanticIndex = 0;
    std::optional<Uint32> Location      = std::nullopt;
    ShaderValueType       ValueType     = {};
};

/// @brief Normalized pipeline reflection data.
export struct ShaderReflection {
    /// Pipeline-level global resource declarations, grouped by logical set.
    std::vector<ShaderBindingSet>             BindingSets             = {}; ///< Populated sets in index order.
    /// Entry-point-local resources and push constants, grouped by shader stage.
    std::vector<ShaderStageBindings>          StageBindings           = {};
    std::vector<ShaderPushConstant>           PushConstants           = {};
    std::vector<ShaderVertexInputAttribute>   VertexInputs            = {};
    std::vector<ShaderSpecializationConstant> SpecializationConstants = {};
    std::optional<Uint32>                     BindlessSpace           = std::nullopt;

    /// @brief Finds a resource binding by path and returns its set index and a borrowed const reference.
    [[nodiscard]] auto FindBinding(StringView ParameterPath) const
        -> std::optional<std::pair<Uint32, const ShaderBinding&>>;

    /// @brief Finds the unique push-constant declaration for a path.
    [[nodiscard]] auto FindPushConstant(StringView ParameterPath) const
        -> std::optional<std::reference_wrapper<const ShaderPushConstant>>;

    /// @brief Finds a specialization constant by path.
    [[nodiscard]] auto FindSpecializationConstant(StringView ParameterPath) const
        -> std::optional<std::reference_wrapper<const ShaderSpecializationConstant>>;
};

/// @brief Target-tagged shader binary shared by compiler and RHI backends.
export struct ShaderCode {
    ShaderTarget           Target = ShaderTarget::Unknown;
    std::vector<std::byte> Data   = {};
};

/// @brief Compiled shader artifact for one graphics pipeline shader combination.
export struct ShaderGraphicsProgram {
    ShaderCode       Code                   = {};
    String           VertexEntryPointName   = {};
    String           FragmentEntryPointName = {};
    ShaderReflection Reflection             = {};
};

/// @brief Compiled shader artifact for one compute pipeline.
export struct ShaderComputeProgram {
    ShaderCode       Code                  = {};
    String           ComputeEntryPointName = {};
    ShaderReflection Reflection            = {};
};

/// @brief Logical category of one ray-tracing hit group.
export enum class ShaderRayTracingHitGroupType : Uint8 {
    Unknown    = 0,
    Triangles  = 1,
    Procedural = 2,
};

/// @brief Canonical entry-point names that form one linked ray-tracing hit group.
export struct ShaderRayTracingHitGroup {
    ShaderRayTracingHitGroupType Type                       = ShaderRayTracingHitGroupType::Triangles;
    std::optional<String>        ClosestHitEntryPointName   = std::nullopt;
    std::optional<String>        AnyHitEntryPointName       = std::nullopt;
    std::optional<String>        IntersectionEntryPointName = std::nullopt;
};

/// @brief Compiled shader artifact for one linked ray-tracing pipeline program.
export struct ShaderRayTracingProgram {
    ShaderCode                            Code                        = {};
    String                                RayGenerationEntryPointName = {};
    std::vector<String>                   MissEntryPointNames         = {};
    std::vector<ShaderRayTracingHitGroup> HitGroups                   = {};
    std::vector<String>                   CallableEntryPointNames     = {};
    ShaderReflection                      Reflection                  = {};
};

} // namespace SoulEngine

namespace magic_enum::customize {
export template <>
struct enum_range<SoulEngine::ShaderStage> {
    static constexpr bool is_flags = true;
};
} // namespace magic_enum::customize
