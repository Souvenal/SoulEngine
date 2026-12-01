module;

// magic_enum::enum_flags_test is not exported by the v0.9.8 module.
#include <magic_enum/magic_enum_flags.hpp>

module RHIVulkan.Types;

import vulkan;

import Core;
import RHI;
import Shader;
import std;

import RHIVulkan.Capability;
import magic_enum;

namespace SoulEngine {

auto AllocateVulkanObjectId() -> VulkanObjectId {
    static std::atomic<VulkanObjectId> NextId{1};
    return NextId.fetch_add(1, std::memory_order_relaxed);
}

auto ToVkFormat(RHIFormat Fmt) -> vk::Format {
    switch (Fmt) {
    case RHIFormat::R8_UNORM:
        return vk::Format::eR8Unorm;
    case RHIFormat::R8G8_UNORM:
        return vk::Format::eR8G8Unorm;
    case RHIFormat::R8G8B8A8_UNORM:
        return vk::Format::eR8G8B8A8Unorm;
    case RHIFormat::B8G8R8A8_UNORM:
        return vk::Format::eB8G8R8A8Unorm;
    case RHIFormat::R8G8B8A8_SRGB:
        return vk::Format::eR8G8B8A8Srgb;
    case RHIFormat::B8G8R8A8_SRGB:
        return vk::Format::eB8G8R8A8Srgb;
    case RHIFormat::D32_SFLOAT:
        return vk::Format::eD32Sfloat;
    case RHIFormat::D24_UNORM_S8_UINT:
        return vk::Format::eD24UnormS8Uint;
    case RHIFormat::D32_SFLOAT_S8_UINT:
        return vk::Format::eD32SfloatS8Uint;
    case RHIFormat::R16G16B16A16_SFLOAT:
        return vk::Format::eR16G16B16A16Sfloat;
    case RHIFormat::R32G32B32A32_SFLOAT:
        return vk::Format::eR32G32B32A32Sfloat;
    case RHIFormat::R32G32B32_SFLOAT:
        return vk::Format::eR32G32B32Sfloat;
    case RHIFormat::R32G32_SFLOAT:
        return vk::Format::eR32G32Sfloat;
    case RHIFormat::R32_SFLOAT:
        return vk::Format::eR32Sfloat;
    case RHIFormat::R32_UINT:
        return vk::Format::eR32Uint;
    default:
        return vk::Format::eUndefined;
    }
}

auto ToRHIFormat(vk::Format Format) -> RHIFormat {
    if (Format != vk::Format::eUndefined)
        for (const auto Candidate : magic_enum::enum_values<RHIFormat>())
            if (ToVkFormat(Candidate) == Format)
                return Candidate;
    return RHIFormat::Unknown;
}

auto ToVkVertexFormat(const ShaderValueType& ValueType) -> vk::Format {
    if (ValueType.RowCount != 1 || ValueType.ColumnCount == 0 || ValueType.ColumnCount > 4)
        return vk::Format::eUndefined;

    // A scalar and its vector forms share a numeric type and differ in component count.
    constexpr std::array FloatFormats{vk::Format::eR32Sfloat,
                                      vk::Format::eR32G32Sfloat,
                                      vk::Format::eR32G32B32Sfloat,
                                      vk::Format::eR32G32B32A32Sfloat};
    constexpr std::array IntFormats{
        vk::Format::eR32Sint, vk::Format::eR32G32Sint, vk::Format::eR32G32B32Sint, vk::Format::eR32G32B32A32Sint};
    constexpr std::array UintFormats{
        vk::Format::eR32Uint, vk::Format::eR32G32Uint, vk::Format::eR32G32B32Uint, vk::Format::eR32G32B32A32Uint};

    const auto Index = ValueType.ColumnCount - 1;
    switch (ValueType.ScalarType) {
    case ShaderScalarType::Float32:
        return FloatFormats[Index];
    case ShaderScalarType::Int32:
        return IntFormats[Index];
    case ShaderScalarType::Uint32:
        return UintFormats[Index];
    default:
        return vk::Format::eUndefined;
    }
}

auto ToVkBufferAccess(RHIBufferUsage Usage, RHIAccess Access) -> vk::AccessFlags2 {
    const bool R   = magic_enum::enum_flags_test(Access, RHIAccess::Read);
    const bool W   = magic_enum::enum_flags_test(Access, RHIAccess::Write);
    auto       Out = vk::AccessFlags2{};
    if (magic_enum::enum_flags_test(Usage, RHIBufferUsage::Vertex))
        Out |= vk::AccessFlagBits2::eVertexAttributeRead;
    if (magic_enum::enum_flags_test(Usage, RHIBufferUsage::Index))
        Out |= vk::AccessFlagBits2::eIndexRead;
    if (magic_enum::enum_flags_test(Usage, RHIBufferUsage::Constant))
        Out |= vk::AccessFlagBits2::eUniformRead;
    if (magic_enum::enum_flags_test(Usage, RHIBufferUsage::Storage))
        Out |= (R ? vk::AccessFlagBits2::eShaderStorageRead : vk::AccessFlags2{}) |
               (W ? vk::AccessFlagBits2::eShaderStorageWrite : vk::AccessFlags2{});
    if (magic_enum::enum_flags_test(Usage, RHIBufferUsage::Indirect))
        Out |= vk::AccessFlagBits2::eIndirectCommandRead;
    if (magic_enum::enum_flags_test(Usage, RHIBufferUsage::TransferSrc))
        Out |= vk::AccessFlagBits2::eTransferRead;
    if (magic_enum::enum_flags_test(Usage, RHIBufferUsage::TransferDst))
        Out |= vk::AccessFlagBits2::eTransferWrite;
    // Geometry inputs feed acceleration-structure builds (ToVkBufferUsage adds the matching usage bit
    // unconditionally when ray tracing is available).
    if ((magic_enum::enum_flags_test(Usage, RHIBufferUsage::Vertex) ||
         magic_enum::enum_flags_test(Usage, RHIBufferUsage::Index)) &&
        VulkanCapability::Get().IsRayTracingAvailable())
        Out |= vk::AccessFlagBits2::eAccelerationStructureReadKHR;
    return Out;
}

auto ToVkTextureAccess(RHITextureUsage Usage, RHIAccess Access) -> vk::AccessFlags2 {
    const bool R   = magic_enum::enum_flags_test(Access, RHIAccess::Read);
    const bool W   = magic_enum::enum_flags_test(Access, RHIAccess::Write);
    auto       Out = vk::AccessFlags2{};
    if (magic_enum::enum_flags_test(Usage, RHITextureUsage::RenderTarget))
        Out |= (R ? vk::AccessFlagBits2::eColorAttachmentRead : vk::AccessFlags2{}) |
               (W ? vk::AccessFlagBits2::eColorAttachmentWrite : vk::AccessFlags2{});
    if (magic_enum::enum_flags_test(Usage, RHITextureUsage::DepthStencil))
        Out |= vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
    if (magic_enum::enum_flags_test(Usage, RHITextureUsage::Storage))
        Out |= (R ? vk::AccessFlagBits2::eShaderStorageRead : vk::AccessFlags2{}) |
               (W ? vk::AccessFlagBits2::eShaderStorageWrite : vk::AccessFlags2{});
    if (magic_enum::enum_flags_test(Usage, RHITextureUsage::Sampled))
        Out |= vk::AccessFlagBits2::eShaderSampledRead;
    if (magic_enum::enum_flags_test(Usage, RHITextureUsage::TransferSrc))
        Out |= vk::AccessFlagBits2::eTransferRead;
    if (magic_enum::enum_flags_test(Usage, RHITextureUsage::TransferDst))
        Out |= vk::AccessFlagBits2::eTransferWrite;
    return Out;
}

auto ToVkImageLayout(RHITextureUsage Usage, RHIAccess Access) -> vk::ImageLayout {
    const auto Bits = static_cast<Uint32>(Usage);
    if (Bits == 0)
        return vk::ImageLayout::eUndefined;
    if ((Bits & (Bits - 1)) != 0 || magic_enum::enum_flags_test(Usage, RHITextureUsage::Storage))
        return vk::ImageLayout::eGeneral;
    switch (Usage) {
    case RHITextureUsage::RenderTarget:
        return vk::ImageLayout::eColorAttachmentOptimal;
    case RHITextureUsage::DepthStencil:
        return magic_enum::enum_flags_test(Access, RHIAccess::Write) ? vk::ImageLayout::eDepthAttachmentOptimal
                                                                     : vk::ImageLayout::eDepthStencilReadOnlyOptimal;
    case RHITextureUsage::Sampled:
        return vk::ImageLayout::eShaderReadOnlyOptimal;
    case RHITextureUsage::TransferSrc:
        return vk::ImageLayout::eTransferSrcOptimal;
    case RHITextureUsage::TransferDst:
        return vk::ImageLayout::eTransferDstOptimal;
    default:
        return vk::ImageLayout::eUndefined;
    }
}

auto ToVkImageAspect(RHIFormat Fmt) -> vk::ImageAspectFlags {
    switch (Fmt) {
    case RHIFormat::D32_SFLOAT:
        return vk::ImageAspectFlagBits::eDepth;
    case RHIFormat::D32_SFLOAT_S8_UINT:
    case RHIFormat::D24_UNORM_S8_UINT:
        return vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
    default:
        return vk::ImageAspectFlagBits::eColor;
    }
}

auto ToVkPipelineStages(RHISyncStage Stage) -> vk::PipelineStageFlags2 {
    vk::PipelineStageFlags2 Result{};
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::VertexShader))
        Result |= vk::PipelineStageFlagBits2::eVertexShader;
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::FragmentShader))
        Result |= vk::PipelineStageFlagBits2::eFragmentShader;
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::ComputeShader))
        Result |= vk::PipelineStageFlagBits2::eComputeShader;
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::RayTracingShader))
        Result |= vk::PipelineStageFlagBits2::eRayTracingShaderKHR;
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::DrawIndirect))
        Result |= vk::PipelineStageFlagBits2::eDrawIndirect;
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::ColorAttachmentOutput))
        Result |= vk::PipelineStageFlagBits2::eColorAttachmentOutput;
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::EarlyFragmentTests))
        Result |= vk::PipelineStageFlagBits2::eEarlyFragmentTests;
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::LateFragmentTests))
        Result |= vk::PipelineStageFlagBits2::eLateFragmentTests;
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::AllTransfer))
        Result |= vk::PipelineStageFlagBits2::eAllTransfer;
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::Host))
        Result |= vk::PipelineStageFlagBits2::eHost;
    if (magic_enum::enum_flags_test(Stage, RHISyncStage::AllGraphics))
        Result |= vk::PipelineStageFlagBits2::eAllGraphics;
    return Result;
}

} // namespace SoulEngine
