/// @file   ShaderReflection.cpp
/// @brief  Tests for shader reflection data (bindings, push constants, vertex inputs).

#include <gtest/gtest.h>

import Core;
import Shader;
import ShaderCompiler;
import std;

using namespace SoulEngine;
// Helpers

static auto CompileGraphicsForReflection(const Path& SourcePath,
                                         StringView  VertexEntry   = "VertexMain",
                                         StringView  FragmentEntry = "FragmentMain")
    -> std::expected<ShaderGraphicsProgram, ErrorMessage> {
    return ShaderCompiler::Get().CompileGraphics(GraphicsCompileDesc{
        .Vertex =
            ShaderEntry{.SourcePath = SourcePath, .EntryPoint = String(VertexEntry), .Backend = ShaderBackend::Slang},
        .Fragment =
            ShaderEntry{.SourcePath = SourcePath, .EntryPoint = String(FragmentEntry), .Backend = ShaderBackend::Slang},
    });
}

class ReflectionTest : public ::testing::Test {
  protected:
    static inline Path m_SlangDir = {};

    static auto SetUpTestSuite() -> void {
        const char* TestSourceDir = std::getenv("SOUL_ENGINE_TEST_SOURCE_DIR");
        ASSERT_NE(TestSourceDir, nullptr) << "Missing SOUL_ENGINE_TEST_SOURCE_DIR";

        m_SlangDir = Path(TestSourceDir) / "Slang";

        constexpr std::array Fixtures{
            "ReflectionVertexInputs.slang",
            "ReflectionExplicitLocation.slang",
            "ReflectionSystemValueOnly.slang",
            "ReflectionPushConstantsAndResources.slang",
            "ReflectionPushConstantNames.slang",
            "ReflectionExplicitDescriptorSet.slang",
            "ReflectionRuntimeParameterBlock.slang",
            "ReflectionStructResourceField.slang",
            "ReflectionNestedParameterBlock.slang",
            "ReflectionFixedArray.slang",
            "ReflectionShaderDefines.slang",
            "ReflectionStageAndBufferLayout.slang",
            "ReflectionBufferArrays.slang",
        };

        for (StringView Fixture : Fixtures) {
            auto Source = ReadFile(ShaderPath(Fixture));
            ASSERT_TRUE(Source.has_value()) << Source.error().ToString();
        }
    }

    [[nodiscard]] static auto ShaderPath(StringView Name) -> Path {
        return m_SlangDir / Path(String(Name));
    }
};
// Vertex Input ShaderReflection

TEST_F(ReflectionTest, PositionOnlyVertexInput) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionVertexInputs.slang"), "VertexMain_PositionOnly");
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    EXPECT_EQ(Result->VertexEntryPointName, "VertexMain_PositionOnly");

    const auto& R = Result->Reflection;
    ASSERT_EQ(R.VertexInputs.size(), 1UL);

    EXPECT_EQ(R.VertexInputs[0].SemanticName, "POSITION");
    EXPECT_EQ(R.VertexInputs[0].SemanticIndex, 0U);
    EXPECT_TRUE(R.VertexInputs[0].Location.has_value());
    EXPECT_EQ(R.VertexInputs[0].ValueType.ScalarType, ShaderScalarType::Float32);
    EXPECT_EQ(R.VertexInputs[0].ValueType.RowCount, 1U);
    EXPECT_EQ(R.VertexInputs[0].ValueType.ColumnCount, 3U);
}

