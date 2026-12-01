module;

export module Renderer.Common.BlitToSwapchainPass;

import RenderGraph;
import Core;
import RHI;

import std;

namespace SoulEngine {

/// @brief Blits a view's final color into its viewport on the imported backbuffer.
export class BlitToSwapchainPass {
  public:
    static constexpr StringView  Name = "BlitToSwapchainPass";
    static constexpr RHIPassType Type = RHIPassType::Transfer;

    struct Parameter {
        RGTextureView<RHITextureUsage::TransferSrc, RHIAccess::Read>  Source;
        RGTextureView<RHITextureUsage::TransferDst, RHIAccess::Write> Target;
        // Destination rectangle on the swapchain, in physical pixels (the camera's Viewport).
        Rect<Uint64>                                                  Destination = {};
    };

    /// @brief Records a pixel blit for RHI to clip against the acquired backbuffer.
    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHITransferCommandList, ErrorMessage> {
        const auto SourceView = Params.Source.ResolvedView();
        const auto TargetView = Params.Target.ResolvedView();
        if (SourceView.Texture.GetState() == RHIRefState::Unknown || !TargetView)
            return std::unexpected(ErrorMessage("Presentation blit requires a source and backbuffer"));

        RHITransferCommandList Commands;
        Commands.Blit(SourceView, TargetView, Params.Destination);
        return Commands;
    }
};

} // namespace SoulEngine
