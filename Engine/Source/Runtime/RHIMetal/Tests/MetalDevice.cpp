// xrepo supplies these macros to every consumer. Only the backend emits metal-cpp definitions.
#undef NS_PRIVATE_IMPLEMENTATION
#undef MTL_PRIVATE_IMPLEMENTATION
#undef CA_PRIVATE_IMPLEMENTATION
#undef MTK_PRIVATE_IMPLEMENTATION
#include <Metal/Metal.hpp>
#include <gtest/gtest.h>

import Core;
import RHI;
import RHIMetal;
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

    auto* Command = Queue->commandBuffer();
    ASSERT_NE(Command, nullptr);
    auto* Blit = Command->blitCommandEncoder();
    ASSERT_NE(Blit, nullptr);
    Blit->fillBuffer(Buffer.get(), NS::Range::Make(0, Size), 0xA5);
    Blit->endEncoding();
    Command->commit();

    ASSERT_TRUE(Device->WaitIdle());
    ASSERT_EQ(Command->status(), MTL::CommandBufferStatusCompleted);
    EXPECT_TRUE(std::all_of(Bytes, Bytes + Size, [](Uint8 Byte) -> bool { return Byte == 0xA5; }));
    EXPECT_TRUE(Device->Shutdown());
}
