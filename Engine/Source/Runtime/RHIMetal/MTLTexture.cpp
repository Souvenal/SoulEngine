module;

#include <Metal/Metal.hpp>
#include <magic_enum/magic_enum_flags.hpp>

module RHIMetal.Texture;

import Core;
import RHI;
import std;
import RHIMetal.Types;

namespace SoulEngine {

MetalTexture::MetalTexture(StringView Name, const RHITextureDesc& Desc, NS::SharedPtr<MTL::Texture> Image)
    : RHITexture(String(Name), Desc), m_Image(std::move(Image)) {}

auto MetalTexture::GetTexture() const -> MTL::Texture* {
    return m_Image.get();
}

auto MetalTexture::Create(MTL::Device& Device, StringView Name, const RHITextureDesc& Desc)
    -> std::expected<RHIRef<RHITexture>, ErrorMessage> {
    const auto Pixel = GetMetalFormat(Desc.Format);
    if (!Pixel.Bytes || !Desc.Width || !Desc.Height || !Desc.MipLevels || Desc.Width > 16384 || Desc.Height > 16384 ||
        Desc.MipLevels > std::bit_width(std::max(Desc.Width, Desc.Height)) ||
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
    auto Image = NS::TransferPtr(Device.newTexture(Descriptor.get()));
    if (!Image)
        return std::unexpected(ErrorMessage(Format("Metal texture allocation failed for '{}'", Name)));
    return PublishMetalResource<RHITexture>(std::make_unique<MetalTexture>(Name, Desc, std::move(Image)));
}

} // namespace SoulEngine
