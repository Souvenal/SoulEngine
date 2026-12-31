module;

#include <Metal/Metal.hpp>

export module RHIMetal.Buffer;

import Core;
import RHI;
import std;

namespace SoulEngine {

/// @brief Own one Metal allocation for the lifetime of a buffer handle.
export class MetalBuffer final : public RHIBuffer {
  public:
    /// @brief Allocate and publish a validated Metal buffer.
    [[nodiscard]] static auto Create(MTL::Device& Device, StringView Name, const RHIBufferDesc& Desc)
        -> std::expected<RHIRef<RHIBuffer>, ErrorMessage>;

    /// @brief Adopt validated storage from CreateBuffer.
    MetalBuffer(StringView Name, const RHIBufferDesc& Desc, NS::SharedPtr<MTL::Buffer> Storage);
    /// @brief Expose persistent private addresses for geometry records.
    [[nodiscard]] auto GetDeviceAddress() const noexcept -> Uint64 override;
    /// @brief Borrow the Metal object for command encoding.
    [[nodiscard]] auto GetBuffer() const -> MTL::Buffer*;

  private:
    NS::SharedPtr<MTL::Buffer> m_Storage;
};

} // namespace SoulEngine
