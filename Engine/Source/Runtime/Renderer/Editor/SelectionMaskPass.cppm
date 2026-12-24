module;

#include <hlsl++.h>

export module Renderer.EditorPasses.SelectionMaskPass;

import Core;
import Material;
import RHI;
import RenderGraph;
import Scene;

import std;
import ShaderCompiler;

namespace SoulEngine {

export class SelectionMaskPass {
  public:
    static constexpr StringView  Name = "SelectionMaskPass";
    static constexpr RHIPassType Type = RHIPassType::Graphics;

    /// @brief Describes the pipeline built asynchronously on the first required use.
    [[nodiscard]] static auto BuildPipelineRequest() -> GraphicsPipelineRequest {
        const auto ShaderPath = EnginePaths::Get().EngineShadersDirPath() / "Editor" / "SelectionMask.slang";
        return GraphicsPipelineRequest{
            .Shader =
                {
                    .Vertex   = {.SourcePath = ShaderPath, .EntryPoint = "vertMain"},
                    .Fragment = {.SourcePath = ShaderPath, .EntryPoint = "fragMain"},
                },
            .State =
                {
                    .ColorAttachments = {{.Format = RHIFormat::R8_UNORM}},
                },
        };
    }

    struct Parameter {
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write> Mask;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         SelectedInstances;
        RGBufferView<RHIBufferUsage::Indirect, RHIAccess::Read>        SelectedIndirect;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>         GeometryTable;
        /// @brief Buffers accessed through GPU addresses in the geometry table.
        std::vector<RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read, RHISyncStage::VertexShader>>
                                                                GeometryStreams = {};
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>  MaterialTable;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read> FrameBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read> ViewBuffer;
        RHIRef<RHISampler>                                      LinearSampler = nullptr;
        Uint32                                                  DrawCount     = 0;
    };

    [[nodiscard]] static auto BuildAttachments(const Parameter& Params) -> RHIGraphicsAttachments {
        return RHIGraphicsAttachments{
            .ColorAttachments =
                {
                    {.View = Params.Mask.ResolvedView(), .ClearValue = std::array<Float32, 4>{0.0f, 0.0f, 0.0f, 0.0f}},
                },
        };
    }

    [[nodiscard]] static auto BuildBindings(const Parameter& Params) -> RHIShaderBindings {
        RHIShaderBindings Bindings;
        Bindings.SetBuffer("g_selectionMaskFrameView.frame", Params.FrameBuffer.ResolvedView());
        Bindings.SetBuffer("g_selectionMaskFrameView.view", Params.ViewBuffer.ResolvedView());
        Bindings.SetSampler("g_selectionMaskFrameView.linearSampler", RHISamplerView{.Sampler = Params.LinearSampler});
        Bindings.SetBuffer("g_selectionMaskDraw.instances", Params.SelectedInstances.ResolvedView());
        Bindings.SetBuffer("g_selectionMaskDraw.geometryTable.records", Params.GeometryTable.ResolvedView());
        Bindings.SetBuffer("g_selectionMaskDraw.materials", Params.MaterialTable.ResolvedView());
        return Bindings;
    }

    [[nodiscard]] static auto Record(const Parameter& Params) -> std::expected<RHIGraphicsCommandList, ErrorMessage> {
        const auto  TargetView = Params.Mask.ResolvedView();
        const auto* Target     = TargetView.Texture.TryGet();
        if (!Target)
            return std::unexpected(ErrorMessage("Selection mask pass target is not ready"));
        const auto Indirect = Params.SelectedIndirect.ResolvedView();
        if (Indirect.Buffer.GetState() == RHIRefState::Unknown)
            return std::unexpected(ErrorMessage("Selection mask pass requires an indirect buffer"));
        if (Params.DrawCount == 0)
            return std::unexpected(ErrorMessage("Selection mask pass draw count is zero"));

        RHIGraphicsCommandList Commands;
        Commands.SetViewport(
            0.0f, 0.0f, static_cast<Float32>(Target->GetWidth()), static_cast<Float32>(Target->GetHeight()));
        Commands.SetScissorRect(0, 0, Target->GetWidth(), Target->GetHeight());
        Commands.DrawIndirect(Indirect, Params.DrawCount);
        return Commands;
    }
};

} // namespace SoulEngine
