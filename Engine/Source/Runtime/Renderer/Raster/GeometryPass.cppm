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
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write>       Albedo;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write>       Normal;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write>       MaterialId;
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write>       EntityId;
        RGTextureView<RHITextureUsage::DepthStencil, RHIAccess::Write>       Depth;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>               InstanceBuffer;
        std::vector<RGBufferView<RHIBufferUsage::Indirect, RHIAccess::Read>> IndirectBuffers = {};
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>               GeometryBuffer;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>               MaterialBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>              FrameBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>              ViewBuffer;
        std::vector<RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>>  AttributeBuffers   = {};
        std::vector<RGBufferView<RHIBufferUsage::Index, RHIAccess::Read>>    IndexBuffers       = {};
        RHIRef<RHISampler>                                                   LinearSampler      = nullptr;
        RHIRef<RHISampler>                                                   AnisotropicSampler = nullptr;
        Uint32                                                               DrawCount          = 0;
    };

    [[nodiscard]] static auto BuildAttachments(const Parameter& Params) -> RHIGraphicsAttachments {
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

    [[nodiscard]] static auto BuildBindings(const Parameter& Params) -> RHIShaderBindings {
        RHIShaderBindings Bindings;
        Bindings.SetBuffer("g_rasterFrameView.frame", Params.FrameBuffer.ResolvedView());
        Bindings.SetBuffer("g_rasterFrameView.view", Params.ViewBuffer.ResolvedView());
        Bindings.SetSampler("g_rasterFrameView.linearSampler", RHISamplerView{.Sampler = Params.LinearSampler});
        Bindings.SetBuffer("g_rasterDraw.instances", Params.InstanceBuffer.ResolvedView());
        Bindings.SetBuffer("g_rasterDraw.geometryTable.records", Params.GeometryBuffer.ResolvedView());
        Bindings.SetBuffer("g_rasterDraw.materials", Params.MaterialBuffer.ResolvedView());
        return Bindings;
    }

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHIGraphicsCommandList, ErrorMessage> {
        const auto  TargetView = Params.Albedo.ResolvedView();
        const auto* Target     = TargetView.Texture.TryGet();
        if (!Target)
            return std::unexpected(ErrorMessage("Geometry pass target is not ready"));
        if (!Params.AnisotropicSampler)
            return std::unexpected(ErrorMessage("Geometry pass anisotropic sampler is not ready"));
        if (Params.DrawCount == 0 || Params.IndirectBuffers.size() != Params.DrawCount ||
            Params.IndexBuffers.size() != Params.DrawCount)
            return std::unexpected(ErrorMessage("Geometry pass requires one index and indirect view per draw slot"));

        RHIGraphicsCommandList Commands;
        Commands.SetViewport(
            0.0f, 0.0f, static_cast<Float32>(Target->GetWidth()), static_cast<Float32>(Target->GetHeight()));
        Commands.SetScissorRect(0, 0, Target->GetWidth(), Target->GetHeight());
        // Each slot retains the index buffer of its geometry and the corresponding GPU-written command.
        for (Uint32 Slot = 0; Slot < Params.DrawCount; ++Slot)
            Commands.DrawIndexedIndirect(
                {}, Params.IndexBuffers[Slot].ResolvedView(), Params.IndirectBuffers[Slot].ResolvedView());
        return Commands;
    }
};

} // namespace SoulEngine
