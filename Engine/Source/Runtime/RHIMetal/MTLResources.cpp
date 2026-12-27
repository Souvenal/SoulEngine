module;

#include <Metal/Metal.hpp>

module RHIMetal.RenderDevice:Resources;

import Core;
import RHI;
import std;

namespace SoulEngine {

/// @brief RHI reuses each slot after receiving feedback for its previous submission.
struct MetalFrame {
    NS::SharedPtr<MTL4::CommandAllocator>              Allocator;
    NS::SharedPtr<MTL4::CommandBuffer>                 Command;
    NS::SharedPtr<MTL::ResidencySet>                   Residency;
    NS::SharedPtr<MTL4::ArgumentTable>                 Vertex, Fragment, Compute;
    std::vector<NS::SharedPtr<MTL::Allocation>>        Resources;
    std::vector<NS::SharedPtr<MTL::SamplerState>>      Samplers;
    std::vector<NS::SharedPtr<MTL::DepthStencilState>> DepthStates;
    Uint64                                             ResidentTextures = 0;
    SPtr<std::promise<bool>>                           Feedback;
    std::shared_future<bool>                           Completion;

    /// @brief Keep GPU addresses valid until submission completes.
    template <typename T>
    auto Use(T* Resource) -> T* {
        Residency->addAllocation(Resource);
        Resources.emplace_back(NS::RetainPtr(Resource));
        return Resource;
    }

    /// @brief Snapshot inline constants into GPU-addressable storage.
    [[nodiscard]] auto SetBytes(MTL4::ArgumentTable& Table, Uint32 Slot, const void* Data, Uint64 Size) -> bool {
        auto Buffer = NS::TransferPtr(Command->device()->newBuffer(Data, Size, MTL::ResourceStorageModeShared));
        if (!Buffer)
            return false;
        Table.setAddress(Use(Buffer.get())->gpuAddress(), Slot);
        return true;
    }
};

/// @brief Order consumers against previous work on the same queue, including earlier frames.
auto SynchronizeMetal(MTL4::CommandEncoder& Encoder, MTL::Stages Consumers) -> void {
    const auto Producers = MTL::StageBlit | MTL::StageDispatch | MTL::StageVertex | MTL::StageFragment;
    Encoder.barrierAfterQueueStages(Producers, Consumers, MTL4::VisibilityOptionDevice);
}

/// @brief Pair the Metal storage format with the byte stride of a tightly packed texel.
struct MetalFormat {
    MTL::PixelFormat Format = MTL::PixelFormatInvalid;
    Uint32           Bytes  = 0;
};

/// @brief Resolve texture formats supported by Metal storage on macOS.
[[nodiscard]] auto GetMetalFormat(RHIFormat Format) -> MetalFormat {
    switch (Format) {
    case RHIFormat::R8_UNORM:
        return {MTL::PixelFormatR8Unorm, 1};
    case RHIFormat::R8G8_UNORM:
        return {MTL::PixelFormatRG8Unorm, 2};
    case RHIFormat::R8G8B8A8_UNORM:
        return {MTL::PixelFormatRGBA8Unorm, 4};
    case RHIFormat::B8G8R8A8_UNORM:
        return {MTL::PixelFormatBGRA8Unorm, 4};
    case RHIFormat::R8G8B8A8_SRGB:
        return {MTL::PixelFormatRGBA8Unorm_sRGB, 4};
    case RHIFormat::B8G8R8A8_SRGB:
        return {MTL::PixelFormatBGRA8Unorm_sRGB, 4};
    case RHIFormat::R16G16B16A16_SFLOAT:
        return {MTL::PixelFormatRGBA16Float, 8};
    case RHIFormat::R32G32B32A32_SFLOAT:
        return {MTL::PixelFormatRGBA32Float, 16};
    case RHIFormat::R32G32_SFLOAT:
        return {MTL::PixelFormatRG32Float, 8};
    case RHIFormat::R32_SFLOAT:
        return {MTL::PixelFormatR32Float, 4};
    case RHIFormat::R32_UINT:
        return {MTL::PixelFormatR32Uint, 4};
    case RHIFormat::D32_SFLOAT:
        return {MTL::PixelFormatDepth32Float, 4};
    case RHIFormat::D32_SFLOAT_S8_UINT:
        return {MTL::PixelFormatDepth32Float_Stencil8, 8};
    default:
        return {};
    }
}

/// @brief Publish a fully allocated resource to the shared RHI handle.
template <typename Base, typename T>
[[nodiscard]] auto PublishMetalResource(UPtr<T> Object) -> std::expected<RHIRef<Base>, ErrorMessage> {
    auto Ref = RHIRef<Base>::Create();
    return Ref.Publish(std::move(Object), RHIRefState::Ready).transform([&] { return Ref; });
}

/// @brief Own one Metal allocation for the lifetime of a buffer handle.
class MetalBuffer final : public RHIBuffer {
  public:
    /// @brief Adopt validated storage from CreateBuffer.
    MetalBuffer(StringView Name, const RHIBufferDesc& Desc, NS::SharedPtr<MTL::Buffer> Storage)
        : RHIBuffer(String(Name), Desc.SizeBytes, Desc.Usage, Desc.MemoryUsage, Desc.Lifetime),
          m_Storage(std::move(Storage)) {}
    /// @brief Expose persistent private addresses for geometry records.
    [[nodiscard]] auto GetDeviceAddress() const noexcept -> Uint64 override {
        return GetMemoryUsage() == RHIMemoryUsage::GpuOnly && GetLifetime() == RHILifetime::Persistent
                   ? m_Storage->gpuAddress()
                   : 0;
    }
    /// @brief Borrow the Metal object for command encoding.
    [[nodiscard]] auto GetBuffer() const -> MTL::Buffer* {
        return m_Storage.get();
    }

