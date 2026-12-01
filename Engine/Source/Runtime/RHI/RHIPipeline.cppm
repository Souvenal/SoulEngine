module;

// Clang 22 named-modules bug: importing a module that re-exports std (Core) breaks concept lookup via the
// re-export chain; a textual <concepts> in the GMF restores visibility. Safe to drop once clang fixes concept
// re-export.
#include <concepts>

// magic_enum::enum_flags_test is not exported by the v0.9.8 module.
#include <magic_enum/magic_enum_flags.hpp>

export module RHI.Pipeline;

import Core;
export import RHI.Types;
import RHI.Ref;
import Shader;
import std;

namespace SoulEngine {

export enum class RHIPipelineType : Uint8 {
    Unknown = 0,
    Graphics,
    Compute,
    RayTracing,
};

/// @brief Owned shader parameters for one pass execution.
export class RHIShaderBindings {
  public:
    /// @brief Sets a buffer view, replacing any buffer at the same path and array index.
    auto SetBuffer(StringView ParameterPath, RHIBufferView View, Uint32 ArrayIndex = 0) -> void;

    /// @brief Sets a texture view, replacing any texture at the same path and array index.
    auto SetTexture(StringView ParameterPath, RHITextureView View, Uint32 ArrayIndex = 0) -> void;

    /// @brief Sets a sampler view, replacing any sampler at the same path and array index.
    auto SetSampler(StringView ParameterPath, RHISamplerView View, Uint32 ArrayIndex = 0) -> void;

    /// @brief Sets a TLAS view, replacing any TLAS at the same path and array index.
    auto SetTlas(StringView ParameterPath, RHITlasView View, Uint32 ArrayIndex = 0) -> void;

    /// @brief Copies the bytes of a complete push-constant parameter block.
    template <typename T>
    auto AddPushConstants(StringView ParameterPath, const T& Data) -> void {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto Bytes = std::as_bytes(std::span<const T>{&Data, 1});
        m_PushConstants.push_back({.ParameterPath = String(ParameterPath), .Data = {Bytes.begin(), Bytes.end()}});
    }

    template <typename TView>
    struct Resource {
        String ParameterPath = {};
        TView  View          = {};
        /// @brief Index zero selects the scalar slot or the first element of an array.
        Uint32 ArrayIndex    = 0;
    };

    struct PushConstant {
        String                 ParameterPath = {};
        std::vector<std::byte> Data          = {};
    };

    [[nodiscard]] auto GetBuffers() const -> std::span<const Resource<RHIBufferView>> {
        return m_Buffers;
    }

    [[nodiscard]] auto GetTextures() const -> std::span<const Resource<RHITextureView>> {
        return m_Textures;
    }

    [[nodiscard]] auto GetSamplers() const -> std::span<const Resource<RHISamplerView>> {
        return m_Samplers;
    }

    [[nodiscard]] auto GetTlas() const -> std::span<const Resource<RHITlasView>> {
        return m_Tlas;
    }

    [[nodiscard]] auto GetPushConstants() const -> std::span<const PushConstant> {
        return m_PushConstants;
    }

  private:
    std::vector<Resource<RHIBufferView>>  m_Buffers       = {};
    std::vector<Resource<RHITextureView>> m_Textures      = {};
    std::vector<Resource<RHISamplerView>> m_Samplers      = {};
    std::vector<Resource<RHITlasView>>    m_Tlas          = {};
    std::vector<PushConstant>             m_PushConstants = {};
};

// Pipeline base

/// @brief Polymorphic base for all pipeline resources.
/// Backend concrete classes (e.g. VulkanGraphicsPipeline) own native pipeline state. Higher-level owners keep
/// RHIRef instances; command lists only observe them.
export class RHIPipeline : public RHIObject {
  public:
    RHIPipeline(const RHIPipeline&)                    = delete;
    auto operator=(const RHIPipeline&) -> RHIPipeline& = delete;
    RHIPipeline(RHIPipeline&&)                         = delete;
    auto operator=(RHIPipeline&&) -> RHIPipeline&      = delete;
    virtual ~RHIPipeline()                             = default;

    [[nodiscard]] virtual auto GetType() const -> RHIPipelineType = 0;

