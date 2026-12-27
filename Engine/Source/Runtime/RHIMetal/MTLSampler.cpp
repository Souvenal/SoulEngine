module;

#include <Metal/Metal.hpp>

module RHIMetal.Sampler;

import Core;
import RHI;
import std;
import RHIMetal.Types;

namespace SoulEngine {

MetalSampler::MetalSampler(StringView Name, const RHISamplerDesc& Desc, NS::SharedPtr<MTL::SamplerState> Sampler)
    : RHISampler(String(Name), Desc), m_Sampler(std::move(Sampler)) {}

auto MetalSampler::GetSampler() const -> MTL::SamplerState* {
    return m_Sampler.get();
}

auto MetalSampler::Create(MTL::Device& Device, StringView Name, const RHISamplerDesc& Desc)
    -> std::expected<RHIRef<RHISampler>, ErrorMessage> {
    if (Desc.Profile == RHISamplerProfile::Unknown)
        return std::unexpected(ErrorMessage("Invalid Metal sampler"));
    auto Descriptor = NS::TransferPtr(MTL::SamplerDescriptor::alloc()->init());
    Descriptor->setSupportArgumentBuffers(true);
    Descriptor->setMinFilter(MTL::SamplerMinMagFilterLinear);
    Descriptor->setMagFilter(MTL::SamplerMinMagFilterLinear);
    Descriptor->setMipFilter(MTL::SamplerMipFilterLinear);
    Descriptor->setSAddressMode(MTL::SamplerAddressModeRepeat);
    Descriptor->setTAddressMode(MTL::SamplerAddressModeRepeat);
    Descriptor->setRAddressMode(MTL::SamplerAddressModeRepeat);
    if (Desc.Profile == RHISamplerProfile::AnisotropicRepeat)
        Descriptor->setMaxAnisotropy(16);
    auto Sampler = NS::TransferPtr(Device.newSamplerState(Descriptor.get()));
    if (!Sampler)
        return std::unexpected(ErrorMessage(Format("Metal sampler allocation failed for '{}'", Name)));
    return PublishMetalResource<RHISampler>(std::make_unique<MetalSampler>(Name, Desc, std::move(Sampler)));
}

} // namespace SoulEngine