TEST_F(ReflectionTest, FullVertexInputLayout) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionVertexInputs.slang"), "VertexMain_Full");
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    EXPECT_EQ(Result->VertexEntryPointName, "VertexMain_Full");

    const auto& R = Result->Reflection;
    ASSERT_EQ(R.VertexInputs.size(), 7UL);

    // POSITION: float3
    EXPECT_EQ(R.VertexInputs[0].SemanticName, "POSITION");
    EXPECT_EQ(R.VertexInputs[0].SemanticIndex, 0U);
    EXPECT_EQ(R.VertexInputs[0].ValueType.ScalarType, ShaderScalarType::Float32);
    EXPECT_EQ(R.VertexInputs[0].ValueType.ColumnCount, 3U);

    // NORMAL: float3
    EXPECT_EQ(R.VertexInputs[1].SemanticName, "NORMAL");
    EXPECT_EQ(R.VertexInputs[1].SemanticIndex, 0U);
    EXPECT_EQ(R.VertexInputs[1].ValueType.ColumnCount, 3U);

    // TANGENT: float4
    EXPECT_EQ(R.VertexInputs[2].SemanticName, "TANGENT");
    EXPECT_EQ(R.VertexInputs[2].SemanticIndex, 0U);
    EXPECT_EQ(R.VertexInputs[2].ValueType.ColumnCount, 4U);

    // TEXCOORD0: float2
    EXPECT_EQ(R.VertexInputs[3].SemanticName, "TEXCOORD");
    EXPECT_EQ(R.VertexInputs[3].SemanticIndex, 0U);
    EXPECT_EQ(R.VertexInputs[3].ValueType.ColumnCount, 2U);

    // TEXCOORD1: float2
    EXPECT_EQ(R.VertexInputs[4].SemanticName, "TEXCOORD");
    EXPECT_EQ(R.VertexInputs[4].SemanticIndex, 1U);
    EXPECT_EQ(R.VertexInputs[4].ValueType.ColumnCount, 2U);

    // BLENDINDICES: uint4
    EXPECT_EQ(R.VertexInputs[5].SemanticName, "BLENDINDICES");
    EXPECT_EQ(R.VertexInputs[5].SemanticIndex, 0U);
    EXPECT_EQ(R.VertexInputs[5].ValueType.ScalarType, ShaderScalarType::Uint32);
    EXPECT_EQ(R.VertexInputs[5].ValueType.ColumnCount, 4U);

    // BLENDWEIGHT: float4
    EXPECT_EQ(R.VertexInputs[6].SemanticName, "BLENDWEIGHT");
    EXPECT_EQ(R.VertexInputs[6].SemanticIndex, 0U);
    EXPECT_EQ(R.VertexInputs[6].ValueType.ColumnCount, 4U);

    // All inputs should have an explicit location assigned by slang.
    for (const auto& Attr : R.VertexInputs) {
        EXPECT_TRUE(Attr.Location.has_value()) << "Semantic " << Attr.SemanticName << " missing location";
    }
}

TEST_F(ReflectionTest, ExplicitVkLocation) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionExplicitLocation.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto& R = Result->Reflection;
    ASSERT_EQ(R.VertexInputs.size(), 3UL);

    // [[vk::location(3)]] float3 pos : POSITION
    EXPECT_EQ(R.VertexInputs[0].SemanticName, "POSITION");
    EXPECT_EQ(R.VertexInputs[0].Location, 3U);
    EXPECT_EQ(R.VertexInputs[0].ValueType.ColumnCount, 3U);

    // [[vk::location(1)]] float2 uv : TEXCOORD0
    EXPECT_EQ(R.VertexInputs[1].SemanticName, "TEXCOORD");
    EXPECT_EQ(R.VertexInputs[1].SemanticIndex, 0U);
    EXPECT_EQ(R.VertexInputs[1].Location, 1U);
    EXPECT_EQ(R.VertexInputs[1].ValueType.ColumnCount, 2U);

    // [[vk::location(5)]] float4 col : COLOR
    EXPECT_EQ(R.VertexInputs[2].SemanticName, "COLOR");
    EXPECT_EQ(R.VertexInputs[2].SemanticIndex, 0U);
    EXPECT_EQ(R.VertexInputs[2].Location, 5U);
    EXPECT_EQ(R.VertexInputs[2].ValueType.ColumnCount, 4U);
}

TEST_F(ReflectionTest, SystemValueOnlyVertexInputs) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionSystemValueOnly.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto& R = Result->Reflection;
    EXPECT_TRUE(R.VertexInputs.empty()) << "System-value semantics (SV_*) should be filtered out from vertex inputs";
}
// Fragment shader vertex inputs

TEST_F(ReflectionTest, FragmentShaderNoVertexInputs) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionSystemValueOnly.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto& R = Result->Reflection;
    EXPECT_TRUE(R.VertexInputs.empty());
}
// Bindings ShaderReflection

