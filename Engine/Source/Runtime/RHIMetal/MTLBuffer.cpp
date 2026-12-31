module;

#include <Metal/Metal.hpp>

module RHIMetal.Buffer;

import Core;
import RHI;
import std;
import RHIMetal.Types;

namespace SoulEngine {

MetalBuffer::MetalBuffer(StringView Name, const RHIBufferDesc& Desc, NS::SharedPtr<MTL::Buffer> Storage)
    : RHIBuffer(String(Name), Desc.SizeBytes, Desc.Usage, Desc.MemoryUsage, Desc.Lifetime),
      m_Storage(std::move(Storage)) {}

auto MetalBuffer::GetDeviceAddress() const noexcept -> Uint64 {
    return GetMemoryUsage() == RHIMemoryUsage::GpuOnly && GetLifetime() == RHILifetime::Persistent
               ? m_Storage->gpuAddress()
               : 0;
}

auto MetalBuffer::GetBuffer() const -> MTL::Buffer* {
    return m_Storage.get();
}

auto MetalBuffer::Create(MTL::Device& Device, StringView Name, const RHIBufferDesc& Desc)
    -> std::expected<RHIRef<RHIBuffer>, ErrorMessage> {
    if (!Desc.SizeBytes || Desc.SizeBytes > Device.maxBufferLength() || Desc.Usage == RHIBufferUsage::Unknown ||
        Desc.MemoryUsage == RHIMemoryUsage::Unknown || Desc.Lifetime == RHILifetime::Unknown)
        return std::unexpected(ErrorMessage("Invalid Metal buffer descriptor"));
    const auto Storage =
        Desc.MemoryUsage == RHIMemoryUsage::CpuToGpu ? MTL::ResourceStorageModeShared : MTL::ResourceStorageModePrivate;
    auto Buffer = NS::TransferPtr(Device.newBuffer(Desc.SizeBytes, Storage));
    if (!Buffer)
        return std::unexpected(ErrorMessage(Format("Metal buffer allocation failed for '{}'", Name)));
    return PublishMetalResource<RHIBuffer>(std::make_unique<MetalBuffer>(Name, Desc, std::move(Buffer)));
}

} // namespace SoulEngine
