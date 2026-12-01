/// @file   ShaderBindingArray.cpp
/// @brief  Tests for shader-side resource array binding during Vulkan recording.
///
/// Covers sparse descriptor arrays, cached descriptor contents, and push constants.

#include <gtest/gtest.h>

import RHI;
import RHIVulkan.Buffer;
import RHIVulkan.Descriptor;
import RHIVulkan.Types;
import vulkan;
import RHIVulkan.PipelineLayout;
import Shader;
import std;
import Core;

using namespace SoulEngine;

TEST(ShaderBindingArrayTest, OrdersSparseWritesByBindingAndArrayIndex) {
    const RHIBufferDesc Desc{.SizeBytes = 256, .Lifetime = RHILifetime::Transient};
    const VulkanBuffer  Buffer(
        "Fixture", Desc, TransientBufferProp{.Allocation = {.BufferId = AllocateVulkanObjectId()}});

    VulkanDescriptorWriteBatch OutOfOrder;
    OutOfOrder.AppendBufferWrite(9, 7, Buffer, 0);
    OutOfOrder.AppendBufferWrite(1, 0, Buffer, 0);
    OutOfOrder.AppendBufferWrite(9, 2, Buffer, 0);

    VulkanDescriptorWriteBatch InOrder;
    InOrder.AppendBufferWrite(1, 0, Buffer, 0);
    InOrder.AppendBufferWrite(9, 2, Buffer, 0);
    InOrder.AppendBufferWrite(9, 7, Buffer, 0);

    EXPECT_EQ(OutOfOrder, InOrder);
    EXPECT_TRUE(OutOfOrder.HasWrite(1));
    EXPECT_TRUE(OutOfOrder.HasWrite(9));
    EXPECT_FALSE(OutOfOrder.HasWrite(5));
}

TEST(DescriptorWriteContentTest, UsesNativeBackingForDynamicBufferSlices) {
    const auto          Backing = AllocateVulkanObjectId();
    const RHIBufferDesc Desc{.SizeBytes   = 256,
                             .Usage       = RHIBufferUsage::Constant,
                             .MemoryUsage = RHIMemoryUsage::CpuToGpu,
                             .Lifetime    = RHILifetime::Transient};
    const VulkanBuffer  First("First", Desc, TransientBufferProp{.Allocation = {.BufferId = Backing, .Offset = 0}});
    const VulkanBuffer  Second("Second", Desc, TransientBufferProp{.Allocation = {.BufferId = Backing, .Offset = 256}});
    const VulkanBuffer  Grown(
        "Grown", Desc, TransientBufferProp{.Allocation = {.BufferId = AllocateVulkanObjectId(), .Offset = 0}});
    ASSERT_NE(First.GetId(), Second.GetId());

    const auto MakeBatch = [](const VulkanBuffer& Buffer, Uint64 Offset) -> VulkanDescriptorWriteBatch {
        VulkanDescriptorWriteBatch Batch;
        Batch.AppendBufferWrite(0, 0, Buffer, Offset);
        return Batch;
    };

    const auto FirstBatch = MakeBatch(First, 0);
    EXPECT_EQ(FirstBatch, MakeBatch(Second, 0));
    EXPECT_NE(FirstBatch, MakeBatch(Grown, 0));
    EXPECT_NE(FirstBatch, MakeBatch(Second, 256));
}

TEST(PushConstantBindingTest, ResolvesParameterPathBeforeWritingBytes) {
    ShaderReflection Reflection;
    Reflection.PushConstants = {
        {.ParameterPath = "draw", .Offset = 0, .Size = sizeof(Uint32)},
        {.ParameterPath = "push", .Offset = 4, .Size = sizeof(Uint32)},
        {.ParameterPath = "overlap", .Offset = 0, .Size = sizeof(Uint64)},
    };

    const Uint32 Value    = 42;
    const auto   Bindings = [Value] {
        const String      Path = "push";
        RHIShaderBindings Result;
        Result.AddPushConstants(Path, Value);
        return Result;
    }();
    const auto Writes = ResolveVulkanPushConstants(Reflection, Bindings);
    ASSERT_TRUE(Writes.has_value());
    ASSERT_EQ(Writes->size(), 1U);
    const auto& Write = Writes->front();
    EXPECT_EQ(Write.Offset, 4U);
    EXPECT_TRUE(std::ranges::equal(Write.Data, std::as_bytes(std::span{&Value, 1})));

    RHIShaderBindings WrongSize;
    WrongSize.AddPushConstants("push", Uint64{Value});
    EXPECT_FALSE(ResolveVulkanPushConstants(Reflection, WrongSize));

    RHIShaderBindings UnknownPath;
    UnknownPath.AddPushConstants("missing", Value);
    EXPECT_FALSE(ResolveVulkanPushConstants(Reflection, UnknownPath));

    RHIShaderBindings Duplicate;
    Duplicate.AddPushConstants("push", Value);
    Duplicate.AddPushConstants("push", Value);
    EXPECT_FALSE(ResolveVulkanPushConstants(Reflection, Duplicate));

    RHIShaderBindings Overlapping;
    Overlapping.AddPushConstants("push", Value);
    Overlapping.AddPushConstants("overlap", Uint64{Value});
    const auto Overlap = ResolveVulkanPushConstants(Reflection, Overlapping);
    ASSERT_FALSE(Overlap.has_value());
    EXPECT_NE(Overlap.error().ToString().find("overlaps another write"), String::npos);
}
