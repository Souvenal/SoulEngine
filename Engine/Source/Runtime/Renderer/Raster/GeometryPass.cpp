module Renderer.Raster.GeometryPass;

import Core;
import RenderGraph;
import Renderer.Common.GBuffer;
import ShaderCompiler;
import RHI;
import std;

namespace SoulEngine {

/// @brief Describes the pipeline built asynchronously on the first required use.
[[nodiscard]] auto BuildGeometryPipelineRequest() -> GraphicsPipelineRequest {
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

auto VertexPullingGeometryPass::BuildPipelineRequest() -> GraphicsPipelineRequest {
    return BuildGeometryPipelineRequest();
}

/// @brief Resolves the GBuffer attachments and clear values shared by raster geometry passes.
template <typename PassParameter>
[[nodiscard]] auto BuildGeometryAttachments(const PassParameter& Params) -> RHIGraphicsAttachments {
    return RHIGraphicsAttachments{
        .ColorAttachments =
            {
                {.View       = Params.Albedo.ResolvedView(),
                 .ClearValue = std::array<Float32, 4>{0.025f, 0.035f, 0.055f, 1.0f}},
                {.View = Params.Normal.ResolvedView(), .ClearValue = std::array<Float32, 4>{0.0f, 0.0f, 1.0f, 1.0f}},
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

auto VertexPullingGeometryPass::BuildAttachments(const Parameter& Params) -> RHIGraphicsAttachments {
    return BuildGeometryAttachments(Params);
}

/// @brief Binds the frame, view, instance, and material data shared by raster geometry passes.
template <typename PassParameter>
[[nodiscard]] auto BuildGeometryBindings(const PassParameter& Params) -> RHIShaderBindings {
    RHIShaderBindings Bindings;
    Bindings.SetBuffer("g_rasterFrameView.frame", Params.FrameBuffer.ResolvedView());
    Bindings.SetBuffer("g_rasterFrameView.view", Params.ViewBuffer.ResolvedView());
    Bindings.SetSampler("g_rasterFrameView.linearSampler", RHISamplerView{.Sampler = Params.LinearSampler});
    Bindings.SetBuffer("g_rasterDraw.instances", Params.InstanceBuffer.ResolvedView());
    Bindings.SetBuffer("g_rasterDraw.materials", Params.MaterialBuffer.ResolvedView());
    return Bindings;
}

auto VertexPullingGeometryPass::BuildBindings(const Parameter& Params) -> RHIShaderBindings {
    auto Bindings = BuildGeometryBindings(Params);
    Bindings.SetBuffer("g_rasterDraw.geometryTable.records", Params.GeometryBuffer.ResolvedView());
    return Bindings;
}

auto VertexPullingGeometryPass::Record(const Parameter& Params) -> std::expected<RHIGraphicsCommandList, ErrorMessage> {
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

auto VertexInputGeometryPass::BuildPipelineRequest() -> GraphicsPipelineRequest {
    auto Request                     = BuildGeometryPipelineRequest();
    Request.Shader.Vertex.EntryPoint = "vertVertexInputMain";
    Request.Shader.Vertex.Defines.emplace("SOUL_GEOMETRY_VERTEX_INPUT", "1");
    Request.State.VertexInputLayout = {
        .Bindings   = {{.Binding = 0, .Stride = 3 * sizeof(Float32)},
                       {.Binding = 1, .Stride = 3 * sizeof(Float32)},
                       {.Binding = 2, .Stride = 4 * sizeof(Float32)},
                       {.Binding = 3, .Stride = 2 * sizeof(Float32)}},
        .Attributes = {{.SemanticName = "POSITION", .Binding = 0, .Format = RHIFormat::R32G32B32_SFLOAT},
                       {.SemanticName = "NORMAL", .Binding = 1, .Format = RHIFormat::R32G32B32_SFLOAT},
                       {.SemanticName = "TANGENT", .Binding = 2, .Format = RHIFormat::R32G32B32A32_SFLOAT},
                       {.SemanticName = "TEXCOORD", .Binding = 3, .Format = RHIFormat::R32G32_SFLOAT}},
    };
    return Request;
}

auto VertexInputGeometryPass::BuildAttachments(const Parameter& Params) -> RHIGraphicsAttachments {
    return BuildGeometryAttachments(Params);
}

auto VertexInputGeometryPass::BuildBindings(const Parameter& Params) -> RHIShaderBindings {
    return BuildGeometryBindings(Params);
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
