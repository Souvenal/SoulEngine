module;

#include <Metal/Metal.hpp>

module RHIMetal.Types;

import Core;
import RHI;
import std;

namespace SoulEngine {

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

} // namespace SoulEngine