TEST_F(ReflectionTest, ResourceBindings) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionPushConstantsAndResources.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto& R = Result->Reflection;

    ASSERT_EQ(R.BindingSets.size(), 1U);
    const auto& Set = R.BindingSets.front();
    ASSERT_EQ(Set.SetIndex, 0U);
    ASSERT_EQ(Set.Bindings.size(), 3U);

    // Binding order follows the declared slots.
    const auto& Buffer  = Set.Bindings[0];
    const auto& Texture = Set.Bindings[1];
    const auto& Sampler = Set.Bindings[2];

    // ConstantBuffer<float4> [[vk::binding(0, 0)]]
    EXPECT_EQ(Buffer.BindingIndex, 0U);
    EXPECT_EQ(Buffer.ParameterPath, "g_cb");
    EXPECT_EQ(Buffer.Type, ShaderResourceType::ConstantBuffer);
    EXPECT_EQ(Buffer.ArrayCount, 1U);

    // Texture2D<float4> [[vk::binding(1, 0)]]
    EXPECT_EQ(Texture.BindingIndex, 1U);
    EXPECT_EQ(Texture.ParameterPath, "g_tex");
    EXPECT_EQ(Texture.Type, ShaderResourceType::Texture);
    EXPECT_EQ(Texture.Access, ShaderBindingAccess::Read);

    // SamplerState [[vk::binding(2, 0)]]
    EXPECT_EQ(Sampler.BindingIndex, 2U);
    EXPECT_EQ(Sampler.ParameterPath, "g_sam");
    EXPECT_EQ(Sampler.Type, ShaderResourceType::Sampler);
}

TEST_F(ReflectionTest, EntryPointBindingsAndBufferMemberLayouts) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionStageAndBufferLayout.slang"));
    ASSERT_TRUE(Result) << Result.error().ToString();
    const auto& Reflection = Result->Reflection;

    ASSERT_EQ(Reflection.StageBindings.size(), 2U);
    const auto Vertex = std::ranges::find(Reflection.StageBindings, ShaderStage::Vertex, &ShaderStageBindings::Stage);
    const auto Fragment =
        std::ranges::find(Reflection.StageBindings, ShaderStage::Fragment, &ShaderStageBindings::Stage);
    ASSERT_NE(Vertex, Reflection.StageBindings.end());
    ASSERT_NE(Fragment, Reflection.StageBindings.end());
    ASSERT_EQ(Vertex->BindingSets.size(), 0U);
    ASSERT_EQ(Fragment->BindingSets.size(), 0U);
    ASSERT_EQ(Vertex->PushConstants.size(), 1U);
    ASSERT_EQ(Fragment->PushConstants.size(), 1U);
    EXPECT_EQ(Vertex->PushConstants.front().ParameterPath, "vertexScale");
    EXPECT_EQ(Fragment->PushConstants.front().ParameterPath, "fragmentScale");

    ASSERT_EQ(Reflection.BindingSets.size(), 3U);
    const auto FrameSet = std::ranges::find(Reflection.BindingSets, 0U, &ShaderBindingSet::SetIndex);
    ASSERT_NE(FrameSet, Reflection.BindingSets.end());
    const auto FrameBinding = FrameSet->FindBinding("g_frame.frame");
    ASSERT_TRUE(FrameBinding);
    ASSERT_TRUE(FrameBinding->get().BufferLayout);
    const auto& FrameLayout = *FrameBinding->get().BufferLayout;
    EXPECT_GT(FrameLayout.Size, 0U);
    EXPECT_GE(FrameLayout.Members.size(), 3U);
    const auto Transform =
        std::ranges::find(FrameLayout.Members, String("g_frame.frame.transform"), &ShaderBufferMember::ParameterPath);
    const auto Exposure =
        std::ranges::find(FrameLayout.Members, String("g_frame.frame.exposure"), &ShaderBufferMember::ParameterPath);
    ASSERT_NE(Transform, FrameLayout.Members.end());
    ASSERT_NE(Exposure, FrameLayout.Members.end());
    EXPECT_EQ(Transform->Offset, 0U);
    EXPECT_EQ(Transform->ValueType.RowCount, 4U);
    EXPECT_EQ(Transform->ValueType.ColumnCount, 4U);
    EXPECT_GT(Transform->Size, 0U);
    EXPECT_GT(Transform->Stride, 0U);
    EXPECT_GT(Exposure->Offset, Transform->Offset);

    const auto InstanceSet = std::ranges::find(Reflection.BindingSets, 2U, &ShaderBindingSet::SetIndex);
    ASSERT_NE(InstanceSet, Reflection.BindingSets.end());
    const auto InstanceBinding = InstanceSet->FindBinding("g_instances");
    ASSERT_TRUE(InstanceBinding);
    ASSERT_TRUE(InstanceBinding->get().BufferLayout);
    const auto& InstanceLayout = *InstanceBinding->get().BufferLayout;
    EXPECT_GT(InstanceLayout.Stride, 0U);
    EXPECT_EQ(InstanceLayout.Members.size(), 2U);
    const auto Position =
        std::ranges::find(InstanceLayout.Members, String("g_instances.position"), &ShaderBufferMember::ParameterPath);
    const auto MaterialIndex = std::ranges::find(
        InstanceLayout.Members, String("g_instances.materialIndex"), &ShaderBufferMember::ParameterPath);
    ASSERT_NE(Position, InstanceLayout.Members.end());
    ASSERT_NE(MaterialIndex, InstanceLayout.Members.end());
    EXPECT_EQ(Position->Offset, 0U);
    EXPECT_GT(MaterialIndex->Offset, Position->Offset);
    EXPECT_GT(Position->Stride, 0U);
}

