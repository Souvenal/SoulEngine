module;

#include <Metal/Metal.hpp>

export module RHIMetal.Texture;

import Core;
import RHI;
import std;

namespace SoulEngine {

/// @brief Own a device-local image from allocation through deferred deletion.
export class MetalTexture final : public RHITexture {
  public:
    /// @brief Allocate and publish a validated Metal texture.
    [[nodiscard]] static auto Create(MTL::Device& Device, StringView Name, const RHITextureDesc& Desc)
        -> std::expected<RHIRef<RHITexture>, ErrorMessage>;

    /// @brief Adopt the complete mip chain.
    MetalTexture(StringView Name, const RHITextureDesc& Desc, NS::SharedPtr<MTL::Texture> Image);
    /// @brief Borrow the Metal texture for command encoding.
    [[nodiscard]] auto GetTexture() const -> MTL::Texture*;

  private:
    NS::SharedPtr<MTL::Texture> m_Image;
};

} // namespace SoulEngine
