module;

#include <Metal/Metal.hpp>

export module RHIMetal.Binding;

import Core;
import RHI;
import std;
import Shader;
import RHIMetal.Shader;
import RHIMetal.FrameContext;

namespace SoulEngine {

/// @brief Hold device-wide descriptor indices and immutable GPU snapshots across frame submissions.
export struct MetalTextureHeap {
    mutable std::mutex                 Mutex;
    std::unordered_map<Uint64, Uint32> Indices;
    std::vector<RHIRef<RHITexture>>    Images;
    NS::SharedPtr<MTL::Buffer>         Table;

    /// @brief Append new sampled textures on RHI and invalidate the cached table on growth.
    auto Register(std::span<const RHIRef<RHITexture>> Textures) -> void;

    /// @brief Slot zero is the null handle. Frame slots retain earlier table versions.
    [[nodiscard]] auto Prepare(MTL::Device& Device) -> std::expected<void, ErrorMessage>;
};

/// @brief Apply the SPIRV-Cross slot mapping for a single stage, ignoring paths used only by other stages.
export [[nodiscard]] auto BindMetalStage(MetalFrameContext&       Frame,
                                         MTL4::ArgumentTable&     Table,
                                         const MetalStage&        Stage,
                                         const RHIShaderBindings& Bindings,
                                         MetalTextureHeap&        Heap) -> std::expected<void, ErrorMessage>;

} // namespace SoulEngine