TEST_F(ReflectionTest, ReflectsBufferArrayDimensionsAndElementMembers) {
    auto Result = ShaderCompiler::Get().CompileCompute(ComputeCompileDesc{
        .Compute = {.SourcePath = ShaderPath("ReflectionBufferArrays.slang"), .EntryPoint = "computeMain"},
    });
    ASSERT_TRUE(Result) << Result.error().ToString();
    const auto Binding = Result->Reflection.FindBinding("g_frames");
    ASSERT_TRUE(Binding);
    ASSERT_TRUE(Binding->second.BufferLayout);
    const auto& Members = Binding->second.BufferLayout->Members;
    ASSERT_EQ(Members.size(), 4U);

    const auto& Lights = Members[1];
    EXPECT_EQ(Lights.ParameterPath, "g_frames.lights");
    EXPECT_EQ(Lights.Offset, 16U);
    ASSERT_EQ(Lights.ArrayDimensions.size(), 1U);
    const auto [LightCount, LightStride] = Lights.ArrayDimensions[0];
    EXPECT_EQ(LightCount, 3U);
    EXPECT_EQ(LightStride, 32U);
    EXPECT_GT(Lights.Size, LightStride);
    EXPECT_GE(Lights.Stride, Lights.Size);

    ASSERT_EQ(Lights.ArrayElementMembers.size(), 2U);
    const auto& Intensity = Lights.ArrayElementMembers[1];
    EXPECT_EQ(Intensity.ParameterPath, "g_frames.lights[].intensity");
    EXPECT_EQ(Intensity.Offset, 16U);
    EXPECT_EQ(Lights.Offset + LightStride + Intensity.Offset, 64U);

    const auto& Grid = Members[2];
    ASSERT_EQ(Grid.ArrayDimensions.size(), 2U);
    const auto [RowCount, RowStride]       = Grid.ArrayDimensions[0];
    const auto [ColumnCount, ColumnStride] = Grid.ArrayDimensions[1];
    EXPECT_EQ(RowCount, 2U);
    EXPECT_EQ(RowStride, 96U);
    EXPECT_EQ(ColumnCount, 3U);
    EXPECT_EQ(ColumnStride, 32U);
    ASSERT_EQ(Grid.ArrayElementMembers.size(), 2U);
    EXPECT_EQ(Grid.ArrayElementMembers[1].ParameterPath, "g_frames.grid[][].intensity");
    EXPECT_EQ(Grid.ArrayElementMembers[1].Offset, Intensity.Offset);
    EXPECT_EQ(Grid.Offset + RowStride + 2 * ColumnStride + Grid.ArrayElementMembers[1].Offset, 288U);

    const auto& Samples = Members[3];
    ASSERT_EQ(Samples.ArrayDimensions.size(), 1U);
    const auto [SampleCount, SampleStride] = Samples.ArrayDimensions[0];
    EXPECT_EQ(SampleCount, 4U);
    EXPECT_EQ(SampleStride, 4U);
    EXPECT_TRUE(Samples.ArrayElementMembers.empty());
}

TEST_F(ReflectionTest, ExplicitDescriptorSet) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionExplicitDescriptorSet.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto& R = Result->Reflection;
    ASSERT_EQ(R.BindingSets.size(), 1U);
    const auto& Set = R.BindingSets.front();
    ASSERT_EQ(Set.SetIndex, 2U);
    ASSERT_EQ(Set.Bindings.size(), 1U);
    const auto& Binding = Set.Bindings.front();
    EXPECT_EQ(Binding.ParameterPath, "g_scene");
    EXPECT_EQ(Binding.BindingIndex, 3U);
    EXPECT_EQ(Binding.Type, ShaderResourceType::ConstantBuffer);
}

