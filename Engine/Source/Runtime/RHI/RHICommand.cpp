module RHI.Command;

import Core;
import RHI.Ref;
import RHI.Types;
import std;

namespace SoulEngine {

auto RHIGraphicsCommandList::SetViewport(Float32 X, Float32 Y, Float32 W, Float32 H, Float32 MinDepth, Float32 MaxDepth)
    -> void {
    m_Commands.emplace_back(RHISetViewportCmd{X, Y, W, H, MinDepth, MaxDepth});
}

auto RHIGraphicsCommandList::SetScissorRect(Int32 X, Int32 Y, Uint32 W, Uint32 H) -> void {
    m_Commands.emplace_back(RHISetScissorCmd{X, Y, W, H});
}

auto RHIGraphicsCommandList::Draw() -> void {
    m_Commands.emplace_back(RHIDrawCmd{});
}

auto RHIGraphicsCommandList::DrawIndexed(std::span<const RHIBufferView> VertexBuffers,
                                         RHIBufferView                  Indices,
                                         Uint32                         IndexCount,
                                         Uint32                         InstanceCount,
                                         Uint32                         FirstInstance) -> void {
    RHIDrawIndexedCmd Command{.Indices       = std::move(Indices),
                              .BindingCount  = static_cast<Uint32>(VertexBuffers.size()),
                              .IndexCount    = IndexCount,
                              .InstanceCount = InstanceCount,
                              .FirstInstance = FirstInstance};
    if (VertexBuffers.size() <= Command.VertexBuffers.size())
        std::ranges::copy(VertexBuffers, Command.VertexBuffers.begin());
    else
        Command.BindingCount = 0;
    m_Commands.emplace_back(std::move(Command));
}

auto RHIGraphicsCommandList::DrawIndirect(RHIRef<RHIBuffer> IndirectBuffer,
                                          Uint64            Offset,
                                          Uint32            DrawCount,
                                          Uint32            Stride) -> void {
    if (IndirectBuffer.GetState() == RHIRefState::Unknown || DrawCount == 0 || Stride < sizeof(Uint32) * 4)
        return;
    m_Commands.emplace_back(RHIDrawIndirectCmd{
        .IndirectBuffer = std::move(IndirectBuffer),
        .Offset         = Offset,
        .DrawCount      = DrawCount,
        .Stride         = Stride,
    });
}

auto RHIComputeCommandList::Dispatch(Uint32 GroupCountX, Uint32 GroupCountY, Uint32 GroupCountZ) -> void {
    if (GroupCountX == 0)
        return;
    m_Commands.emplace_back(RHIDispatchCmd{
        .GroupCountX = GroupCountX,
        .GroupCountY = GroupCountY,
        .GroupCountZ = GroupCountZ,
    });
}

auto RHITransferCommandList::Blit(RHITextureView Source, RHITextureView Target, Rect<Uint64> Region) -> void {
    if (Source.Texture.GetState() == RHIRefState::Unknown || Target.Texture.GetState() == RHIRefState::Unknown ||
        Region.MinX >= Region.MaxX || Region.MinY >= Region.MaxY)
        return;
    m_Commands.emplace_back(RHIBlitCmd{
        .Source = std::move(Source),
        .Target = std::move(Target),
        .Region = Region,
    });
}

auto RHITransferCommandList::BlitNormalized(RHITextureView Source, RHITextureView Target, Rect<Float32> Region)
    -> void {
    if (Source.Texture.GetState() == RHIRefState::Unknown || Target.Texture.GetState() == RHIRefState::Unknown)
        return;
    m_Commands.emplace_back(RHIBlitNormalizedCmd{
        .Source = std::move(Source),
        .Target = std::move(Target),
        .Region = Region,
    });
}

auto RHITransferCommandList::ReadbackTexture(
    RHIRef<RHITexture> Source, Uint32 SrcX, Uint32 SrcY, RHIRef<RHIReadback> Target, Uint32 SrcWidth, Uint32 SrcHeight)
    -> void {
    if (Source.GetState() == RHIRefState::Unknown || Target.GetState() == RHIRefState::Unknown || SrcWidth == 0 ||
        SrcHeight == 0)
        return;
    m_Commands.emplace_back(RHIReadbackTextureCmd{
        .Source    = std::move(Source),
        .SrcX      = SrcX,
        .SrcY      = SrcY,
        .SrcWidth  = SrcWidth,
        .SrcHeight = SrcHeight,
        .Target    = std::move(Target),
    });
}

auto RHIRayTracingCommandList::TraceRays(Uint32 Width, Uint32 Height, Uint32 Depth) -> void {
    m_Commands.emplace_back(RHITraceRaysCmd{
        .Width  = Width,
        .Height = Height,
        .Depth  = Depth,
    });
}

} // namespace SoulEngine
