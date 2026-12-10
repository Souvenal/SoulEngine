module;

// magic_enum::enum_flags_test is not exported by the v0.9.8 module.
#include <magic_enum/magic_enum_flags.hpp>

module RenderGraph.SyncPlan;

import RenderGraph.Types;
import Core;
import RHI;

import magic_enum;
import std;

namespace SoulEngine {

[[nodiscard]] auto InferStage(RHIBufferUsage Usage) -> RHISyncStage {
    switch (Usage) {
    case RHIBufferUsage::Vertex:
    case RHIBufferUsage::Index:
        return RHISyncStage::VertexInput;
    case RHIBufferUsage::Indirect:
        return RHISyncStage::DrawIndirect;
    case RHIBufferUsage::TransferSrc:
        return RHISyncStage::AllTransfer;
    default:
        return RHISyncStage::None;
    }
}

[[nodiscard]] auto InferStage(RHITextureUsage Usage) -> RHISyncStage {
    switch (Usage) {
    case RHITextureUsage::RenderTarget:
        return RHISyncStage::ColorAttachmentOutput;
    case RHITextureUsage::DepthStencil:
        // Depth attachment writes, including the final store operation, may occur in either fragment-test
        // stage. This is synchronization coverage, not a request to force Early-Z or Late-Z execution.
        return RHISyncStage::EarlyFragmentTests | RHISyncStage::LateFragmentTests;
    case RHITextureUsage::TransferSrc:
    case RHITextureUsage::TransferDst:
        return RHISyncStage::AllTransfer;
    default:
        return RHISyncStage::None;
    }
}

// The backend maps the view's (Usage, Access) to its native access mask and image layout at emission.
// The declared direction translates faithfully: a shader that read-modify-writes (atomic append, counters)
// declares Read|Write on the view.
[[nodiscard]] auto BuildPassPrologue(const RGPassNode& Node, const std::vector<RGResourceEntry>& Resources)
    -> RHIBarrierList {
    RHIBarrierList Prologue     = {};
    const auto     ResolveStage = [&](const auto& Decl) -> RHISyncStage {
        if (Decl.Stage != RHISyncStage::None)
            return Decl.Stage;
        const auto InferredStage = InferStage(Decl.Usage);
        return InferredStage == RHISyncStage::None ? Node.DefaultStage : InferredStage;
    };

    const auto AddBuffer = [&](const RGBufferViewDeclaration& Decl) {
        const auto& Resource = Resources[Decl.Buffer.Index];
        const auto* Prop     = std::get_if<RGBufferProp>(&Resource.Prop);
        if (!Prop)
            return;
        if (magic_enum::enum_flags_test(Decl.Usage, RHIBufferUsage::Constant) ||
            magic_enum::enum_flags_test(Decl.Usage, RHIBufferUsage::TransferDst))
            return; // uniform-belt buffers are covered by the host-write
                    // visibility barrier; copy-dst targets are readback buffers
        const auto Stage = ResolveStage(Decl);
        for (auto& T : Prologue.Buffers) {
            if (T.View.Buffer == Prop->Resolved) {
                T.View.Usage  = T.View.Usage | Decl.Usage;
                T.View.Access = T.View.Access | Decl.Access;
                T.Stage       = T.Stage | Stage;
                return;
            }
        }
        Prologue.Buffers.push_back(
            {.View = {.Buffer = Prop->Resolved, .Access = Decl.Access, .Usage = Decl.Usage}, .Stage = Stage});
    };
    const auto AddTexture = [&](const RGTextureViewDeclaration& Decl) {
        const auto& Resource = Resources[Decl.Texture.Index];
        const auto* Prop     = std::get_if<RGTextureProp>(&Resource.Prop);
        if (!Prop)
            return;
        const auto Stage = ResolveStage(Decl);
        for (auto& T : Prologue.Textures) {
            if (T.View.Texture == Prop->Resolved && T.View.Range.BaseMipLevel == Decl.Range.BaseMipLevel &&
                T.View.Range.MipLevelCount == Decl.Range.MipLevelCount) {
                T.View.Usage  = T.View.Usage | Decl.Usage;
                T.View.Access = T.View.Access | Decl.Access;
                T.Stage       = T.Stage | Stage;
                return;
            }
        }
        Prologue.Textures.push_back(
            {.View  = {.Texture = Prop->Resolved, .Access = Decl.Access, .Usage = Decl.Usage, .Range = Decl.Range},
             .Stage = Stage});
    };

    for (const auto& Decl : Node.Buffers)
        AddBuffer(Decl);
    for (const auto& Decl : Node.Textures)
        AddTexture(Decl);
    return Prologue;
}

} // namespace SoulEngine
