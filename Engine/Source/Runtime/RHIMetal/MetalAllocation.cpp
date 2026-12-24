module;

#undef NS_PRIVATE_IMPLEMENTATION
#undef MTL_PRIVATE_IMPLEMENTATION
#include <Metal/Metal.hpp>
#include <magic_enum/magic_enum_flags.hpp>

module RHIMetal;

import Core;
import RHI;
import std;
import :Resources;

namespace SoulEngine {

auto MetalRenderDevice::CreateBuffer(StringView Name, const RHIBufferDesc& Desc)
    -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> {
    auto* Queue = GetCommandQueue();
    if (!Queue || !Desc.SizeBytes || Desc.SizeBytes > Queue->device()->maxBufferLength() ||
        Desc.Usage == RHIBufferUsage::Unknown || Desc.MemoryUsage == RHIMemoryUsage::Unknown ||
        Desc.Lifetime == RHILifetime::Unknown)
        return std::unexpected(ErrorMessage("Invalid Metal buffer descriptor or inactive device"));
    const auto Storage =
        Desc.MemoryUsage == RHIMemoryUsage::CpuToGpu ? MTL::ResourceStorageModeShared : MTL::ResourceStorageModePrivate;
    auto Buffer = NS::TransferPtr(Queue->device()->newBuffer(Desc.SizeBytes, Storage));
    if (!Buffer)
        return std::unexpected(ErrorMessage(Format("Metal buffer allocation failed for '{}'", Name)));
    return PublishMetalResource<RHIBuffer>(std::make_unique<MetalBuffer>(Name, Desc, std::move(Buffer)));
}

auto MetalRenderDevice::CreateTexture(StringView Name, const RHITextureDesc& Desc)
    -> std::expected<RHIRef<RHITexture>, ErrorMessage> {
    const auto Pixel = GetMetalFormat(Desc.Format);
    auto*      Queue = GetCommandQueue();
    if (!Queue || !Pixel.Bytes || !Desc.Width || !Desc.Height || !Desc.MipLevels || Desc.Width > 16384 ||
        Desc.Height > 16384 || Desc.MipLevels > std::bit_width(std::max(Desc.Width, Desc.Height)) ||
        Desc.MemoryUsage != RHIMemoryUsage::GpuOnly || Desc.Usage == RHITextureUsage::None)
        return std::unexpected(ErrorMessage(Format("Invalid Metal texture descriptor for '{}'", Name)));
    const auto Has   = [&](RHITextureUsage Flag) -> bool { return magic_enum::enum_flags_test(Desc.Usage, Flag); };
    const bool Depth = Desc.Format == RHIFormat::D32_SFLOAT || Desc.Format == RHIFormat::D32_SFLOAT_S8_UINT;
    if ((Depth && (Has(RHITextureUsage::RenderTarget) || Has(RHITextureUsage::Storage))) ||
        (!Depth && Has(RHITextureUsage::DepthStencil)))
        return std::unexpected(ErrorMessage("Incompatible Metal depth texture usage"));

    // Transfer blits can sample and render when scaling or converting formats.
    MTL::TextureUsage Usage = MTL::TextureUsageUnknown;
    if (Has(RHITextureUsage::Sampled) || Has(RHITextureUsage::TransferSrc) || Has(RHITextureUsage::Storage))
        Usage |= MTL::TextureUsageShaderRead;
    if (Has(RHITextureUsage::Storage))
        Usage |= MTL::TextureUsageShaderWrite;
    if (Has(RHITextureUsage::RenderTarget) || Has(RHITextureUsage::DepthStencil) || Has(RHITextureUsage::TransferDst))
        Usage |= MTL::TextureUsageRenderTarget;
    auto Descriptor = NS::TransferPtr(MTL::TextureDescriptor::alloc()->init());
    Descriptor->setWidth(Desc.Width);
    Descriptor->setHeight(Desc.Height);
    Descriptor->setPixelFormat(Pixel.Format);
    Descriptor->setMipmapLevelCount(Desc.MipLevels);
    Descriptor->setStorageMode(MTL::StorageModePrivate);
    Descriptor->setUsage(Usage);
    auto Image = NS::TransferPtr(Queue->device()->newTexture(Descriptor.get()));
    if (!Image)
        return std::unexpected(ErrorMessage(Format("Metal texture allocation failed for '{}'", Name)));
    return PublishMetalResource<RHITexture>(std::make_unique<MetalTexture>(Name, Desc, std::move(Image)));
}

auto MetalRenderDevice::CreateSampler(StringView Name, const RHISamplerDesc& Desc)
    -> std::expected<RHIRef<RHISampler>, ErrorMessage> {
    auto* Queue = GetCommandQueue();
    if (!Queue || Desc.Profile == RHISamplerProfile::Unknown)
        return std::unexpected(ErrorMessage("Invalid Metal sampler or inactive device"));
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
    auto Sampler = NS::TransferPtr(Queue->device()->newSamplerState(Descriptor.get()));
    if (!Sampler)
        return std::unexpected(ErrorMessage(Format("Metal sampler allocation failed for '{}'", Name)));
    return PublishMetalResource<RHISampler>(std::make_unique<MetalSampler>(Name, Desc, std::move(Sampler)));
}

} // namespace SoulEngine