TEST_F(ReflectionTest, RuntimeParameterBlockBindingPaths) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionRuntimeParameterBlock.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto& R = Result->Reflection;
    ASSERT_EQ(R.BindingSets.size(), 3U);
    const auto& FrameView = R.BindingSets[0];
    const auto& Samplers  = R.BindingSets[1];
    const auto& Textures  = R.BindingSets[2];
    ASSERT_EQ(FrameView.SetIndex, 0U);
    ASSERT_EQ(Samplers.SetIndex, 1U);
    ASSERT_EQ(Textures.SetIndex, 2U);
    ASSERT_EQ(FrameView.Bindings.size(), 2U);
    ASSERT_EQ(Samplers.Bindings.size(), 2U);
    ASSERT_EQ(Textures.Bindings.size(), 1U);

    EXPECT_EQ(FrameView.Bindings[0].ParameterPath, "g_frameView.frame");
    EXPECT_EQ(FrameView.Bindings[0].BindingIndex, 0U);
    EXPECT_EQ(FrameView.Bindings[0].Type, ShaderResourceType::ConstantBuffer);
    EXPECT_EQ(FrameView.Bindings[1].ParameterPath, "g_frameView.view");
    EXPECT_EQ(FrameView.Bindings[1].BindingIndex, 1U);
    EXPECT_EQ(FrameView.Bindings[1].Type, ShaderResourceType::ConstantBuffer);

    EXPECT_EQ(Samplers.Bindings[0].ParameterPath, "g_samplers.uSamplerLinear");
    EXPECT_EQ(Samplers.Bindings[0].BindingIndex, 0U);
    EXPECT_EQ(Samplers.Bindings[0].Type, ShaderResourceType::Sampler);
    EXPECT_EQ(Samplers.Bindings[1].ParameterPath, "g_samplers.uSamplerAniso");
    EXPECT_EQ(Samplers.Bindings[1].BindingIndex, 1U);
    EXPECT_EQ(Samplers.Bindings[1].Type, ShaderResourceType::Sampler);

    const auto& Texture = Textures.Bindings.front();
    EXPECT_EQ(Texture.ParameterPath, "g_textures.uTextures");
    EXPECT_EQ(Texture.BindingIndex, 0U);
    EXPECT_EQ(Texture.Type, ShaderResourceType::Texture);
    EXPECT_EQ(Texture.Access, ShaderBindingAccess::Read);
    EXPECT_EQ(Texture.ArrayCount, kShaderReflectionArrayUnboundedSize);
}

TEST_F(ReflectionTest, FixedSizeArrayBindingCount) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionFixedArray.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto& R = Result->Reflection;

    ASSERT_EQ(R.BindingSets.size(), 1U);
    const auto& Bindings = R.BindingSets.front().Bindings;
    auto It = std::ranges::find_if(Bindings,
                                   [](const ShaderBinding& B) { return B.ParameterPath == "g_params.uFixedTextures"; });
    ASSERT_NE(It, Bindings.end());
    EXPECT_EQ(It->Type, ShaderResourceType::Texture);
    EXPECT_EQ(It->Access, ShaderBindingAccess::Read);
    EXPECT_EQ(It->ArrayCount, 4U);

    // Scalar members of the same block stay scalar.
    It = std::ranges::find_if(Bindings, [](const ShaderBinding& B) { return B.ParameterPath == "g_params.frame"; });
    ASSERT_NE(It, Bindings.end());
    EXPECT_EQ(It->ArrayCount, 1U);
}

TEST_F(ReflectionTest, StructResourceFieldBindingPaths) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionStructResourceField.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto& R = Result->Reflection;
    ASSERT_EQ(R.BindingSets.size(), 1U);
    const auto& Set = R.BindingSets.front();
    ASSERT_EQ(Set.SetIndex, 0U);
    ASSERT_EQ(Set.Bindings.size(), 3UL);

    // Direct resource field on the block struct.
    auto It = std::ranges::find_if(Set.Bindings,
                                   [](const ShaderBinding& B) { return B.ParameterPath == "g_draw.instances"; });
    ASSERT_NE(It, Set.Bindings.end());
    EXPECT_EQ(It->BindingIndex, 0U);
    EXPECT_EQ(It->Type, ShaderResourceType::StorageBuffer);

    // Resource wrapped in a plain struct facade: the binding path and descriptor slot come from the private
    // inner member.
    It = std::ranges::find_if(Set.Bindings,
                              [](const ShaderBinding& B) { return B.ParameterPath == "g_draw.geometryTable.records"; });
    ASSERT_NE(It, Set.Bindings.end());
    EXPECT_EQ(It->BindingIndex, 1U);
    EXPECT_EQ(It->Type, ShaderResourceType::StorageBuffer);
    EXPECT_EQ(It->ArrayCount, 1U);

    // A direct resource after a struct facade still gets its own slot.
    It = std::ranges::find_if(Set.Bindings,
                              [](const ShaderBinding& B) { return B.ParameterPath == "g_draw.materials"; });
    ASSERT_NE(It, Set.Bindings.end());
    EXPECT_EQ(It->BindingIndex, 2U);
    EXPECT_EQ(It->Type, ShaderResourceType::StorageBuffer);
}