  protected:
    explicit RHIPipeline(String Name) : RHIObject(std::move(Name)) {}
};

/// @brief Maps the host types accepted for specialization overrides to reflected scalar types.
template <typename T>
[[nodiscard]] consteval auto SpecializationScalarTypeOf() -> ShaderScalarType {
    if constexpr (std::same_as<T, bool>)
        return ShaderScalarType::Bool;
    else if constexpr (std::same_as<T, Int8>)
        return ShaderScalarType::Int8;
    else if constexpr (std::same_as<T, Uint8>)
        return ShaderScalarType::Uint8;
    else if constexpr (std::same_as<T, Int16>)
        return ShaderScalarType::Int16;
    else if constexpr (std::same_as<T, Uint16>)
        return ShaderScalarType::Uint16;
    else if constexpr (std::same_as<T, Int32>)
        return ShaderScalarType::Int32;
    else if constexpr (std::same_as<T, Uint32>)
        return ShaderScalarType::Uint32;
    else if constexpr (std::same_as<T, Int64>)
        return ShaderScalarType::Int64;
    else if constexpr (std::same_as<T, Uint64>)
        return ShaderScalarType::Uint64;
    else if constexpr (std::same_as<T, Float16>)
        return ShaderScalarType::Float16;
    else if constexpr (std::same_as<T, Float32>)
        return ShaderScalarType::Float32;
    else if constexpr (std::same_as<T, Float64>)
        return ShaderScalarType::Float64;
    return ShaderScalarType::Unknown;
}

template <typename T>
concept RHISpecializationScalar = SpecializationScalarTypeOf<T>() != ShaderScalarType::Unknown;

/// @brief One host-provided scalar specialization value identified by its reflected parameter path.
export class RHISpecializationConstant {
  public:
    /// @brief Copies the scalar's object representation into the pipeline request.
    template <RHISpecializationScalar T>
    RHISpecializationConstant(StringView ParameterPath, T Value)
        : m_ParameterPath(ParameterPath), m_ScalarType(SpecializationScalarTypeOf<T>()) {
        const auto Bytes = std::as_bytes(std::span{&Value, 1});
        m_Bytes.assign(Bytes.begin(), Bytes.end());
    }

    [[nodiscard]] auto GetParameterPath() const -> StringView {
        return m_ParameterPath;
    }

    [[nodiscard]] auto GetScalarType() const -> ShaderScalarType {
        return m_ScalarType;
    }

    /// @brief Borrows the encoded bytes for the lifetime of this value.
    [[nodiscard]] auto GetBytes() const -> std::span<const std::byte> {
        return m_Bytes;
    }

    [[nodiscard]] auto operator==(const RHISpecializationConstant&) const -> bool = default;

  private:
    String                 m_ParameterPath = {};
    ShaderScalarType       m_ScalarType    = ShaderScalarType::Unknown;
    std::vector<std::byte> m_Bytes         = {};
};

// Graphics pipeline

/// @brief Creation state for a graphics pipeline.
export struct RHIGraphicsPipelineState {
    RHIVertexInputLayoutDesc               VertexInputLayout       = {};
    RHIPrimitiveTopology                   Topology                = RHIPrimitiveTopology::TriangleList;
    RHIRasterizerState                     Rasterizer              = {};
    RHIDepthStencilState                   DepthStencil            = {};
    std::vector<RHIColorAttachmentState>   ColorAttachments        = {};
    RHIFormat                              DepthFormat             = RHIFormat::Unknown;
    /// @brief Specialization values shared by the shader stages in this pipeline.
    std::vector<RHISpecializationConstant> SpecializationConstants = {};

    /// @brief Adds a typed override for a reflected specialization constant.
    template <RHISpecializationScalar T>
    auto AddSpecializationConstant(StringView ParameterPath, T Value) -> void {
        SpecializationConstants.emplace_back(ParameterPath, Value);
    }

    [[nodiscard]] auto operator==(const RHIGraphicsPipelineState&) const -> bool = default;
};

export struct RHIGraphicsPipelineDesc {
    ShaderGraphicsProgram    Program = {};
    RHIGraphicsPipelineState State   = {};
};

export class RHIGraphicsPipeline : public RHIPipeline {
  public:
    RHIGraphicsPipeline(const RHIGraphicsPipeline&)                    = delete;
    auto operator=(const RHIGraphicsPipeline&) -> RHIGraphicsPipeline& = delete;
    RHIGraphicsPipeline(RHIGraphicsPipeline&&)                         = delete;
    auto operator=(RHIGraphicsPipeline&&) -> RHIGraphicsPipeline&      = delete;
    virtual ~RHIGraphicsPipeline()                                     = default;

