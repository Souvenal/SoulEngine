#include <imgui.h>
#include <cstdio>

import Core;
import RHI;
import Shader;
import ShaderCompiler;
import TaskGraph;
import WindowSystem;
import std;

namespace SoulEngine {

constexpr Uint32                                kExtent = 256;
constexpr RHIFormat                             kFormat = RHIFormat::R8G8B8A8_UNORM;
constexpr std::array<std::array<Float32, 2>, 4> kVertices{{
    {-0.5f, -0.5f},
    {0.5f, -0.5f},
    {0.5f, 0.5f},
    {-0.5f, 0.5f},
}};
constexpr std::array<Uint32, 6>                 kIndices{0, 1, 2, 2, 3, 0};

/// @brief Create a persistent host-visible buffer and queue its first-frame upload.
[[nodiscard]] auto
CreateInputBuffer(RHIRenderDevice& Device, StringView Name, RHIBufferUsage Usage, std::span<const std::byte> Data)
    -> std::expected<RHIBufferView, ErrorMessage> {
    auto Buffer = Device.CreateBuffer(Name,
                                      {.SizeBytes   = Data.size_bytes(),
                                       .Usage       = Usage,
                                       .MemoryUsage = RHIMemoryUsage::CpuToGpu,
                                       .Lifetime    = RHILifetime::Persistent});
    if (!Buffer)
        return std::unexpected(Buffer.error());
    if (auto Upload = Device.UploadBuffer(*Buffer, Data); !Upload)
        return std::unexpected(Upload.error());
    return RHIBufferView{.Buffer = *Buffer, .Usage = Usage};
}

/// @brief Compile and create the pipeline for the quad's single float2 vertex stream.
[[nodiscard]] auto CreateQuadPipeline(RHIRenderDevice& Device)
    -> std::expected<RHIRef<RHIGraphicsPipeline>, ErrorMessage> {
    auto Program = ShaderCompiler::Get().CompileGraphics({
        .Vertex   = {.SourcePath = "Quad.slang", .EntryPoint = "vertMain", .Backend = ShaderBackend::Slang},
        .Fragment = {.SourcePath = "Quad.slang", .EntryPoint = "fragMain", .Backend = ShaderBackend::Slang},
    });
    if (!Program)
        return std::unexpected(Program.error());

    return Device.CreateGraphicsPipeline(
        "VertexInputDirect/GraphicsPipeline/Quad",
        {.Program = std::move(*Program),
         .State   = {.VertexInputLayout =
                         {
                             .Bindings   = {{.Stride = sizeof(kVertices.front())}},
                             .Attributes = {{.Format = RHIFormat::R32G32_SFLOAT}},
                         },
                     .Rasterizer       = {.CullMode = false},
                     .DepthStencil     = {.DepthTestEnable = false, .DepthWriteEnable = false},
                     .ColorAttachments = {{.Format = kFormat}}}});
}

/// @brief Build the frame's draw, readback, and presentation commands with their resource transitions.
[[nodiscard]] auto BuildQuadFrame(const RHIBufferView&               Vertices,
                                  const RHIBufferView&               Indices,
                                  const RHIRef<RHIGraphicsPipeline>& Pipeline,
                                  const RHIRef<RHITexture>&          Color,
                                  const RHIRef<RHITexture>&          BackBuffer,
                                  const RHIRef<RHIReadback>&         Readback) -> RenderResult {
    const RHITextureView ColorTarget{
        .Texture = Color, .Access = RHIAccess::Write, .Usage = RHITextureUsage::RenderTarget};
    const RHITextureView Source{.Texture = Color, .Usage = RHITextureUsage::TransferSrc};
    const RHITextureView Destination{
        .Texture = BackBuffer, .Access = RHIAccess::Write, .Usage = RHITextureUsage::TransferDst};
    RenderResult           Frame;
    auto&                  Graph = Frame.PassGraphs.emplace_back();
    RHIGraphicsPassPayload Draw{
        .Pipeline    = Pipeline,
        .Attachments = {.ColorAttachments = {{.View       = ColorTarget,
                                              .ClearValue = std::array<Float32, 4>{0.0f, 0.0f, 0.0f, 1.0f}}}},
    };
    Draw.Commands.SetViewport(0, 0, kExtent, kExtent);
    Draw.Commands.SetScissorRect(0, 0, kExtent, kExtent);
    Draw.Commands.DrawIndexed(Vertices, Indices, static_cast<Uint32>(kIndices.size()));
    Graph.Nodes.push_back({
        .Name     = "VertexInputDirect/Quad",
        .Prologue = {.Buffers  = {{.View = Vertices, .Stage = RHISyncStage::AllGraphics},
                                  {.View = Indices, .Stage = RHISyncStage::AllGraphics}},
                     .Textures = {{.View = ColorTarget, .Stage = RHISyncStage::ColorAttachmentOutput}}},
        .Payload  = std::move(Draw),
    });

    RHITransferPassPayload Transfer;
    if (Readback)
        Transfer.Commands.ReadbackTexture(Color, 0, 0, Readback, kExtent, kExtent);
    Transfer.Commands.BlitNormalized(Source, Destination, {.MaxX = 1.0f, .MaxY = 1.0f});
    Graph.Nodes.push_back({
        .Name         = "VertexInputDirect/Present",
        .Prologue     = {.Textures = {{.View = Source, .Stage = RHISyncStage::AllTransfer},
                                      {.View = Destination, .Stage = RHISyncStage::AllTransfer}}},
        .Payload      = std::move(Transfer),
        .Predecessors = {0},
    });
    return Frame;
}

/// @brief Record and submit one frame, retaining its packet through GPU completion.
[[nodiscard]] auto SubmitQuadFrame(RHIRenderDevice& Device, RenderResult& Frame) -> std::expected<void, ErrorMessage> {
    if (auto Begin = Device.BeginFrame(); !Begin)
        return std::unexpected(Begin.error());

    // The sample runs the window and RHI frame stages serially, including the first-frame upload tasks.
    auto& Tasks = TaskGraph::Get();
    Tasks.DrainTasks(ThreadQueue::RHI);
    Tasks.DrainFrameTasks(ThreadQueue::RHI);
    if (auto Tick = Device.Tick(); !Tick)
        return std::unexpected(Tick.error());
    DrainRHIDeferredDeletions();
    if (auto Execute = Device.Execute(Frame); !Execute)
        return std::unexpected(Execute.error());

    auto Completion = Device.EndFrame();
    if (!Completion) {
        static_cast<void>(Device.WaitIdle());
        return std::unexpected(Completion.error());
    }
    return Device.WaitFinish(*Completion);
}

/// @brief Check one texel in each indexed triangle and one outside the quad.
[[nodiscard]] auto VerifyQuad(const RHIReadback& Readback) -> std::expected<void, ErrorMessage> {
    const auto Pixels = Readback.TryRead();
    if (Pixels.size() != kExtent * kExtent * 4)
        return std::unexpected(ErrorMessage("Quad readback returned an unexpected image size"));

    const auto CheckPixel = [&Pixels](Uint32 X, Uint32 Y, std::byte Green) -> bool {
        const auto       Offset = (Y * kExtent + X) * 4;
        const std::array Expected{std::byte{0}, Green, std::byte{0}, std::byte{255}};
        return std::ranges::equal(std::span{Pixels}.subspan(Offset, Expected.size()), Expected);
    };
    if (!CheckPixel(96, 96, std::byte{255}) || !CheckPixel(160, 160, std::byte{255}) ||
        !CheckPixel(16, 16, std::byte{0}))
        return std::unexpected(ErrorMessage("Expected both green triangles and an opaque black background"));
    std::println("Verified both indexed triangles and the clear color by GPU readback.");
    return {};
}

/// @brief Create the quad resources, verify the first frame, and keep rendering for interactive capture.
[[nodiscard]] auto RunQuad(IWindowSystem& Window, bool IsSingleFrame) -> std::expected<void, ErrorMessage> {
    auto& Device = RHIRenderDevice::Get();
    auto& Tasks  = TaskGraph::Get();
    Tasks.IncreaseThreadFrameIndex();

    auto Vertices = CreateInputBuffer(
        Device, "VertexInputDirect/Buffer/Positions", RHIBufferUsage::Vertex, std::as_bytes(std::span{kVertices}));
    if (!Vertices)
        return std::unexpected(Vertices.error());
    auto Indices = CreateInputBuffer(
        Device, "VertexInputDirect/Buffer/Indices", RHIBufferUsage::Index, std::as_bytes(std::span{kIndices}));
    if (!Indices)
        return std::unexpected(Indices.error());
    auto Pipeline = CreateQuadPipeline(Device);
    if (!Pipeline)
        return std::unexpected(Pipeline.error());
    auto Color =
        Device.CreateTexture("VertexInputDirect/RenderTarget/Quad",
                             {.Width  = kExtent,
                              .Height = kExtent,
                              .Format = kFormat,
                              .Usage  = static_cast<RHITextureUsage>(std::to_underlying(RHITextureUsage::RenderTarget) |
                                                                     std::to_underlying(RHITextureUsage::TransferSrc)),
                              .MemoryUsage = RHIMemoryUsage::GpuOnly});
    if (!Color)
        return std::unexpected(Color.error());
    auto Readback = Device.CreateReadback("VertexInputDirect/Readback/Quad", kExtent * kExtent * 4);
    if (!Readback)
        return std::unexpected(Readback.error());

    bool IsFirstFrame = true;
    while (!Window.Tick()) {
        const auto Extent = Window.GetFramebufferExtent();
        if (Extent.Width == 0 || Extent.Height == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        auto Frame = BuildQuadFrame(*Vertices,
                                    *Indices,
                                    *Pipeline,
                                    *Color,
                                    Device.GetBackBuffer(),
                                    IsFirstFrame ? *Readback : RHIRef<RHIReadback>{});
        if (auto Submit = SubmitQuadFrame(Device, Frame); !Submit)
            return std::unexpected(Submit.error());
        if (IsFirstFrame) {
            if (auto Verify = VerifyQuad(**Readback); !Verify)
                return std::unexpected(Verify.error());
            if (IsSingleFrame)
                return {};
            IsFirstFrame = false;
        }
        Tasks.IncreaseThreadFrameIndex();
    }
    if (IsFirstFrame)
        return std::unexpected(ErrorMessage("Window closed before the quad was verified"));
    return {};
}

/// @brief Initialize the window and backend, and destroy them after the sample releases its resources.
[[nodiscard]] auto RunVertexInputDirect(bool IsSingleFrame) -> std::expected<void, ErrorMessage> {
    auto Window = CreateWindowSystem();
    if (!Window)
        return std::unexpected(Window.error());
    if (auto Create = RHIRenderDevice::Create("Vulkan", Window->get()); !Create)
        return std::unexpected(Create.error());

    auto& Tasks = TaskGraph::Get();
    Tasks.Init(1);
    auto Result = RunQuad(**Window, IsSingleFrame);
    Tasks.Shutdown();
    auto Shutdown = RHIRenderDevice::Destroy();
    return Result ? std::move(Shutdown) : std::move(Result);
}

} // namespace SoulEngine

auto main(int ArgumentCount, char** Arguments) -> int {
    using namespace SoulEngine;

    const bool IsSingleFrame = ArgumentCount == 2 && StringView(Arguments[1]) == "--once";
    if (ArgumentCount != 1 && !IsSingleFrame) {
        std::println(stderr, "Usage: VertexInputDirect [--once]");
        return 1;
    }
    LogManager::Get().Init(std::filesystem::temp_directory_path() / "SoulEngine" / "VertexInputDirect");
    auto* Context = ImGui::CreateContext();
    auto  Result  = RunVertexInputDirect(IsSingleFrame);
    ImGui::DestroyContext(Context);
    if (!Result) {
        std::println(stderr, "{}", Result.error().ToString());
        return 1;
    }
    return 0;
}
