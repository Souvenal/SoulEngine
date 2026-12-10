module Renderer.Raster.VertexInputGeometryPass;

import Core;
import RenderGraph;
import Renderer.Raster.GeometryPass;
import RHI;
import std;

namespace SoulEngine {

auto VertexInputGeometryPass::BuildPipelineRequest() -> GraphicsPipelineRequest {
    auto Request                     = GeometryPass::BuildPipelineRequest();
    Request.Shader.Vertex.EntryPoint = "vertVertexInputMain";
    Request.Shader.Vertex.Defines.emplace("SOUL_GEOMETRY_VERTEX_INPUT", "1");
    Request.State.VertexInputLayout = {
        .Bindings   = {{.Binding = 0, .Stride = 3 * sizeof(Float32)},
                       {.Binding = 1, .Stride = 3 * sizeof(Float32)},
                       {.Binding = 2, .Stride = 4 * sizeof(Float32)},
                       {.Binding = 3, .Stride = 2 * sizeof(Float32)}},
        .Attributes = {{.Location = 0, .Binding = 0, .Format = RHIFormat::R32G32B32_SFLOAT},
                       {.Location = 1, .Binding = 1, .Format = RHIFormat::R32G32B32_SFLOAT},
                       {.Location = 2, .Binding = 2, .Format = RHIFormat::R32G32B32A32_SFLOAT},
                       {.Location = 3, .Binding = 3, .Format = RHIFormat::R32G32_SFLOAT}},
    };
    return Request;
}

auto VertexInputGeometryPass::BuildAttachments(const Parameter& Params) -> RHIGraphicsAttachments {
    return GeometryPass::BuildAttachments(Params);
}

auto VertexInputGeometryPass::BuildBindings(const Parameter& Params) -> RHIShaderBindings {
    return GeometryPass::BuildCommonBindings(Params);
}

auto VertexInputGeometryPass::Record(const Parameter& Params) -> std::expected<RHIGraphicsCommandList, ErrorMessage> {
    const auto  TargetView = Params.Albedo.ResolvedView();
    const auto* Target     = TargetView.Texture.TryGet();
    if (!Target)
        return std::unexpected(ErrorMessage("VertexInput geometry pass target is not ready"));
    if (Params.Draws.size() != Params.IndexBuffers.size() ||
        Params.Draws.size() * StreamCount != Params.VertexBuffers.size())
        return std::unexpected(ErrorMessage("VertexInput geometry draw groups have incomplete buffer views"));

    RHIGraphicsCommandList Commands;
    Commands.SetViewport(
        0.0f, 0.0f, static_cast<Float32>(Target->GetWidth()), static_cast<Float32>(Target->GetHeight()));
    Commands.SetScissorRect(0, 0, Target->GetWidth(), Target->GetHeight());
    for (std::size_t Group = 0; Group < Params.Draws.size(); ++Group) {
        const std::size_t First = Group * StreamCount;
        const std::array  Vertices{Params.VertexBuffers[First].ResolvedView(),
                                   Params.VertexBuffers[First + 1].ResolvedView(),
                                   Params.VertexBuffers[First + 2].ResolvedView(),
                                   Params.VertexBuffers[First + 3].ResolvedView()};
        const auto&       Draw = Params.Draws[Group];
        Commands.DrawIndexed(Vertices,
                             Params.IndexBuffers[Group].ResolvedView(),
                             Draw.IndexCount,
                             Draw.InstanceCount,
                             Draw.FirstInstance);
    }
    return Commands;
}

} // namespace SoulEngine
