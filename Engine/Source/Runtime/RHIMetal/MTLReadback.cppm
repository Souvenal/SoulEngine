module;

#include <Metal/Metal.hpp>

export module RHIMetal.Readback;

import Core;
import RHI;
import std;
import RHIMetal.FrameContext;

namespace SoulEngine {

/// @brief RHI writes one slot per frame. Game polls the newest completed slot under the same mutex.
export class MetalReadback final : public RHIReadback {
  public:
    /// @brief Allocate and publish a validated Metal readback.
    [[nodiscard]] static auto Create(MTL::Device& Device, StringView Name, Uint64 SizeBytes, Uint32 Count)
        -> std::expected<RHIRef<RHIReadback>, ErrorMessage>;

    /// @brief Keep each slot offset aligned for any supported color texel.
    [[nodiscard]] static auto Stride(Uint64 Size) -> Uint64;

    /// @brief Adopt a shared allocation with one extra slot for the last completed result.
    MetalReadback(StringView Name, Uint64 Size, NS::SharedPtr<MTL::Buffer> Buffer, Uint32 Count);

    /// @brief Copy the most recent complete payload while preventing slot reuse.
    [[nodiscard]] auto TryRead() const -> std::vector<std::byte> override;

    /// @brief Record a tightly packed copy and associate the destination with its submission.
    [[nodiscard]] auto Encode(MetalFrameContext& Frame, MTL::Texture* Source, const RHIReadbackTextureCmd& Copy)
        -> std::expected<void, ErrorMessage>;

  private:
    struct Slot {
        std::weak_ptr<std::promise<bool>> Feedback;
        std::shared_future<bool>          Completion;
        Uint64                            Bytes = 0;
    };
    NS::SharedPtr<MTL::Buffer> m_Buffer;
    mutable std::mutex         m_Mutex;
    std::vector<Slot>          m_Slots;
    Uint32                     m_Next = 0;
};

} // namespace SoulEngine
