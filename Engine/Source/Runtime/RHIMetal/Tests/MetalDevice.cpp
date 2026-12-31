#include <Metal/Metal.hpp>
#include <gtest/gtest.h>

import Core;
import RHI;
import RHIMetal;
import RHIMetal.RenderDevice;
import WindowSystem;
import TaskGraph;
import ShaderCompiler;
import Shader;
import std;

using namespace SoulEngine;

TEST(MetalDevice, FactoryLifecycle) {
    auto Device = RHIBackendFactory::Get().Create("Metal");
    ASSERT_TRUE(Device);
    ASSERT_EQ(Device->GetBackendType(), RHIBackendType::Metal);
    auto& Metal = static_cast<MetalRenderDevice&>(*Device);
    EXPECT_EQ(Metal.GetCommandQueue(), nullptr);
    EXPECT_FALSE(Device->WaitIdle());
    ASSERT_TRUE(Device->Initialize(nullptr));
    auto* Queue = Metal.GetCommandQueue();
    ASSERT_NE(Queue, nullptr);
    EXPECT_FALSE(Device->Initialize(nullptr));
    EXPECT_EQ(Metal.GetCommandQueue(), Queue);
    EXPECT_TRUE(Device->Shutdown());
    EXPECT_EQ(Metal.GetCommandQueue(), nullptr);
    EXPECT_TRUE(Device->Shutdown());
    ASSERT_TRUE(Device->Initialize(nullptr));
    EXPECT_TRUE(Device->Shutdown());
}

TEST(MetalDevice, ReadsBackGpuFill) {
    auto Pool   = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto Device = RHIBackendFactory::Get().Create("Metal");
    ASSERT_TRUE(Device);
    ASSERT_EQ(Device->GetBackendType(), RHIBackendType::Metal);
    ASSERT_TRUE(Device->Initialize(nullptr));
    auto* Queue = static_cast<MetalRenderDevice&>(*Device).GetCommandQueue();
    ASSERT_NE(Queue, nullptr);

    // Start with a distinct CPU pattern so a skipped GPU write fails the comparison.
    constexpr Uint32 Size   = 4096;
    auto             Buffer = NS::TransferPtr(Queue->device()->newBuffer(Size, MTL::ResourceStorageModeShared));
    ASSERT_TRUE(Buffer);
    auto* Bytes = static_cast<Uint8*>(Buffer->contents());
    ASSERT_NE(Bytes, nullptr);
    std::fill_n(Bytes, Size, 0);

    auto* Native = Queue->device();
    ASSERT_TRUE(Native->supportsFamily(MTL::GPUFamilyMetal4));

    auto Allocator = NS::TransferPtr(Native->newCommandAllocator());
    auto Command   = NS::TransferPtr(Native->newCommandBuffer());
    auto Desc      = NS::TransferPtr(MTL::ResidencySetDescriptor::alloc()->init());
    auto Set       = NS::TransferPtr(Native->newResidencySet(Desc.get(), nullptr));
    ASSERT_TRUE(Allocator && Command && Set);
    Set->addAllocation(Buffer.get());
    Set->commit();
    Command->beginCommandBuffer(Allocator.get());
    Command->useResidencySet(Set.get());
    auto* Blit = Command->computeCommandEncoder();
    ASSERT_NE(Blit, nullptr);
    Blit->fillBuffer(Buffer.get(), NS::Range::Make(0, Size), 0xA5);
    Blit->endEncoding();
    Command->endCommandBuffer();
    auto* Recorded = Command.get();
    Queue->commit(&Recorded, 1);
    ASSERT_TRUE(Device->WaitIdle());
    EXPECT_TRUE(std::all_of(Bytes, Bytes + Size, [](Uint8 Byte) -> bool { return Byte == 0xA5; }));
    EXPECT_TRUE(Device->Shutdown());
}

