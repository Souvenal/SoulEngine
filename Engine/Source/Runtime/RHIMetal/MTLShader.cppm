module;

#include <Metal/Metal.hpp>

export module RHIMetal.Shader;

import Core;
import RHI;
import std;
import Shader;

namespace SoulEngine {

/// @brief Reserve separate buffer ranges for reflected resources, vertex streams and implicit arguments.
export inline constexpr Uint32 MetalVertexBase = 20;
export inline constexpr Uint32 MetalHeapSlot   = 28;
export inline constexpr Uint32 MetalPushSlot   = 29;

/// @brief Keep the native function and only the bindings consumed by this entry point.
export struct MetalStage {
    /// @brief Each reflected array owns a contiguous range in one Metal resource namespace.
    struct SlotRange {
        Uint32             First;
        Uint32             Count;
        ShaderResourceType Type;
    };
    NS::SharedPtr<MTL::Function>          Function;
    std::unordered_map<String, SlotRange> Slots;
    std::vector<ShaderPushConstant>       Push;
    MTL::Size                             Threads    = {};
    bool                                  IsBindless = false;
};

/// @brief Translate the selected SPIR-V entry point and preserve the RHI parameter paths for encoding.
export [[nodiscard]] auto CompileMetalStage(MTL::Device&                               Device,
                                            std::span<const Uint32>                    Code,
                                            const String&                              Entry,
                                            ShaderStage                                Kind,
                                            const ShaderReflection&                    Reflection,
                                            std::span<const RHISpecializationConstant> Overrides,
                                            std::span<const RHIColorAttachmentState>   Colors = {})
    -> std::expected<MetalStage, ErrorMessage>;

} // namespace SoulEngine