  private:
    NS::SharedPtr<MTL::Buffer> m_Storage;
};

/// @brief Own a device-local image from allocation through deferred deletion.
class MetalTexture final : public RHITexture {
  public:
    /// @brief Adopt the complete mip chain.
    MetalTexture(StringView Name, const RHITextureDesc& Desc, NS::SharedPtr<MTL::Texture> Image)
        : RHITexture(String(Name), Desc), m_Image(std::move(Image)) {}
    /// @brief Borrow the Metal texture for command encoding.
    [[nodiscard]] auto GetTexture() const -> MTL::Texture* {
        return m_Image.get();
    }

  private:
    NS::SharedPtr<MTL::Texture> m_Image;
};

/// @brief Keep immutable sampler state alive for shader binding.
class MetalSampler final : public RHISampler {
  public:
    /// @brief Adopt the sampler created for the requested profile.
    MetalSampler(StringView Name, const RHISamplerDesc& Desc, NS::SharedPtr<MTL::SamplerState> Sampler)
        : RHISampler(String(Name), Desc), m_Sampler(std::move(Sampler)) {}
    /// @brief Borrow the native sampler while encoding bindings.
    [[nodiscard]] auto GetSampler() const -> MTL::SamplerState* {
        return m_Sampler.get();
    }

  private:
    NS::SharedPtr<MTL::SamplerState> m_Sampler;
};

/// @brief RHI writes one slot per frame. Game polls the newest completed slot under the same mutex.
class MetalReadback final : public RHIReadback {
  public:
    /// @brief Keep each slot offset aligned for any supported color texel.
    [[nodiscard]] static auto Stride(Uint64 Size) -> Uint64 {
        return (Size + 15) & ~Uint64{15};
    }

    /// @brief Adopt a shared allocation with one extra slot for the last completed result.
    MetalReadback(StringView Name, Uint64 Size, NS::SharedPtr<MTL::Buffer> Buffer, Uint32 Count)
        : RHIReadback(String(Name), Size), m_Buffer(std::move(Buffer)), m_Slots(Count) {}

    /// @brief Copy the most recent complete payload while preventing slot reuse.
    [[nodiscard]] auto TryRead() const -> std::vector<std::byte> override {
        std::scoped_lock Lock(m_Mutex);
        for (Uint32 Age = 0; Age < m_Slots.size(); ++Age) {
            const auto  Index = (m_Next + m_Slots.size() - 1 - Age) % m_Slots.size();
            const auto& Slot  = m_Slots[Index];
            if (Slot.Completion.valid() &&
                Slot.Completion.wait_for(std::chrono::seconds(0)) == std::future_status::ready &&
                Slot.Completion.get()) {
                const auto* Bytes = static_cast<const std::byte*>(m_Buffer->contents()) + Index * Stride(GetSize());
                return {Bytes, Bytes + Slot.Bytes};
            }
        }
        return {};
    }

    /// @brief Record a tightly packed copy and associate the destination with its submission.
    [[nodiscard]] auto Encode(MetalFrame& Frame, MTL::Texture* Source, const RHIReadbackTextureCmd& Copy)
        -> std::expected<void, ErrorMessage> {
        if (!Copy.SrcWidth || !Copy.SrcHeight || Uint64(Copy.SrcX) + Copy.SrcWidth > Source->width() ||
            Uint64(Copy.SrcY) + Copy.SrcHeight > Source->height())
            return std::unexpected(ErrorMessage("Metal readback region outside source"));
        const auto Row   = Uint64(Copy.SrcWidth) * GetMetalFormat(Copy.Source->GetFormat()).Bytes;
        const auto Bytes = Row * Copy.SrcHeight;
        if (!Bytes || Bytes > GetSize())
            return std::unexpected(ErrorMessage("Metal readback exceeds slot capacity"));
        std::scoped_lock Lock(m_Mutex);
        if (m_Slots[(m_Next + m_Slots.size() - 1) % m_Slots.size()].Feedback.lock() == Frame.Feedback)
            return std::unexpected(ErrorMessage("Metal readback already written in this frame"));
        auto* Encoder = Frame.Command->computeCommandEncoder();
        if (!Encoder)
            return std::unexpected(ErrorMessage("Metal readback encoder unavailable"));
        SynchronizeMetal(*Encoder, MTL::StageBlit);
        Encoder->copyFromTexture(Frame.Use(Source),
                                 0,
                                 0,
                                 MTL::Origin::Make(Copy.SrcX, Copy.SrcY, 0),
                                 MTL::Size::Make(Copy.SrcWidth, Copy.SrcHeight, 1),
                                 Frame.Use(m_Buffer.get()),
                                 m_Next * Stride(GetSize()),
                                 Row,
                                 0);
        Encoder->endEncoding();
        m_Slots[m_Next] = {.Feedback = Frame.Feedback, .Completion = Frame.Completion, .Bytes = Bytes};
        m_Next          = (m_Next + 1) % m_Slots.size();
        return {};
    }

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
