export module Renderer.EditorPasses.EntityPicking;

import Core;
import EditorTypes;
import RHI;
import RenderGraph;
import Scene;

import std;

namespace SoulEngine {

/// @brief Copy-only transfer pass that reads back the GBuffer EntityId texel at the requested pixel into a
/// readback.
///
/// The source texture's TransferSrc read supplies the ordering and layout transition. NeverPrune keeps the
/// readback side effect live.
export class EntityPickingPass {
  public:
    static constexpr StringView  Name       = "EntityPickingPass";
    static constexpr RHIPassType Type       = RHIPassType::Transfer;
    static constexpr bool        NeverPrune = true;

    struct Parameter {
        RGTextureView<RHITextureUsage::TransferSrc, RHIAccess::Read> EntityId;
        RHIRef<RHIReadback>                                          Readback = nullptr;
        PixelCoordinate                                              Pixel    = {};
    };

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHITransferCommandList, ErrorMessage> {
        const auto Source = Params.EntityId.ResolvedView();
        if (Source.Texture.GetState() == RHIRefState::Unknown || Params.Readback.GetState() == RHIRefState::Unknown)
            return std::unexpected(ErrorMessage("Entity picking pass requires a source and a readback target"));

        RHITransferCommandList Commands;
        Commands.ReadbackTexture(Source.Texture, Params.Pixel.X, Params.Pixel.Y, Params.Readback);
        return Commands;
    }
};

} // namespace SoulEngine
