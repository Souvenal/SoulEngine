#include <gtest/gtest.h>

import Core;
import RHI;
import RHIVulkan.Pipeline;
import Shader;
import std;
import vulkan;

using namespace SoulEngine;

TEST(VertexInputTest, VertexPullingHasNoFixedFunctionInputs) {
    const auto Result = ResolveVulkanVertexInputLayout({}, {}, 16);
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();
    EXPECT_TRUE(Result->Attributes.empty());
    EXPECT_TRUE(Result->Bindings.empty());
}

TEST(VertexInputTest, MatchesIndexedSemanticsAcrossInterleavedAndInstanceStreams) {
    const RHIVertexInputLayoutDesc Layout{
        .Bindings =
            {
                {.Stride     = 16,
                 .Attributes = {{.SemanticName = "TEXCOORD", .Format = RHIFormat::R32G32_SFLOAT},
                                {.SemanticName = "COLOR", .Format = RHIFormat::R8G8B8A8_UNORM, .Offset = 8}}},
                {.Stride        = 12,
                 .IsPerInstance = true,
                 .Attributes    = {{.SemanticName  = "TEXCOORD",
                                    .SemanticIndex = 1,
                                    .Format        = RHIFormat::R32G32_SFLOAT,
                                    .Offset        = 4}}},
            },
    };
    constexpr ShaderValueType                     Float2{.ScalarType = ShaderScalarType::Float32, .ColumnCount = 2};
    const std::vector<ShaderVertexInputAttribute> Inputs{
        {.SemanticName = "TEXCOORD", .SemanticIndex = 1, .Location = 5, .ValueType = Float2},
        {.SemanticName = "TEXCOORD", .Location = 3, .ValueType = Float2},
        {.SemanticName = "COLOR",
         .Location     = 0,
         .ValueType    = {.ScalarType = ShaderScalarType::Float32, .ColumnCount = 4}},
    };
    const auto Result = ResolveVulkanVertexInputLayout(Layout, Inputs, 16);
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();
    ASSERT_EQ(Result->Bindings.size(), 2U);
    EXPECT_EQ(Result->Bindings[0].stride, 16U);
    EXPECT_EQ(Result->Bindings[0].inputRate, vk::VertexInputRate::eVertex);
    EXPECT_EQ(Result->Bindings[1].stride, 12U);
    EXPECT_EQ(Result->Bindings[1].inputRate, vk::VertexInputRate::eInstance);
    ASSERT_EQ(Result->Attributes.size(), 3U);
    EXPECT_EQ(Result->Attributes[0].location, 5U);
    EXPECT_EQ(Result->Attributes[0].binding, 1U);
    EXPECT_EQ(Result->Attributes[0].offset, 4U);
    EXPECT_EQ(Result->Attributes[1].location, 3U);
    EXPECT_EQ(Result->Attributes[1].binding, 0U);
    EXPECT_EQ(Result->Attributes[2].location, 0U);
    EXPECT_EQ(Result->Attributes[2].format, vk::Format::eR8G8B8A8Unorm);
    EXPECT_EQ(Result->Attributes[2].offset, 8U);
}

TEST(VertexInputTest, DiagnosesMissingAmbiguousAndIncompatibleInputsBySemantic) {
    RHIVertexInputLayoutDesc                Layout{.Bindings = {{.Stride = 4}}};
    std::vector<ShaderVertexInputAttribute> Inputs{
        {.SemanticName  = "COLOR",
         .SemanticIndex = 1,
         .Location      = 0,
         .ValueType     = {.ScalarType = ShaderScalarType::Float32, .ColumnCount = 4}}};
    const auto ExpectError = [&](StringView Reason) -> void {
        const auto Result = ResolveVulkanVertexInputLayout(Layout, Inputs, 16);
        ASSERT_FALSE(Result.has_value());
        const auto Message = Result.error().ToString();
        EXPECT_TRUE(Message.contains("COLOR1")) << Message;
        EXPECT_TRUE(Message.contains(Reason)) << Message;
    };
    ExpectError("Missing");
    Layout.Bindings.front().Attributes.push_back(
        {.SemanticName = "COLOR", .SemanticIndex = 1, .Format = RHIFormat::R32_UINT});
    ExpectError("incompatible");
    Inputs[0].ValueType = {.ScalarType = ShaderScalarType::Uint32};
    EXPECT_TRUE(ResolveVulkanVertexInputLayout(Layout, Inputs, 16).has_value());
    Layout.Bindings.front().Attributes.push_back(Layout.Bindings.front().Attributes.front());
    ExpectError("Ambiguous");
    Layout.Bindings.front().Attributes.pop_back();
    Layout.Bindings.push_back(Layout.Bindings.front());
    ExpectError("Ambiguous");
    Layout.Bindings.pop_back();
    Inputs.push_back(Inputs.front());
    Inputs.back().Location = 1;
    ExpectError("Ambiguous");
    Inputs.pop_back();
    Inputs[0].Location.reset();
    ExpectError("location");
}