    [[nodiscard]] auto GetType() const -> RHIPipelineType override {
        return RHIPipelineType::Graphics;
    }

  protected:
    explicit RHIGraphicsPipeline(String Name) : RHIPipeline(std::move(Name)) {}
};
// Compute pipeline

/// @brief Creation state for a compute pipeline.
export struct RHIComputePipelineState {
    /// @brief Specialization values shared by the shader stages in this pipeline.
    std::vector<RHISpecializationConstant> SpecializationConstants = {};

    /// @brief Adds a typed override for a reflected specialization constant.
    template <RHISpecializationScalar T>
    auto AddSpecializationConstant(StringView ParameterPath, T Value) -> void {
        SpecializationConstants.emplace_back(ParameterPath, Value);
    }

    [[nodiscard]] auto operator==(const RHIComputePipelineState&) const -> bool = default;
};

export struct RHIComputePipelineDesc {
    ShaderComputeProgram    Program = {};
    RHIComputePipelineState State   = {};
};

export class RHIComputePipeline : public RHIPipeline {
  public:
    RHIComputePipeline(const RHIComputePipeline&)                    = delete;
    auto operator=(const RHIComputePipeline&) -> RHIComputePipeline& = delete;
    RHIComputePipeline(RHIComputePipeline&&)                         = delete;
    auto operator=(RHIComputePipeline&&) -> RHIComputePipeline&      = delete;
    virtual ~RHIComputePipeline()                                    = default;

    [[nodiscard]] auto GetType() const -> RHIPipelineType override {
        return RHIPipelineType::Compute;
    }

  protected:
    explicit RHIComputePipeline(String Name) : RHIPipeline(std::move(Name)) {}
};
// Ray-tracing pipeline

export enum class RHIRayTracingShaderGroupType : Uint8 {
    Unknown = 0,
    General,
    TrianglesHit,
    ProceduralHit,
};

export struct RHIRayTracingShaderGroupDesc {
    RHIRayTracingShaderGroupType Type = RHIRayTracingShaderGroupType::Unknown;

    [[nodiscard]] auto operator==(const RHIRayTracingShaderGroupDesc&) const -> bool = default;
};

/// @brief Creation state for a raytracing pipeline.
export struct RHIRayTracingPipelineState {
    /// @brief Expected group types in the compiled program, when supplied.
    std::vector<RHIRayTracingShaderGroupDesc> ShaderGroups            = {};
    Uint32                                    MaxRecursionDepth       = 1;
    /// @brief Specialization values shared by the shader stages in this pipeline.
    std::vector<RHISpecializationConstant>    SpecializationConstants = {};

    /// @brief Adds a typed override for a reflected specialization constant.
    template <RHISpecializationScalar T>
    auto AddSpecializationConstant(StringView ParameterPath, T Value) -> void {
        SpecializationConstants.emplace_back(ParameterPath, Value);
    }

    [[nodiscard]] auto operator==(const RHIRayTracingPipelineState&) const -> bool = default;
};

export struct RHIRayTracingPipelineDesc {
    ShaderRayTracingProgram    Program = {};
    RHIRayTracingPipelineState State   = {};
};

export class RHIRayTracingPipeline : public RHIPipeline {
  public:
    RHIRayTracingPipeline(const RHIRayTracingPipeline&)                    = delete;
    auto operator=(const RHIRayTracingPipeline&) -> RHIRayTracingPipeline& = delete;
    RHIRayTracingPipeline(RHIRayTracingPipeline&&)                         = delete;
    auto operator=(RHIRayTracingPipeline&&) -> RHIRayTracingPipeline&      = delete;
    virtual ~RHIRayTracingPipeline()                                       = default;

    [[nodiscard]] auto GetType() const -> RHIPipelineType override {
        return RHIPipelineType::RayTracing;
    }

  protected:
    explicit RHIRayTracingPipeline(String Name) : RHIPipeline(std::move(Name)) {}
};

} // namespace SoulEngine
