module;

export module Renderer.EditorPasses.SelectionOutlinePass;

import Core;
import RHI;
import RenderGraph;

import std;
import ShaderCompiler;

namespace SoulEngine {

export struct SelectionOutlinePushConstants {
    Float32 ViewportWidth;
    Float32 ViewportHeight;
};

static_assert(sizeof(SelectionOutlinePushConstants) == 8);

/// @brief Blends the outline color over the lit SceneColor through the
/// selection mask.
///
/// The class IS the graph's TPass. SceneColor is the only legal fused RMW — a loadOp=Load color attachment
/// declared as Read|Write access on the view. Present is the explicit BlitToSwapchainPass downstream.
export class SelectionOutlinePass {
  public:
    static constexpr StringView  Name = "SelectionOutlinePass";
    static constexpr RHIPassType Type = RHIPassType::Graphics;

    /// @brief Describes the pipeline built asynchronously on the first required use.
    [[nodiscard]] static auto BuildPipelineRequest() -> GraphicsPipelineRequest {
        const auto ShaderPath = EnginePaths::Get().EngineShadersDirPath() / "Editor" / "SelectionOutline.slang";
        return GraphicsPipelineRequest{
            .Shader =
                {
                    .Vertex   = {.SourcePath = ShaderPath, .EntryPoint = "vertMain"},
                    .Fragment = {.SourcePath = ShaderPath, .EntryPoint = "fragMain"},
                },
            .State =
                {
                    .ColorAttachments = {{.Format = RHIFormat::B8G8R8A8_UNORM,
                                          .Blend  = {.BlendEnable         = true,
                                                     .SrcColorBlendFactor = RHIBlendFactor::SrcAlpha,
                                                     .DstColorBlendFactor = RHIBlendFactor::OneMinusSrcAlpha,
                                                     .ColorBlendOp        = RHIBlendOp::Add,
                                                     .SrcAlphaBlendFactor = RHIBlendFactor::One,
                                                     .DstAlphaBlendFactor = RHIBlendFactor::Zero,
                                                     .AlphaBlendOp        = RHIBlendOp::Add}}},
                },
        };
    }

    struct Parameter {
        /// Fused read-modify-write attachment: one internal RmwAttachment access, never a Read+Write pair.
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Read | RHIAccess::Write> SceneColor;
        RGTextureView<RHITextureUsage::Sampled, RHIAccess::Read>                         Mask;
        RHIRef<RHISampler>                                                               LinearSampler  = nullptr;
        Float32                                                                          ViewportWidth  = 0.0f;
        Float32                                                                          ViewportHeight = 0.0f;
    };

    [[nodiscard]] static auto BuildAttachments(const Parameter& Params) -> RHIGraphicsAttachments {
        return RHIGraphicsAttachments{
            .ColorAttachments =
                {
                    {.View       = Params.SceneColor.ResolvedView(),
                     .ClearValue = std::array<Float32, 4>{0.0f, 0.0f, 0.0f, 0.0f},
                     .Clear      = false},
                },
        };
    }

    [[nodiscard]] static auto BuildBindings(const Parameter& Params) -> RHIShaderBindings {
        RHIShaderBindings Bindings;
        Bindings.SetTexture("g_outline.maskTexture", Params.Mask.ResolvedView());
        Bindings.SetSampler("g_outline.sampler", RHISamplerView{.Sampler = Params.LinearSampler});
        Bindings.AddPushConstants("push",
                                  SelectionOutlinePushConstants{
                                      .ViewportWidth  = Params.ViewportWidth,
                                      .ViewportHeight = Params.ViewportHeight,
                                  });
        return Bindings;
    }

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHIGraphicsCommandList, ErrorMessage> {
        const auto  TargetView = Params.SceneColor.ResolvedView();
        const auto* Target     = TargetView.Texture.TryGet();
        if (!Target)
            return std::unexpected(ErrorMessage("Selection outline pass target is not ready"));

        RHIGraphicsCommandList Commands;
        Commands.SetViewport(
            0.0f, 0.0f, static_cast<Float32>(Target->GetWidth()), static_cast<Float32>(Target->GetHeight()));
        Commands.SetScissorRect(0, 0, Target->GetWidth(), Target->GetHeight());
        Commands.Draw({});
        return Commands;
    }
};

} // namespace SoulEngine