TEST(VertexInputTest, UsesDeviceLimitForBindingSlots) {
    RHIVertexInputLayoutDesc Layout;
    Layout.Bindings.resize(6, {.Stride = 4});
    Layout.Bindings.back().Attributes.push_back({.SemanticName = "INDEX", .Format = RHIFormat::R32_UINT});
    const std::vector<ShaderVertexInputAttribute> Inputs{
        {.SemanticName = "INDEX", .Location = 0, .ValueType = {.ScalarType = ShaderScalarType::Uint32}}};
    const auto Result = ResolveVulkanVertexInputLayout(Layout, Inputs, 6);
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();
    ASSERT_EQ(Result->Attributes.size(), 1U);
    EXPECT_EQ(Result->Attributes.front().binding, 5U);
    EXPECT_FALSE(ResolveVulkanVertexInputLayout(Layout, Inputs, 5).has_value());
}

TEST(VertexInputTest, IndexedCommandsOwnEmptyAndLongVertexBufferLists) {
    RHIGraphicsCommandList     Commands;
    std::vector<RHIBufferView> Views(6);
    Views.back().Offset = 64;
    Commands.DrawIndexed({.VertexBuffers = Views, .IndexCount = 3});
    Views.clear();
    Commands.DrawIndexed({.IndexCount = 3});
    const auto Recorded = Commands.GetCommands();
    ASSERT_EQ(Recorded.size(), 2U);
    const auto& Buffers = std::get<RHIDrawIndexedCmd>(Recorded[0]).VertexBuffers;
    ASSERT_EQ(Buffers.size(), 6U);
    EXPECT_EQ(Buffers.back().Offset, 64U);
    EXPECT_TRUE(std::get<RHIDrawIndexedCmd>(Recorded[1]).VertexBuffers.empty());
}

TEST(VertexInputTest, RecordsAllDrawFormsWithIndependentInputs) {
    RHIGraphicsCommandList Commands;
    Commands.Draw();
    Commands.Draw(
        {.VertexBuffers = {{.Offset = 4}}, .VertexCount = 7, .InstanceCount = 2, .FirstVertex = 3, .FirstInstance = 5});
    Commands.DrawIndexed({.Indices       = {.Offset = 12},
                          .IndexCount    = 9,
                          .InstanceCount = 4,
                          .FirstIndex    = 6,
                          .VertexOffset  = -2,
                          .FirstInstance = 8});
    Commands.DrawIndirect(
        {.VertexBuffers = {{.Offset = 16}}, .Arguments = {.Offset = 32, .Range = 48}, .DrawCount = 2, .Stride = 32});
    Commands.DrawIndexedIndirect(
        {.VertexBuffers = {{.Offset = 20}}, .Indices = {.Offset = 24}, .Arguments = {.Offset = 40}, .DrawCount = 3});
    Commands.DrawIndexedIndirect({.Indices = {.Offset = 8}});
    const auto Records = Commands.GetCommands();
    ASSERT_EQ(Records.size(), 6U);
    const auto& Fullscreen = std::get<RHIDrawCmd>(Records[0]);
    EXPECT_EQ(Fullscreen.VertexCount, 3U);
    EXPECT_TRUE(Fullscreen.VertexBuffers.empty());
    const auto& Draw = std::get<RHIDrawCmd>(Records[1]);
    ASSERT_EQ(Draw.VertexBuffers.size(), 1U);
    EXPECT_EQ(Draw.VertexBuffers.front().Offset, 4U);
    EXPECT_EQ(Draw.VertexCount, 7U);
    EXPECT_EQ(Draw.InstanceCount, 2U);
    EXPECT_EQ(Draw.FirstVertex, 3U);
    EXPECT_EQ(Draw.FirstInstance, 5U);
    const auto& Indexed = std::get<RHIDrawIndexedCmd>(Records[2]);
    EXPECT_EQ(Indexed.FirstIndex, 6U);
    EXPECT_EQ(Indexed.VertexOffset, -2);
    EXPECT_EQ(Indexed.FirstInstance, 8U);
    const auto& Indirect = std::get<RHIDrawIndirectCmd>(Records[3]);
    ASSERT_EQ(Indirect.VertexBuffers.size(), 1U);
    EXPECT_EQ(Indirect.Arguments.Offset, 32U);
    EXPECT_EQ(Indirect.Arguments.Range, 48U);
    EXPECT_EQ(Indirect.Stride, 32U);
    const auto& Both = std::get<RHIDrawIndexedIndirectCmd>(Records[4]);
    ASSERT_EQ(Both.VertexBuffers.size(), 1U);
    EXPECT_EQ(Both.Indices.Offset, 24U);
    EXPECT_EQ(Both.Arguments.Offset, 40U);
    EXPECT_EQ(Both.DrawCount, 3U);
    EXPECT_EQ(Both.Stride, 20U);
    EXPECT_TRUE(std::get<RHIDrawIndexedIndirectCmd>(Records[5]).VertexBuffers.empty());
}