TEST(MetalDevice, LoadsSlangMetalLibraryBinary) {
    const char* Root = std::getenv("SOUL_ENGINE_TEST_SOURCE_DIR");
    ASSERT_NE(Root, nullptr);
    auto Program = ShaderCompiler::Get().CompileCompute(ComputeCompileDesc{
        .Compute = {.SourcePath = Path(Root) / "WritePixels.slang", .EntryPoint = "writePixels"},
        .Target  = ShaderTarget::MetalLib,
    });
    ASSERT_TRUE(Program) << Program.error().ToString();
    ASSERT_EQ(Program->Code.Target, ShaderTarget::MetalLib);
    ASSERT_FALSE(Program->Code.Data.empty());

    auto Device = RHIBackendFactory::Get().Create("Metal");
    ASSERT_TRUE(Device);
    ASSERT_TRUE(Device->Initialize(nullptr));
    auto* Native = static_cast<MetalRenderDevice&>(*Device).GetCommandQueue()->device();
    auto  Data   = dispatch_data_create(
        Program->Code.Data.data(), Program->Code.Data.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    ASSERT_NE(Data, nullptr);
    NS::Error* Error   = nullptr;
    auto       Library = NS::TransferPtr(Native->newLibrary(Data, &Error));
    dispatch_release(Data);
    ASSERT_TRUE(Library) << (Error ? Error->localizedDescription()->utf8String() : "Metal library load failed");
    auto* Name = NS::String::string(Program->ComputeEntryPointName.c_str(), NS::UTF8StringEncoding);
    EXPECT_NE(Library->newFunction(Name), nullptr);
    EXPECT_TRUE(Device->Shutdown());
}

TEST(MetalDevice, PresentsWindowFrames) {
    auto Window = CreateWindowSystem();
    ASSERT_TRUE(Window) << Window.error().ToString();
    auto Created = RHIRenderDevice::Create("Metal", Window->get());
    ASSERT_TRUE(Created) << Created.error().ToString();
    auto& Device = RHIRenderDevice::Get();

    // Keep the packet alive until the last submission completes and release it before device teardown.
    const auto ExerciseFrames = [&]() -> void {
        auto Target = Device.GetBackBuffer();
        ASSERT_TRUE(Target);
        EXPECT_EQ(Target->GetWidth(), (*Window)->GetFramebufferExtent().Width);
        EXPECT_EQ(Target->GetHeight(), (*Window)->GetFramebufferExtent().Height);
        RenderResult Packet;
        auto&        Node = Packet.PassGraphs.emplace_back().Nodes.emplace_back();
        auto&        Pass = std::get<RHIGraphicsPassPayload>(Node.Payload);
        Pass.Attachments.ColorAttachments.push_back(RHIColorAttachmentDesc{
            .View       = {.Texture = Target, .Access = RHIAccess::Write, .Usage = RHITextureUsage::RenderTarget},
            .ClearValue = std::array<Float32, 4>{0.04f, 0.25f, 0.65f, 1.0f}});
        auto Readback = Device.CreateReadback("Window color", 4);
        ASSERT_TRUE(Readback);
        EXPECT_TRUE((*Readback)->TryRead().empty());
        auto& Transfer = Packet.PassGraphs.back().Nodes.emplace_back().Payload.emplace<RHITransferPassPayload>();
        Transfer.Commands.ReadbackTexture(Target, 0, 0, *Readback);
        EXPECT_TRUE(Device.WaitFinish({}));
        EXPECT_FALSE(Device.EndFrame());
        EXPECT_FALSE(Device.WaitFinish({.Value = 1}));
        for (Uint64 Index = 1; Index <= 6; ++Index) {
            (void)(*Window)->Tick();
            ASSERT_TRUE(Device.BeginFrame());
            EXPECT_FALSE(Device.BeginFrame());
            ASSERT_TRUE(Device.Tick());
            ASSERT_TRUE(Device.Execute(Packet));
            auto Completion = Device.EndFrame();
            ASSERT_TRUE(Completion);
            EXPECT_EQ(Completion->Value, Index);
            EXPECT_TRUE(Device.WaitFinish(*Completion));
            EXPECT_EQ(Target, Device.GetBackBuffer());
            const std::vector<std::byte> BGRA{std::byte{166}, std::byte{64}, std::byte{10}, std::byte{255}};
            EXPECT_EQ((*Readback)->TryRead(), BGRA);
        }
        // Recycle every allocator without waiting on each individual submission. The previous
        // readback must remain visible while the next copy is still being recorded.
        auto& Attachment = std::get<RHIGraphicsPassPayload>(Packet.PassGraphs.front().Nodes.front().Payload)
                               .Attachments.ColorAttachments.front();
        for (Uint64 Index = 7; Index <= 14; ++Index) {
            Attachment.ClearValue = std::array<Float32, 4>{Index % 2 ? 1.f : 0.f, 0.f, 0.f, 1.f};
            ASSERT_TRUE(Device.BeginFrame());
            ASSERT_TRUE(Device.Tick());
            ASSERT_TRUE(Device.Execute(Packet));
            EXPECT_FALSE((*Readback)->TryRead().empty());
            auto Submitted = Device.EndFrame();
            ASSERT_TRUE(Submitted);
            EXPECT_EQ(Submitted->Value, Index);
        }
        ASSERT_TRUE(Device.WaitIdle());
        EXPECT_EQ((*Readback)->TryRead(),
                  (std::vector<std::byte>{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{255}}));
        EXPECT_TRUE(Device.WaitFinish({.Value = 1}));
    };
    ExerciseFrames();
    EXPECT_TRUE(RHIRenderDevice::Destroy());
}

TEST(MetalDevice, UploadsFrameSnapshot) {
    auto Window = CreateWindowSystem();
    ASSERT_TRUE(Window);
    ASSERT_TRUE(RHIRenderDevice::Create("Metal", Window->get()));
    auto& Device = RHIRenderDevice::Get();
    TaskGraph::Get().Init(1);
    TaskGraph::Get().IncreaseThreadFrameIndex();
    const auto ExerciseUploads = [&]() -> void {
        EXPECT_FALSE(Device.CreateBuffer("Empty", {}));
        EXPECT_FALSE(Device.CreateTexture("Missing usage", {}));
        EXPECT_FALSE(Device.CreateReadback("Empty", 0));
        EXPECT_TRUE(Device.CreateSampler("Repeat", {}));
        auto Buffer = Device.CreateBuffer("Vertices",
                                          {.SizeBytes   = 16,
                                           .Usage       = RHIBufferUsage::Vertex,
                                           .MemoryUsage = RHIMemoryUsage::GpuOnly,
                                           .Lifetime    = RHILifetime::Persistent});
        ASSERT_TRUE(Buffer);
        EXPECT_NE((*Buffer)->GetDeviceAddress(), 0u);
        auto Image = Device.CreateTexture("Source",
                                          {.Width       = 2,
                                           .Height      = 2,
                                           .Format      = RHIFormat::R8G8B8A8_UNORM,
                                           .Usage       = RHITextureUsage::TransferSrc,
                                           .MemoryUsage = RHIMemoryUsage::GpuOnly});
        ASSERT_TRUE(Image);
        auto Readback = Device.CreateReadback("Result", 16);
        ASSERT_TRUE(Readback);
        std::vector<std::byte> Bytes(16);
        for (Uint8 I = 0; I < 16; ++I)
            Bytes[I] = std::byte{I};
        const auto Expected = Bytes;
        EXPECT_FALSE(Device.UploadBuffer(*Buffer, {}));
        EXPECT_FALSE(Device.UploadTexture(*Image, {}));
        ASSERT_TRUE(Device.UploadBuffer(*Buffer, Bytes));
        ASSERT_TRUE(Device.UploadTexture(*Image, Bytes));
        std::fill(Bytes.begin(), Bytes.end(), std::byte{0});
        ASSERT_TRUE(Device.BeginFrame());
        TaskGraph::Get().DrainFrameTasks(ThreadQueue::RHI);
        ASSERT_TRUE(Device.Tick());
        RenderResult Packet;
        auto&        Transfer =
            Packet.PassGraphs.emplace_back().Nodes.emplace_back().Payload.emplace<RHITransferPassPayload>();
        Transfer.Commands.ReadbackTexture(*Image, 0, 0, *Readback, 2, 2);
        auto Scaled = Device.CreateTexture("Scaled",
                                           {.Width       = 8,
                                            .Height      = 4,
                                            .Format      = RHIFormat::B8G8R8A8_UNORM,
                                            .Usage       = RHITextureUsage::TransferDst | RHITextureUsage::TransferSrc,
                                            .MemoryUsage = RHIMemoryUsage::GpuOnly});
        ASSERT_TRUE(Scaled);
        auto Output = Device.CreateReadback("Scaled result", 128);
        ASSERT_TRUE(Output);
        const RHITextureView Source{.Texture = *Image, .Usage = RHITextureUsage::TransferSrc};
        const RHITextureView Target{
            .Texture = *Scaled, .Access = RHIAccess::Write, .Usage = RHITextureUsage::TransferDst};
        Transfer.Commands.Blit(Source, Target, {.MaxX = 4, .MaxY = 4});
        Transfer.Commands.BlitNormalized(Source, Target, {.MinX = 0.5f, .MaxX = 1, .MaxY = 1});
        Transfer.Commands.ReadbackTexture(*Scaled, 0, 0, *Output, 8, 4);
        Transfer.Commands.BlitNormalized(
            Source,
            {.Texture = Device.GetBackBuffer(), .Access = RHIAccess::Write, .Usage = RHITextureUsage::TransferDst});
        auto Encoded = Device.Execute(Packet);
        ASSERT_TRUE(Encoded) << Encoded.error().ToString();
        EXPECT_TRUE((*Readback)->TryRead().empty());
        auto Completion = Device.EndFrame();
        ASSERT_TRUE(Completion);
        ASSERT_TRUE(Device.WaitFinish(*Completion));
        EXPECT_EQ((*Readback)->TryRead(), Expected);
        // Each half is a nearest-filtered 2x enlargement with RGBA converted to BGRA.
        std::vector<std::byte> Reference;
        for (Uint32 Y = 0; Y < 4; ++Y)
            for (Uint32 X = 0; X < 8; ++X)
                for (auto Channel : {2, 1, 0, 3})
                    Reference.push_back(Expected[((Y / 2) * 2 + (X % 4) / 2) * 4 + Channel]);
        EXPECT_EQ((*Output)->TryRead(), Reference);
    };
    ExerciseUploads();
    TaskGraph::Get().Shutdown();
    EXPECT_TRUE(RHIRenderDevice::Destroy());
}

TEST(MetalDevice, DispatchesReflectedCompute) {
    const auto* Root = std::getenv("SOUL_ENGINE_TEST_SOURCE_DIR");
    ASSERT_NE(Root, nullptr);
    auto Program = ShaderCompiler::Get().CompileCompute(
        ComputeCompileDesc{.Compute = {.SourcePath = Path(Root) / "WritePixels.slang", .EntryPoint = "writePixels"}});
    ASSERT_TRUE(Program) << Program.error().ToString();
    auto Window = CreateWindowSystem();
    ASSERT_TRUE(Window);
    ASSERT_TRUE(RHIRenderDevice::Create("Metal", Window->get()));
    auto&      Device   = RHIRenderDevice::Get();
    const auto Dispatch = [&]() -> void {
        auto Pipeline = Device.CreateComputePipeline("Write", {.Program = std::move(*Program)});
        ASSERT_TRUE(Pipeline) << Pipeline.error().ToString();
        auto Image = Device.CreateTexture("Storage",
                                          {.Width       = 4,
                                           .Height      = 1,
                                           .Format      = RHIFormat::R32_UINT,
                                           .Usage       = RHITextureUsage::Storage | RHITextureUsage::TransferSrc,
                                           .MemoryUsage = RHIMemoryUsage::GpuOnly});
        ASSERT_TRUE(Image);
        auto Readback = Device.CreateReadback("Pixels", 16);
        ASSERT_TRUE(Readback);
        RenderResult Packet;
        auto&        Graph = Packet.PassGraphs.emplace_back();
        auto&        Pass  = Graph.Nodes.emplace_back().Payload.emplace<RHIComputePassPayload>();
        Pass.Pipeline      = *Pipeline;
        Pass.Bindings.SetTexture("data.output",
                                 {.Texture = *Image, .Access = RHIAccess::Write, .Usage = RHITextureUsage::Storage});
        Pass.Bindings.AddPushConstants("seed", Uint32{73});
        Pass.Commands.Dispatch(2);
        auto& Transfer = Graph.Nodes.emplace_back().Payload.emplace<RHITransferPassPayload>();
        Transfer.Commands.ReadbackTexture(*Image, 0, 0, *Readback, 4, 1);
        ASSERT_TRUE(Device.BeginFrame());
        ASSERT_TRUE(Device.Tick());
        auto Result = Device.Execute(Packet);
        ASSERT_TRUE(Result) << Result.error().ToString();
        auto Completion = Device.EndFrame();
        ASSERT_TRUE(Completion);
        ASSERT_TRUE(Device.WaitFinish(*Completion));
        const std::array<Uint32, 4> Expected{73, 74, 75, 76};
        EXPECT_TRUE(std::ranges::equal((*Readback)->TryRead(), std::as_bytes(std::span(Expected))));

        // Binding a second element of a scalar texture must never overwrite an adjacent slot.
        auto& Bindings = std::get<RHIComputePassPayload>(Graph.Nodes.front().Payload).Bindings;
        Bindings.SetTexture(
            "data.output", {.Texture = *Image, .Access = RHIAccess::Write, .Usage = RHITextureUsage::Storage}, 1);
        ASSERT_TRUE(Device.BeginFrame());
        ASSERT_TRUE(Device.Tick());
        EXPECT_FALSE(Device.Execute(Packet));
        auto Rejected = Device.EndFrame();
        ASSERT_TRUE(Rejected);
        ASSERT_TRUE(Device.WaitFinish(*Rejected));
    };
    Dispatch();
    EXPECT_TRUE(RHIRenderDevice::Destroy());
}

TEST(MetalDevice, DrawsIndirectWithDepthAndTwoTargets) {
    const auto* Root = std::getenv("SOUL_ENGINE_TEST_SOURCE_DIR");
    ASSERT_NE(Root, nullptr);
    const auto File    = Path(Root) / "Draw.slang";
    auto       Program = ShaderCompiler::Get().CompileGraphics(
        GraphicsCompileDesc{.Vertex   = {.SourcePath = File, .EntryPoint = "drawVertex"},
                            .Fragment = {.SourcePath = File, .EntryPoint = "drawPixel"}});
    ASSERT_TRUE(Program) << Program.error().ToString();
    auto Window = CreateWindowSystem();
    ASSERT_TRUE(Window);
    ASSERT_TRUE(RHIRenderDevice::Create("Metal", Window->get()));
    auto& Device = RHIRenderDevice::Get();
    TaskGraph::Get().Init(1);
    TaskGraph::Get().IncreaseThreadFrameIndex();
    const auto Draw = [&]() -> void {
        auto Pipeline = Device.CreateGraphicsPipeline(
            "Draw",
            {.Program = std::move(*Program),
             .State   = {.ColorAttachments = {{.Format = RHIFormat::B8G8R8A8_UNORM}, {.Format = RHIFormat::R32_UINT}},
                         .DepthFormat      = RHIFormat::D32_SFLOAT,
                         .SpecializationConstants = {{"ENTITY", Uint32{237}}}}});
        ASSERT_TRUE(Pipeline) << Pipeline.error().ToString();
        auto Color  = Device.CreateTexture("Color",
                                           {.Format      = RHIFormat::B8G8R8A8_UNORM,
                                            .Usage       = RHITextureUsage::RenderTarget | RHITextureUsage::TransferSrc,
                                            .MemoryUsage = RHIMemoryUsage::GpuOnly});
        auto Entity = Device.CreateTexture("Entity",
                                           {.Format      = RHIFormat::R32_UINT,
                                            .Usage       = RHITextureUsage::RenderTarget | RHITextureUsage::TransferSrc,
                                            .MemoryUsage = RHIMemoryUsage::GpuOnly});
        auto Depth  = Device.CreateTexture("Depth",
                                           {.Format      = RHIFormat::D32_SFLOAT,
                                            .Usage       = RHITextureUsage::DepthStencil,
                                            .MemoryUsage = RHIMemoryUsage::GpuOnly});
        ASSERT_TRUE(Color && Entity && Depth);
        auto Readback = Device.CreateReadback("Entity", 4);
        ASSERT_TRUE(Readback);
        const std::array Args{RHIDrawIndirectArgs{.VertexCount = 3}};
        auto             Buffer = Device.CreateBuffer("Draw args",
                                                      {.SizeBytes   = sizeof(Args),
                                                       .Usage       = RHIBufferUsage::Indirect,
                                                       .MemoryUsage = RHIMemoryUsage::GpuOnly,
                                                       .Lifetime    = RHILifetime::Persistent});
        ASSERT_TRUE(Buffer);
        ASSERT_TRUE(Device.UploadBuffer(*Buffer, std::as_bytes(std::span(Args))));
        RenderResult Packet;
        auto&        Graph                = Packet.PassGraphs.emplace_back();
        auto&        Pass                 = Graph.Nodes.emplace_back().Payload.emplace<RHIGraphicsPassPayload>();
        Pass.Pipeline                     = *Pipeline;
        Pass.Attachments.ColorAttachments = {
            {.View       = {.Texture = *Color, .Access = RHIAccess::Write, .Usage = RHITextureUsage::RenderTarget},
             .ClearValue = std::array<Float32, 4>{}},
            {.View       = {.Texture = *Entity, .Access = RHIAccess::Write, .Usage = RHITextureUsage::RenderTarget},
             .ClearValue = std::array<Uint32, 4>{}}};
        Pass.Attachments.DepthAttachment = RHIDepthAttachmentDesc{
            .View = {.Texture = *Depth, .Access = RHIAccess::Write, .Usage = RHITextureUsage::DepthStencil}};
        Pass.Commands.DrawIndirect({.Buffer = *Buffer, .Usage = RHIBufferUsage::Indirect});
        auto& Transfer = Graph.Nodes.emplace_back().Payload.emplace<RHITransferPassPayload>();
        Transfer.Commands.ReadbackTexture(*Entity, 0, 0, *Readback);
        ASSERT_TRUE(Device.BeginFrame());
        TaskGraph::Get().DrainFrameTasks(ThreadQueue::RHI);
        ASSERT_TRUE(Device.Tick());
        auto Result = Device.Execute(Packet);
        ASSERT_TRUE(Result) << Result.error().ToString();
        auto Completion = Device.EndFrame();
        ASSERT_TRUE(Completion);
        ASSERT_TRUE(Device.WaitFinish(*Completion));
        const std::array<Uint32, 1> Expected{237};
        EXPECT_TRUE(std::ranges::equal((*Readback)->TryRead(), std::as_bytes(std::span(Expected))));
    };
    Draw();
    TaskGraph::Get().Shutdown();
    EXPECT_TRUE(RHIRenderDevice::Destroy());
}
