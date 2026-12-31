module;

#include <Metal/Metal.hpp>

module RHIMetal.Command;

import Core;
import RHI;
import std;
import RHIMetal.FrameContext;
import RHIMetal.Binding;
import RHIMetal.Texture;
import RHIMetal.Readback;
import RHIMetal.Pipeline;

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

auto EncodeMetalCommands(MetalFrameContext&            Frame,
                         std::span<const RHIPassGraph> Graphs,
                         MetalTextureHeap&             Heap,
                         MetalBlitPipelines&           BlitPipelines,
                         const RHIRef<RHITexture>&     BackBuffer,
                         MTL::Texture*                 Drawable) -> std::expected<void, ErrorMessage> {
    const auto Resolve = [&](const RHIRef<RHITexture>& Ref) -> MTL::Texture* {
        if (Ref == BackBuffer)
            return Drawable;
        return static_cast<MetalTexture&>(*Ref).GetTexture();
    };
    for (const auto& Graph : Graphs) {
        for (const auto& Node : Graph.Nodes) {
            if (const auto* Pass = std::get_if<RHIComputePassPayload>(&Node.Payload)) {
                if (!Pass->Pipeline)
                    return std::unexpected(ErrorMessage("Metal compute pipeline is unavailable"));
                const auto& Pipeline = static_cast<const MetalComputePipeline&>(*Pass->Pipeline);
                if (auto R = Pipeline.Encode(Frame, *Pass, Heap); !R)
                    return std::unexpected(R.error().Append(Node.Name));
                continue;
            }
            if (const auto* Transfer = std::get_if<RHITransferPassPayload>(&Node.Payload)) {
                for (const auto& Command : Transfer->Commands.GetCommands()) {
                    const auto Encode = [&]<typename T>(const T& Op) -> std::expected<void, ErrorMessage> {
                        if constexpr (std::same_as<T, RHIReadbackTextureCmd> || std::same_as<T, RHIBlitCmd> ||
                                      std::same_as<T, RHIBlitNormalizedCmd>) {
                            if (!Op.Source || !Op.Target)
                                return std::unexpected(ErrorMessage("Metal transfer resources must be ready"));
                            if constexpr (std::same_as<T, RHIReadbackTextureCmd>) {
                                if (auto* Source = Resolve(Op.Source))
                                    return static_cast<MetalReadback&>(*Op.Target).Encode(Frame, Source, Op);
                            } else {
                                auto* Source = Resolve(Op.Source.Texture);
                                auto* Target = Resolve(Op.Target.Texture);
                                if (Source && Target)
                                    return EncodeMetalBlit(Frame, BlitPipelines, *Source, *Target, Op);
                            }
                            return {};
                        } else {
                            return std::unexpected(ErrorMessage("Invalid Metal transfer command"));
                        }
                    };
                    if (auto R = std::visit(Encode, Command); !R)
                        return std::unexpected(R.error().Append(Node.Name));
                }
                continue;
            }
            const auto* Pass = std::get_if<RHIGraphicsPassPayload>(&Node.Payload);
            if (!Pass)
                return std::unexpected(ErrorMessage(Format("Unsupported Metal pass '{}'", Node.Name)));
            if (!Pass->Pipeline && !Pass->Commands.GetCommands().empty())
                return std::unexpected(ErrorMessage("Metal draw requires a ready graphics pipeline"));
            const auto& Targets = Pass->Attachments;
            if (Targets.ColorAttachments.size() > 8 || (Targets.ColorAttachments.empty() && !Targets.DepthAttachment))
                return std::unexpected(ErrorMessage("Invalid Metal attachment count"));
            auto Desc          = NS::TransferPtr(MTL4::RenderPassDescriptor::alloc()->init());
            bool IsUnavailable = false;
            for (Uint32 I = 0; I < Targets.ColorAttachments.size(); ++I) {
                const auto& Target = Targets.ColorAttachments[I];
                if (!Target.View.Texture || Target.View.Range.BaseMipLevel >= Target.View.Texture->GetMipLevelCount())
                    return std::unexpected(ErrorMessage("Invalid Metal color attachment"));
                auto* Image = Resolve(Target.View.Texture);
                if (!Image) {
                    IsUnavailable = true;
                    break;
                }
                auto* Attachment = Desc->colorAttachments()->object(I);
                Attachment->setTexture(Frame.Use(Image));
                Attachment->setLevel(Target.View.Range.BaseMipLevel);
                Attachment->setLoadAction(Target.Clear ? MTL::LoadActionClear : MTL::LoadActionLoad);
                Attachment->setStoreAction(MTL::StoreActionStore);
                if (Target.Clear) {
                    if (std::holds_alternative<std::monostate>(Target.ClearValue))
                        return std::unexpected(ErrorMessage("Missing Metal color clear value"));
                    std::visit(
                        [Attachment]<typename T>(const T& Color) -> void {
                            if constexpr (!std::same_as<T, std::monostate>)
                                Attachment->setClearColor(
                                    MTL::ClearColor::Make(Color[0], Color[1], Color[2], Color[3]));
                        },
                        Target.ClearValue);
                }
            }
            // Skip presentation work when the window temporarily has no drawable.
            if (IsUnavailable)
                continue;
            if (const auto& Depth = Targets.DepthAttachment) {
                if (!Depth->View.Texture || Depth->View.Texture == BackBuffer ||
                    Depth->View.Range.BaseMipLevel >= Depth->View.Texture->GetMipLevelCount())
                    return std::unexpected(ErrorMessage("Invalid Metal depth attachment"));
                auto* Attachment = Desc->depthAttachment();
                Attachment->setTexture(Frame.Use(Resolve(Depth->View.Texture)));
                Attachment->setLevel(Depth->View.Range.BaseMipLevel);
                Attachment->setLoadAction(Depth->Clear ? MTL::LoadActionClear : MTL::LoadActionLoad);
                Attachment->setStoreAction(MTL::StoreActionStore);
                Attachment->setClearDepth(Depth->ClearValue.Depth);
            }
            auto* Encoder = Frame.Command->renderCommandEncoder(Desc.get());
            if (!Encoder)
                return std::unexpected(ErrorMessage("Failed to begin Metal render pass"));
            SynchronizeMetal(*Encoder, MTL::StageVertex | MTL::StageFragment);
            std::expected<void, ErrorMessage> Encoded;
            if (Pass->Pipeline)
                Encoded = static_cast<const MetalGraphicsPipeline&>(*Pass->Pipeline)
                              .Encode(Frame, *Encoder, *Pass, Node.Prologue, Heap);
            Encoder->endEncoding();
            if (!Encoded)
                return std::unexpected(Encoded.error().Append(Node.Name));
        }
    }
    return {};
}

} // namespace SoulEngine
