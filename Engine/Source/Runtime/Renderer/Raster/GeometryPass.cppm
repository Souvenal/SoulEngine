module;

#include <hlsl++.h>

export module Renderer.Raster.GeometryPass;

import Core;
import RHI;
import RenderGraph;
import Renderer.Common.GBuffer;

import std;
import ShaderCompiler;

namespace SoulEngine {

export class GeometryPass {
  public:
    static constexpr StringView  Name = "GeometryPass";
    static constexpr RHIPassType Type = RHIPassType::Graphics;

    /// @brief Describes the pipeline built asynchronously on the first required use.
    [[nodiscard]] static auto BuildPipelineRequest() -> GraphicsPipelineRequest {
        const auto ShaderPath = EnginePaths::Get().EngineShadersDirPath() / "Raster" / "RasterGeometry.slang";
        return GraphicsPipelineRequest{
            .Shader =
                {
                    .Vertex   = {.SourcePath = ShaderPath, .EntryPoint = "vertMain"},
                    .Fragment = {.SourcePath = ShaderPath, .EntryPoint = "fragMain"},
                },
            .State =
                {
                    .ColorAttachments = {{.Format = RHIFormat::B8G8R8A8_UNORM},
                                         {.Format = RHIFormat::R16G16B16A16_SFLOAT},
                                         {.Format = RHIFormat::R32_UINT},
                                         {.Format = RHIFormat::R32_UINT}},
                    .DepthFormat      = RHIFormat::D32_SFLOAT,
                },
        };
    }

    /// @brief The pass's resource declaration.
    ///
    /// The Parameter IS the resource declaration: each view declares its role and access here; the wiring
    /// site assigns identities only. The remaining fields are passthrough (bindless table, samplers, draw
    /// count).
    struct Parameter {
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> Albedo;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> Normal;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> MaterialId;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> EntityId;
        RGTextureView<RHITextureUsage::DepthStencil, RHIAccess::Write> Depth;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         InstanceBuffer;
        RGBufferView<RHIBufferUsage::Indirect, RHIAccess::Read>        IndirectBuffer;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         GeometryBuffer;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         MaterialBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>        FrameBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>        ViewBuffer;
        RHIRef<RHISampler>                                             LinearSampler      = nullptr;
        RHIRef<RHISampler>                                             AnisotropicSampler = nullptr;
        Uint32                                                         DrawCount          = 0;
    };

    /// @brief Resolves the GBuffer attachments and clear values shared by raster geometry passes.
    template <typename PassParameter>
    [[nodiscard]] static auto BuildAttachments(const PassParameter& Params) -> RHIGraphicsAttachments {
        return RHIGraphicsAttachments{
            .ColorAttachments =
                {
                    {.View       = Params.Albedo.ResolvedView(),
                     .ClearValue = std::array<Float32, 4>{0.025f, 0.035f, 0.055f, 1.0f}},
                    {.View       = Params.Normal.ResolvedView(),
                     .ClearValue = std::array<Float32, 4>{0.0f, 0.0f, 1.0f, 1.0f}},
                    {.View       = Params.MaterialId.ResolvedView(),
                     .ClearValue = std::array<Float32, 4>{0.0f, 0.0f, 0.0f, 1.0f}},
                    {.View       = Params.EntityId.ResolvedView(),
                     .ClearValue = std::array<Uint32, 4>{GBuffer::BackgroundEntityId, 0, 0, 0}},
                },
            .DepthAttachment =
                RHIDepthAttachmentDesc{
                    .View       = Params.Depth.ResolvedView(),
                    .ClearValue = {.Depth = 1.0f, .Stencil = 0},
                },
        };
    }

    /// @brief Binds the frame, view, instance, and material data shared by raster geometry passes.
    template <typename PassParameter>
    [[nodiscard]] static auto BuildCommonBindings(const PassParameter& Params) -> RHIShaderBindings {
        RHIShaderBindings Bindings;
        Bindings.SetBuffer("g_rasterFrameView.frame", Params.FrameBuffer.ResolvedView());
        Bindings.SetBuffer("g_rasterFrameView.view", Params.ViewBuffer.ResolvedView());
        Bindings.SetSampler("g_rasterFrameView.linearSampler", RHISamplerView{.Sampler = Params.LinearSampler});
        Bindings.SetBuffer("g_rasterDraw.instances", Params.InstanceBuffer.ResolvedView());
        Bindings.SetBuffer("g_rasterDraw.materials", Params.MaterialBuffer.ResolvedView());
        return Bindings;
    }

    /// @brief Binds the shared resources and geometry address table for vertex pulling.
    [[nodiscard]] static auto BuildBindings(const Parameter& Params) -> RHIShaderBindings {
        auto Bindings = BuildCommonBindings(Params);
        Bindings.SetBuffer("g_rasterDraw.geometryTable.records", Params.GeometryBuffer.ResolvedView());
        return Bindings;
    }

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHIGraphicsCommandList, ErrorMessage> {
        const auto  TargetView = Params.Albedo.ResolvedView();
        const auto* Target     = TargetView.Texture.TryGet();
        if (!Target)
            return std::unexpected(ErrorMessage("Geometry pass target is not ready"));
        if (!Params.AnisotropicSampler)
            return std::unexpected(ErrorMessage("Geometry pass anisotropic sampler is not ready"));
        const auto Indirect = Params.IndirectBuffer.ResolvedView();
        if (Indirect.Buffer.GetState() == RHIRefState::Unknown)
            return std::unexpected(ErrorMessage("Geometry pass requires an indirect buffer"));
        if (Params.DrawCount == 0)
            return std::unexpected(ErrorMessage("Geometry pass draw count is zero"));

        RHIGraphicsCommandList Commands;
        Commands.SetViewport(
            0.0f, 0.0f, static_cast<Float32>(Target->GetWidth()), static_cast<Float32>(Target->GetHeight()));
        Commands.SetScissorRect(0, 0, Target->GetWidth(), Target->GetHeight());
        Commands.DrawIndirect(Indirect.Buffer, 0, Params.DrawCount);
        return Commands;
    }
};

} // namespace SoulEngine