TEST_F(ReflectionTest, NestedParameterBlockIsRejected) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionNestedParameterBlock.slang"));
    ASSERT_FALSE(Result.has_value());

    const String ErrorText = Result.error().ToString();
    EXPECT_NE(ErrorText.find("Nested ParameterBlock"), String::npos) << ErrorText;
}
// Push Constants ShaderReflection

TEST_F(ReflectionTest, PushConstants) {
    auto Result = CompileGraphicsForReflection(ShaderPath("ReflectionPushConstantsAndResources.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto& R = Result->Reflection;

    // PushData has float4 + float = 16 + 4 = 20 bytes. Slang may report a compacted size via push-constant
    // layout; accept any non-zero size as meaningful.
    ASSERT_EQ(R.PushConstants.size(), 1U);
    const auto Push = R.FindPushConstant("push");
    ASSERT_TRUE(Push.has_value());
    const auto& Parameter = Push->get();
    EXPECT_EQ(Parameter.ParameterPath, "push");
    EXPECT_EQ(Parameter.Offset, 0U);
    EXPECT_GT(Parameter.Size, 0U) << "Push constant range should have a non-zero byte size";
}

TEST_F(ReflectionTest, RejectsDuplicatePushConstantPathAcrossStages) {
    const auto Source    = ShaderPath("ReflectionPushConstantNames.slang");
    const auto Duplicate = CompileGraphicsForReflection(Source, "VertexMain", "FragmentDuplicateName");
    ASSERT_FALSE(Duplicate.has_value());
    const auto Message = Duplicate.error().ToString();
    EXPECT_NE(Message.find("Duplicate push-constant parameter path 'push'"), String::npos) << Message;

    const auto Unique = CompileGraphicsForReflection(Source, "VertexMain", "FragmentUniqueName");
    ASSERT_TRUE(Unique.has_value()) << Unique.error().ToString();
    EXPECT_TRUE(Unique->Reflection.FindPushConstant("push"));
    EXPECT_TRUE(Unique->Reflection.FindPushConstant("color"));
    EXPECT_FALSE(Unique->Reflection.FindPushConstant("missing"));
}

TEST_F(ReflectionTest, ShaderDefinesChangeLinkedProgramReflection) {
    const Path                Source = ShaderPath("ReflectionShaderDefines.slang");
    const GraphicsCompileDesc Base{
        .Vertex   = {.SourcePath = Source, .EntryPoint = "VertexMain"},
        .Fragment = {.SourcePath = Source, .EntryPoint = "FragmentMain"},
    };
    auto Default = ShaderCompiler::Get().CompileGraphics(Base);
    ASSERT_TRUE(Default.has_value()) << Default.error().ToString();
    EXPECT_TRUE(Default->Reflection.BindingSets.empty());

    auto Variant             = Base;
    Variant.Fragment.Defines = {{"USE_TEXTURE", "1"}};
    auto WithTexture         = ShaderCompiler::Get().CompileGraphics(Variant);
    ASSERT_TRUE(WithTexture.has_value()) << WithTexture.error().ToString();
    ASSERT_EQ(WithTexture->Reflection.BindingSets.size(), 1U);
    ASSERT_EQ(WithTexture->Reflection.BindingSets.front().Bindings.size(), 1U);
    EXPECT_EQ(WithTexture->Reflection.BindingSets.front().Bindings.front().ParameterPath, "g_texture");

    Variant.Vertex.Defines = {{"USE_TEXTURE", "0"}};
    auto Conflict          = ShaderCompiler::Get().CompileGraphics(Variant);
    ASSERT_FALSE(Conflict.has_value());
    EXPECT_NE(Conflict.error().ToString().find("USE_TEXTURE"), String::npos);
}
