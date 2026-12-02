module;

#include <stb_image.h>

module Material.Texture;

import Material.Types;
import Core;
import RHI;
import std;

namespace SoulEngine {

auto TextureDataLoader::operator()(const Path& AssetPath) const -> result_type {
    const auto NormalizedPath = AssetPath.lexically_normal();
    if (NormalizedPath.empty()) {
        LogWarning("TextureDataLoader: texture path is empty");
        return nullptr;
    }

    int   Width    = 0;
    int   Height   = 0;
    int   Channels = 0;
    auto* Pixels   = stbi_load(NormalizedPath.string().c_str(), &Width, &Height, &Channels, 4);
    if (!Pixels) {
        const char* Reason = stbi_failure_reason();
        LogWarning("TextureDataLoader: failed to decode '{}': {}",
                   NormalizedPath.string(),
                   Reason ? StringView(Reason) : StringView("unknown error"));
        return nullptr;
    }

    const auto         PixelByteCount = static_cast<std::size_t>(Width) * static_cast<std::size_t>(Height) * 4;
    std::vector<Uint8> PixelData(Pixels, Pixels + PixelByteCount);
    stbi_image_free(Pixels);

    auto&      Device = RHIRenderDevice::Get();
    const auto Create = [&]() -> std::expected<RHIRef<RHITexture>, ErrorMessage> {
        auto Texture = Device.CreateTexture(NormalizedPath.string(),
                                            RHITextureDesc{
                                                .Width       = static_cast<Uint32>(Width),
                                                .Height      = static_cast<Uint32>(Height),
                                                .Format      = RHIFormat::R8G8B8A8_UNORM,
                                                .Usage       = RHITextureUsage::Sampled,
                                                .MemoryUsage = RHIMemoryUsage::GpuOnly,
                                                .Channels    = 4,
                                            });
        if (!Texture)
            LogWarning("TextureDataLoader: failed to create RHI texture '{}': {}",
                       NormalizedPath.string(),
                       Texture.error().ToString());
        return Texture;
    };
    const auto Upload = [&](RHIRef<RHITexture> Texture) -> std::expected<RHIRef<RHITexture>, ErrorMessage> {
        auto Uploaded = Device.UploadTexture(Texture, std::as_bytes(std::span{PixelData}));
        if (!Uploaded) {
            LogWarning("TextureDataLoader: failed to upload RHI texture '{}': {}",
                       NormalizedPath.string(),
                       Uploaded.error().ToString());
            return std::unexpected(std::move(Uploaded.error()));
        }
        return Texture;
    };
    auto Result = Create().and_then(Upload).transform([&NormalizedPath](RHIRef<RHITexture>&& Texture) {
        return std::make_shared<TextureData>(TextureData{
            .AssetPath = NormalizedPath,
            .Texture   = std::move(Texture),
        });
    });
    return std::move(Result).value_or(nullptr);
}

} // namespace SoulEngine
