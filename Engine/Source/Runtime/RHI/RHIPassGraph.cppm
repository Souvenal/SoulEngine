export module RHI.PassGraph;

import Core;
import RHI.Command;
import RHI.Pipeline;
import RHI.Types;
import RHI.Ref;

import std;

namespace SoulEngine {

/// @brief Declared category of a Pass.
export enum class RHIPassType : Uint8 {
    Unknown = 0,
    Graphics,
    Compute,
    Transfer,
    RayTracing,
};

export struct RHIGraphicsPassPayload {
    RHIRef<RHIGraphicsPipeline> Pipeline    = nullptr;
    RHIShaderBindings           Bindings    = {};
    RHIGraphicsAttachments      Attachments = {};
    RHIGraphicsCommandList      Commands    = {};
};

export struct RHIComputePassPayload {
    RHIRef<RHIComputePipeline> Pipeline = nullptr;
    RHIShaderBindings          Bindings = {};
    RHIComputeCommandList      Commands = {};
};

export struct RHITransferPassPayload {
    RHITransferCommandList Commands = {};
};

export struct RHIRayTracingPassPayload {
    RHIRef<RHIRayTracingPipeline> Pipeline = nullptr;
    RHIShaderBindings             Bindings = {};
    RHIRayTracingCommandList      Commands = {};
};

export using RHIPassPayload =
    std::variant<RHIGraphicsPassPayload, RHIComputePassPayload, RHITransferPassPayload, RHIRayTracingPassPayload>;

/// @brief Executable pass and its destination-only resource state requirements.
export struct RHIPassNode {
    String              Name         = {};
    RHIBarrierList      Prologue     = {};
    RHIPassPayload      Payload      = {};
    /// @brief Indices of the passes this node depends on, in the owning graph.
    std::vector<Uint32> Predecessors = {};
};

/// @brief Compiled pass graph transferred from Render to RHI as part of a frame.
export struct RHIPassGraph {
    RHIPassGraph()                                           = default;
    RHIPassGraph(const RHIPassGraph&)                        = delete;
    auto operator=(const RHIPassGraph&) -> RHIPassGraph&     = delete;
    RHIPassGraph(RHIPassGraph&&) noexcept                    = default;
    auto operator=(RHIPassGraph&&) noexcept -> RHIPassGraph& = default;

    /// @brief Nodes in execution order. Every predecessor has a lower index than its dependent node.
    std::vector<RHIPassNode> Nodes = {};
};

} // namespace SoulEngine
