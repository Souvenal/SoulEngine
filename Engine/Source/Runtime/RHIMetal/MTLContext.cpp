module;

#include <Metal/Metal.hpp>

module RHIMetal.Context;

import Core;
import RHI;
import std;

namespace SoulEngine {

auto MetalContext::Create() -> std::expected<MetalContext, ErrorMessage> {
    auto Device = NS::TransferPtr(MTL::CreateSystemDefaultDevice());
    if (!Device)
        return std::unexpected(ErrorMessage("Metal could not acquire the default device"));
    if (!__builtin_available(macOS 26.0, *))
        return std::unexpected(ErrorMessage("Native Metal requires macOS 26"));
    if (!Device->supportsFamily(MTL::GPUFamilyMetal4))
        return std::unexpected(ErrorMessage("Native Metal requires macOS 26 and a Metal 4 GPU"));
    auto Queue = NS::TransferPtr(Device->newMTL4CommandQueue());
    if (!Queue)
        return std::unexpected(ErrorMessage("Metal could not create a command queue"));
    return MetalContext{.Device = std::move(Device), .Queue = std::move(Queue)};
}

} // namespace SoulEngine
