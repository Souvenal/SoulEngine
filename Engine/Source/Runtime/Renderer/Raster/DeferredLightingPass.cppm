module;

#include <hlsl++.h>

export module Renderer.Raster.DeferredLightingPass;

import Core;
import RHI;
import RenderGraph;

import std;
import ShaderCompiler;

namespace SoulEngine {

/// @brief Deferred lighting over the GBuffer.
///
/// The class IS the graph's TPass. SceneColor is a plain color write; SelectionOutline may overblend it (load
/// RMW) and the explicit BlitToSwapchainPass presents it.
export class DeferredLightingPass {
  public:
    static constexpr StringView  Name = "DeferredLightingPass";
    static constexpr RHIPassType Type = RHIPassType::Graphics;

    /// @brief Describes the pipeline built asynchronously on the first required use.
    [[nodiscard]] static auto BuildPipelineRequest() -> GraphicsPipelineRequest {
        const auto ShaderPath = EnginePaths::Get().EngineShadersDirPath() / "Raster" / "DeferredLighting.slang";
        return GraphicsPipelineRequest{
            .Shader =
                {
                    .Vertex   = {.SourcePath = ShaderPath, .EntryPoint = "vertMain"},
                    .Fragment = {.SourcePath = ShaderPath, .EntryPoint = "fragMain"},
                },
            .State =
                {
                    .ColorAttachments = {{.Format = RHIFormat::B8G8R8A8_UNORM}},
                },
        };
    }

    struct Parameter {
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> SceneColor;
        RGTextureView<RHITextureUsage::Sampled, RHIAccess::Read>       Albedo;
        RGTextureView<RHITextureUsage::Sampled, RHIAccess::Read>       Normal;
        RGTextureView<RHITextureUsage::Sampled, RHIAccess::Read>       MaterialId;
        RGTextureView<RHITextureUsage::Sampled, RHIAccess::Read>       EntityId;
        RGTextureView<RHITextureUsage::Sampled, RHIAccess::Read>       Depth;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         MaterialBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>        FrameBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>        ViewBuffer;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         LightBuffer;
        RHIRef<RHISampler>                                             LinearSampler      = nullptr;
        RHIRef<RHISampler>                                             AnisotropicSampler = nullptr;
    };

    [[nodiscard]] static auto BuildAttachments(const Parameter& Params) -> RHIGraphicsAttachments {
        return RHIGraphicsAttachments{
            .ColorAttachments =
                {
                    {.View       = Params.SceneColor.ResolvedView(),
                     .ClearValue = std::array<Float32, 4>{0.025f, 0.035f, 0.055f, 1.0f}},
                },
        };
    }

    [[nodiscard]] static auto BuildBindings(const Parameter& Params) -> RHIShaderBindings {
        RHIShaderBindings Bindings;
        Bindings.SetTexture("g_gbuffer.albedo", Params.Albedo.ResolvedView());
        Bindings.SetTexture("g_gbuffer.normal", Params.Normal.ResolvedView());
        Bindings.SetTexture("g_gbuffer.materialId", Params.MaterialId.ResolvedView());
        Bindings.SetTexture("g_gbuffer.entityId", Params.EntityId.ResolvedView());
        Bindings.SetTexture("g_gbuffer.depth", Params.Depth.ResolvedView());
        Bindings.SetBuffer("g_deferred.frame", Params.FrameBuffer.ResolvedView());
        Bindings.SetBuffer("g_deferred.view", Params.ViewBuffer.ResolvedView());
        Bindings.SetBuffer("g_deferred.materials", Params.MaterialBuffer.ResolvedView());
        Bindings.SetBuffer("g_deferred.lights", Params.LightBuffer.ResolvedView());
        return Bindings;
    }

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHIGraphicsCommandList, ErrorMessage> {
        const auto  TargetView = Params.SceneColor.ResolvedView();
        const auto* Target     = TargetView.Texture.TryGet();
        if (!Target)
            return std::unexpected(ErrorMessage("Deferred lighting pass target is not ready"));

        RHIGraphicsCommandList Commands;
        Commands.SetViewport(
            0.0f, 0.0f, static_cast<Float32>(Target->GetWidth()), static_cast<Float32>(Target->GetHeight()));
        Commands.SetScissorRect(0, 0, Target->GetWidth(), Target->GetHeight());
        Commands.Draw({});
        return Commands;
    }
};

} // namespace SoulEngine
