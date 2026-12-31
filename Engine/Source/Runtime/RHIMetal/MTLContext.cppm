module;

#include <Metal/Metal.hpp>

export module RHIMetal.Context;

import Core;
import RHI;
import std;

namespace SoulEngine {

/// @brief Own the Metal 4 device and queue from RHI initialization through shutdown.
export struct MetalContext {
    NS::SharedPtr<MTL::Device>        Device;
    NS::SharedPtr<MTL4::CommandQueue> Queue;

    /// @brief Select a compatible GPU and create its submission queue together.
    [[nodiscard]] static auto Create() -> std::expected<MetalContext, ErrorMessage>;
};

} // namespace SoulEngine
