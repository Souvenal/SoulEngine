module;

#include <Metal/Metal.hpp>

export module RHIMetal.Types;

import Core;
import RHI;
import std;

namespace SoulEngine {

/// @brief Pair the Metal storage format with the byte stride of a tightly packed texel.
export struct MetalFormat {
    MTL::PixelFormat Format = MTL::PixelFormatInvalid;
    Uint32           Bytes  = 0;
};

/// @brief Resolve texture formats supported by Metal storage on macOS.
export [[nodiscard]] auto GetMetalFormat(RHIFormat Format) -> MetalFormat;

/// @brief Publish a fully allocated resource to the shared RHI handle.
export template <typename Base, typename T>
[[nodiscard]] auto PublishMetalResource(UPtr<T> Object) -> std::expected<RHIRef<Base>, ErrorMessage> {
    auto Ref = RHIRef<Base>::Create();
    return Ref.Publish(std::move(Object), RHIRefState::Ready).transform([&] { return Ref; });
}

} // namespace SoulEngine
