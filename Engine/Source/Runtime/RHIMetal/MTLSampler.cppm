module;

#include <Metal/Metal.hpp>

export module RHIMetal.Sampler;

import Core;
import RHI;
import std;

namespace SoulEngine {

/// @brief Keep immutable sampler state alive for shader binding.
export class MetalSampler final : public RHISampler {
  public:
    /// @brief Allocate and publish a validated Metal sampler.
    [[nodiscard]] static auto Create(MTL::Device& Device, StringView Name, const RHISamplerDesc& Desc)
        -> std::expected<RHIRef<RHISampler>, ErrorMessage>;

    /// @brief Adopt the sampler created for the requested profile.
    MetalSampler(StringView Name, const RHISamplerDesc& Desc, NS::SharedPtr<MTL::SamplerState> Sampler);
    /// @brief Borrow the native sampler while encoding bindings.
    [[nodiscard]] auto GetSampler() const -> MTL::SamplerState*;

  private:
    NS::SharedPtr<MTL::SamplerState> m_Sampler;
};

} // namespace SoulEngine
