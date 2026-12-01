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
        RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Write>       Mask;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>               SelectedInstances;
        std::vector<RGBufferView<RHIBufferUsage::Indirect, RHIAccess::Read>> SelectedIndirectBuffers = {};
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>               GeometryTable;
        RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>               MaterialTable;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>              FrameBuffer;
        RGBufferView<RHIBufferUsage::Constant, RHIAccess::Read>              ViewBuffer;
        std::vector<RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read>>  AttributeBuffers = {};
        std::vector<RGBufferView<RHIBufferUsage::Index, RHIAccess::Read>>    IndexBuffers     = {};
        RHIRef<RHISampler>                                                   LinearSampler    = nullptr;
        Uint32                                                               DrawCount        = 0;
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
        if (Params.DrawCount == 0 || Params.SelectedIndirectBuffers.size() != Params.DrawCount ||
            Params.IndexBuffers.size() != Params.DrawCount)
            return std::unexpected(
                ErrorMessage("Selection mask pass requires one index and indirect view per draw slot"));

        RHIGraphicsCommandList Commands;
        Commands.SetViewport(
            0.0f, 0.0f, static_cast<Float32>(Target->GetWidth()), static_cast<Float32>(Target->GetHeight()));
        Commands.SetScissorRect(0, 0, Target->GetWidth(), Target->GetHeight());
        // Each slot retains the index buffer of its geometry and the corresponding GPU-written command.
        for (Uint32 Slot = 0; Slot < Params.DrawCount; ++Slot)
            Commands.DrawIndexedIndirect(
                {}, Params.IndexBuffers[Slot].ResolvedView(), Params.SelectedIndirectBuffers[Slot].ResolvedView());
        return Commands;
    }
};

} // namespace SoulEngine
