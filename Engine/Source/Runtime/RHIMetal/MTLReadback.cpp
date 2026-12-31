module;

#include <Metal/Metal.hpp>

module RHIMetal.Readback;

import Core;
import RHI;
import std;
import RHIMetal.Types;
import RHIMetal.FrameContext;

namespace SoulEngine {

auto MetalReadback::Stride(Uint64 Size) -> Uint64 {
    return (Size + 15) & ~Uint64{15};
}

MetalReadback::MetalReadback(StringView Name, Uint64 Size, NS::SharedPtr<MTL::Buffer> Buffer, Uint32 Count)
    : RHIReadback(String(Name), Size), m_Buffer(std::move(Buffer)), m_Slots(Count) {}

auto MetalReadback::TryRead() const -> std::vector<std::byte> {
    std::scoped_lock Lock(m_Mutex);
    for (Uint32 Age = 0; Age < m_Slots.size(); ++Age) {
        const auto  Index = (m_Next + m_Slots.size() - 1 - Age) % m_Slots.size();
        const auto& Slot  = m_Slots[Index];
        if (Slot.Completion.valid() && Slot.Completion.wait_for(std::chrono::seconds(0)) == std::future_status::ready &&
            Slot.Completion.get()) {
            const auto* Bytes = static_cast<const std::byte*>(m_Buffer->contents()) + Index * Stride(GetSize());
            return {Bytes, Bytes + Slot.Bytes};
        }
    }
    return {};
}

auto MetalReadback::Encode(MetalFrameContext& Frame, MTL::Texture* Source, const RHIReadbackTextureCmd& Copy)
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

auto MetalReadback::Create(MTL::Device& Device, StringView Name, Uint64 SizeBytes, Uint32 Count)
    -> std::expected<RHIRef<RHIReadback>, ErrorMessage> {
    if (SizeBytes > Device.maxBufferLength() || MetalReadback::Stride(SizeBytes) > Device.maxBufferLength() / Count)
        return std::unexpected(ErrorMessage("Metal readback exceeds maximum allocation"));
    auto Buffer =
        NS::TransferPtr(Device.newBuffer(MetalReadback::Stride(SizeBytes) * Count, MTL::ResourceStorageModeShared));
    if (!Buffer)
        return std::unexpected(ErrorMessage("Metal readback allocation failed"));
    return PublishMetalResource<RHIReadback>(
        std::make_unique<MetalReadback>(Name, SizeBytes, std::move(Buffer), Count));
}

} // namespace SoulEngine
