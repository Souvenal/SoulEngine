module;

#include <Metal/Metal.hpp>

module RHIMetal.RenderDevice:Blit;

import Core;
import RHI;
import std;
import RHIMetal.FrameContext;

namespace SoulEngine {

/// @brief Build a nearest-filter blit pipeline for one destination color format.
[[nodiscard]] auto CreateBlitPipeline(MTL::Device& Device, MTL::PixelFormat Format)
    -> std::expected<NS::SharedPtr<MTL::RenderPipelineState>, ErrorMessage> {
    // A render pass handles scale and format conversion, including RGBA to a BGRA drawable.
    constexpr auto Source = R"metal(
#include <metal_stdlib>
using namespace metal;
struct Vertex { float4 position [[position]]; float2 uv; };
vertex Vertex blitVertex(uint i [[vertex_id]]) {
    float2 uv = float2((i << 1) & 2, i & 2);
    return {float4(uv * float2(2, -2) + float2(-1, 1), 0, 1), uv};
}
fragment float4 blitFragment(Vertex v [[stage_in]], texture2d<float> source [[texture(0)]],
                             constant uint& mip [[buffer(0)]]) {
    constexpr sampler nearestFilter(coord::normalized, address::clamp_to_edge, filter::nearest, mip_filter::nearest);
    return source.sample(nearestFilter, v.uv, level(float(mip)));
}
)metal";
    NS::Error*     Error  = nullptr;
    auto           Library =
        NS::TransferPtr(Device.newLibrary(NS::String::string(Source, NS::UTF8StringEncoding), nullptr, &Error));
    if (!Library)
        return std::unexpected(
            ErrorMessage(Error ? Error->localizedDescription()->utf8String() : "Metal blit compilation failed"));
    auto Vertex     = NS::TransferPtr(Library->newFunction(NS::String::string("blitVertex", NS::UTF8StringEncoding)));
    auto Fragment   = NS::TransferPtr(Library->newFunction(NS::String::string("blitFragment", NS::UTF8StringEncoding)));
    auto Descriptor = NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
    Descriptor->setVertexFunction(Vertex.get());
    Descriptor->setFragmentFunction(Fragment.get());
    Descriptor->colorAttachments()->object(0)->setPixelFormat(Format);
    auto Pipeline = NS::TransferPtr(Device.newRenderPipelineState(Descriptor.get(), &Error));
    if (!Pipeline)
        return std::unexpected(
            ErrorMessage(Error ? Error->localizedDescription()->utf8String() : "Metal blit compilation failed"));
    return Pipeline;
}

/// @brief Cache immutable pipelines per device on the RHI thread.
using MetalBlitPipelines = std::unordered_map<MTL::PixelFormat, NS::SharedPtr<MTL::RenderPipelineState>>;

/// @brief Resolve the destination at encoding time against the actual drawable or mip size.
template <typename T>
[[nodiscard]] auto EncodeMetalBlit(
    MetalFrameContext& Frame, MetalBlitPipelines& Pipelines, MTL::Texture& Source, MTL::Texture& Target, const T& Blit)
    -> std::expected<void, ErrorMessage> {
    const auto SrcMip = Blit.Source.Range.BaseMipLevel;
    const auto DstMip = Blit.Target.Range.BaseMipLevel;
    if (&Source == &Target || SrcMip >= Source.mipmapLevelCount() || DstMip >= Target.mipmapLevelCount())
        return std::unexpected(ErrorMessage("Invalid Metal blit subresources"));
    if (Source.pixelFormat() == MTL::PixelFormatR32Uint || Target.pixelFormat() == MTL::PixelFormatR32Uint ||
        !(Source.usage() & MTL::TextureUsageShaderRead) || !(Target.usage() & MTL::TextureUsageRenderTarget))
        return std::unexpected(
            ErrorMessage("Metal blit requires a sampleable color source and renderable color target"));
    const Uint64 Width  = std::max<Uint64>(1, Target.width() >> DstMip);
    const Uint64 Height = std::max<Uint64>(1, Target.height() >> DstMip);
    const auto&  Region = Blit.Region;
    Rect<Uint64> Pixels;
    if constexpr (std::same_as<T, RHIBlitNormalizedCmd>) {
        if (!(0 <= Region.MinX && Region.MinX < Region.MaxX && Region.MaxX <= 1 && 0 <= Region.MinY &&
              Region.MinY < Region.MaxY && Region.MaxY <= 1))
            return std::unexpected(ErrorMessage("Metal blit requires ordered normalized edges in [0, 1]"));
        Pixels = {.MinX = Uint64(std::round(Float64(Region.MinX) * Width)),
                  .MinY = Uint64(std::round(Float64(Region.MinY) * Height)),
                  .MaxX = Uint64(std::round(Float64(Region.MaxX) * Width)),
                  .MaxY = Uint64(std::round(Float64(Region.MaxY) * Height))};
    } else {
        Pixels      = Region;
        Pixels.MaxX = std::min(Width, Pixels.MaxX);
        Pixels.MaxY = std::min(Height, Pixels.MaxY);
    }
    if (Pixels.MinX >= Pixels.MaxX || Pixels.MinY >= Pixels.MaxY)
        return {};

    auto& Pipeline = Pipelines[Target.pixelFormat()];
    if (!Pipeline) {
        auto Created = CreateBlitPipeline(*Frame.Command->device(), Target.pixelFormat());
        if (!Created)
            return std::unexpected(Created.error().Append("Metal blit pipeline creation failed"));
        Pipeline = std::move(*Created);
    }
    // Preserve pixels outside a partial blit. Full coverage can discard previous contents.
    auto  Desc  = NS::TransferPtr(MTL4::RenderPassDescriptor::alloc()->init());
    auto* Color = Desc->colorAttachments()->object(0);
    Color->setTexture(Frame.Use(&Target));
    Color->setLevel(DstMip);
    const bool Full = Pixels.MinX == 0 && Pixels.MinY == 0 && Pixels.MaxX == Width && Pixels.MaxY == Height;
    Color->setLoadAction(Full ? MTL::LoadActionDontCare : MTL::LoadActionLoad);
    Color->setStoreAction(MTL::StoreActionStore);
    Frame.Fragment->setTexture(Frame.Use(&Source)->gpuResourceID(), 0);
    if (!Frame.SetBytes(*Frame.Fragment.get(), 0, &SrcMip, sizeof(SrcMip)))
        return std::unexpected(ErrorMessage("Metal blit constants unavailable"));
    auto* Encoder = Frame.Command->renderCommandEncoder(Desc.get());
    if (!Encoder)
        return std::unexpected(ErrorMessage("Failed to create Metal blit render encoder"));
    SynchronizeMetal(*Encoder, MTL::StageFragment);
    Encoder->setRenderPipelineState(Pipeline.get());
    Encoder->setViewport(MTL::Viewport{Float64(Pixels.MinX),
                                       Float64(Pixels.MinY),
                                       Float64(Pixels.MaxX - Pixels.MinX),
                                       Float64(Pixels.MaxY - Pixels.MinY),
                                       0,
                                       1});
    Encoder->setArgumentTable(Frame.Fragment.get(), MTL::RenderStageFragment);
    Encoder->drawPrimitives(MTL::PrimitiveTypeTriangle, NS::UInteger{0}, 3);
    Encoder->endEncoding();
    return {};
}

} // namespace SoulEngine
