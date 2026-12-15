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
    Commands.DrawIndexed(Views, {}, 3, 1, 0);
    Views.clear();
    Commands.DrawIndexed({}, {}, 3, 1, 0);
    const auto Recorded = Commands.GetCommands();
    ASSERT_EQ(Recorded.size(), 2U);
    const auto& Buffers = std::get<RHIDrawIndexedCmd>(Recorded[0]).VertexBuffers;
    ASSERT_EQ(Buffers.size(), 6U);
    EXPECT_EQ(Buffers.back().Offset, 64U);
    EXPECT_TRUE(std::get<RHIDrawIndexedCmd>(Recorded[1]).VertexBuffers.empty());
}
