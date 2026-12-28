/// @file   RayTracing.cpp
/// @brief  Tests for Slang ray-tracing program compilation and reflection.

#include <gtest/gtest.h>

import Core;
import Shader;
import ShaderCompiler;
import std;

using namespace SoulEngine;

[[nodiscard]] auto MakeCompileDesc(const Path& SourcePath) -> RayTracingCompileDesc {
    return RayTracingCompileDesc{
        .RayGeneration =
            ShaderEntry{.SourcePath = SourcePath, .EntryPoint = "rayGenMain", .Backend = ShaderBackend::Slang},
        .MissEntries = {ShaderEntry{
            .SourcePath = SourcePath, .EntryPoint = "missMain", .Backend = ShaderBackend::Slang}},
        .HitGroups =
            {
                RayTracingHitGroupCompileDesc{
                    .Type       = ShaderRayTracingHitGroupType::Triangles,
                    .ClosestHit = ShaderEntry{.SourcePath = SourcePath,
                                              .EntryPoint = "closestHitMain",
                                              .Backend    = ShaderBackend::Slang},
                },
            },
    };
}

class RayTracingCompilerTest : public ::testing::Test {
  protected:
    static inline Path m_ShaderPath                  = {};
    static inline Path m_ParameterBlockShaderPath    = {};
    static inline Path m_BdaShaderPath               = {};
    static inline Path m_MultipleHitGroupsShaderPath = {};

    static auto SetUpTestSuite() -> void {
        const auto* TestSourceDir = std::getenv("SOUL_ENGINE_TEST_SOURCE_DIR");
        ASSERT_NE(TestSourceDir, nullptr) << "Missing SOUL_ENGINE_TEST_SOURCE_DIR";
        m_ShaderPath                  = Path(TestSourceDir) / "Slang" / "RayTracing.slang";
        m_ParameterBlockShaderPath    = Path(TestSourceDir) / "Slang" / "RayTracingParameterBlock.slang";
        m_BdaShaderPath               = Path(TestSourceDir) / "Slang" / "RayTracingBda.slang";
        m_MultipleHitGroupsShaderPath = Path(TestSourceDir) / "Slang" / "RayTracingMultipleHitGroups.slang";
        auto Source                   = ReadFile(m_ShaderPath);
        ASSERT_TRUE(Source.has_value()) << Source.error().ToString();
        auto ParameterBlockSource = ReadFile(m_ParameterBlockShaderPath);
        ASSERT_TRUE(ParameterBlockSource.has_value()) << ParameterBlockSource.error().ToString();
        auto BdaSource = ReadFile(m_BdaShaderPath);
        ASSERT_TRUE(BdaSource.has_value()) << BdaSource.error().ToString();
        auto MultipleHitGroupsSource = ReadFile(m_MultipleHitGroupsShaderPath);
        ASSERT_TRUE(MultipleHitGroupsSource.has_value()) << MultipleHitGroupsSource.error().ToString();
    }
};

TEST_F(RayTracingCompilerTest, CompilesLinkedRayTracingProgram) {
    auto Result = ShaderCompiler::Get().CompileRayTracing(MakeCompileDesc(m_ShaderPath));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    ASSERT_EQ(Result->Code.Target, ShaderTarget::SPIRV);
    EXPECT_FALSE(Result->Code.Data.empty());
    EXPECT_EQ(Result->RayGenerationEntryPointName, "rayGenMain");
    ASSERT_EQ(Result->MissEntryPointNames.size(), 1);
    EXPECT_EQ(Result->MissEntryPointNames[0], "missMain");
    ASSERT_EQ(Result->HitGroups.size(), 1);
    EXPECT_EQ(Result->HitGroups[0].Type, ShaderRayTracingHitGroupType::Triangles);
    ASSERT_TRUE(Result->HitGroups[0].ClosestHitEntryPointName.has_value());
    EXPECT_EQ(*Result->HitGroups[0].ClosestHitEntryPointName, "closestHitMain");
    EXPECT_FALSE(Result->HitGroups[0].AnyHitEntryPointName.has_value());
    EXPECT_FALSE(Result->HitGroups[0].IntersectionEntryPointName.has_value());
    EXPECT_TRUE(Result->Reflection.VertexInputs.empty());
}

TEST_F(RayTracingCompilerTest, ReflectsTopLevelAccelerationStructureAndStorageOutput) {
    auto Result = ShaderCompiler::Get().CompileRayTracing(MakeCompileDesc(m_ShaderPath));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto TlasLocation = Result->Reflection.FindBinding("g_tlas");
    ASSERT_TRUE(TlasLocation.has_value());
    EXPECT_EQ(TlasLocation->first, 0U);
    const auto& Tlas = TlasLocation->second;
    EXPECT_EQ(Tlas.BindingIndex, 0U);
    EXPECT_EQ(Tlas.Type, ShaderResourceType::AccelerationStructure);

    const auto OutputLocation = Result->Reflection.FindBinding("g_output");
    ASSERT_TRUE(OutputLocation.has_value());
    EXPECT_EQ(OutputLocation->first, 0U);
    const auto& Output = OutputLocation->second;
    EXPECT_EQ(Output.BindingIndex, 1U);
    EXPECT_EQ(Output.Type, ShaderResourceType::Texture);
    EXPECT_EQ(Output.Access, ShaderBindingAccess::ReadWrite);
}

TEST_F(RayTracingCompilerTest, ReflectsParameterBlockTopLevelAccelerationStructure) {
    auto Result = ShaderCompiler::Get().CompileRayTracing(MakeCompileDesc(m_ParameterBlockShaderPath));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto TlasBinding = Result->Reflection.FindBinding("g_rayTracingResources.tlas");
    ASSERT_TRUE(TlasBinding.has_value());
    const auto& Tlas = TlasBinding->second;
    EXPECT_EQ(Tlas.Type, ShaderResourceType::AccelerationStructure);

    const auto OutputBinding = Result->Reflection.FindBinding("g_rayTracingResources.output");
    ASSERT_TRUE(OutputBinding.has_value());
    const auto& Output = OutputBinding->second;
    EXPECT_EQ(Output.Type, ShaderResourceType::Texture);
    EXPECT_EQ(Output.Access, ShaderBindingAccess::ReadWrite);
}

TEST_F(RayTracingCompilerTest, CompilesPhysicalStorageBdaAndReflectsFixedMetadataBinding) {
    auto Result = ShaderCompiler::Get().CompileRayTracing(MakeCompileDesc(m_BdaShaderPath));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();
    ASSERT_EQ(Result->Code.Target, ShaderTarget::SPIRV);
    EXPECT_FALSE(Result->Code.Data.empty());

    const auto MetadataBinding = Result->Reflection.FindBinding("g_bdaMetadata.metadata");
    ASSERT_TRUE(MetadataBinding.has_value());
    const auto& Metadata = MetadataBinding->second;
    EXPECT_EQ(Metadata.Type, ShaderResourceType::StorageBuffer);
    EXPECT_EQ(Metadata.ArrayCount, 1U);
}

TEST_F(RayTracingCompilerTest, CompilesMultipleMissEntriesAndHitGroups) {
    auto Result = ShaderCompiler::Get().CompileRayTracing(RayTracingCompileDesc{
        .RayGeneration = ShaderEntry{.SourcePath = m_MultipleHitGroupsShaderPath,
                                     .EntryPoint = "rayGenMain",
                                     .Backend    = ShaderBackend::Slang},
        .MissEntries =
            {
                ShaderEntry{.SourcePath = m_MultipleHitGroupsShaderPath,
                            .EntryPoint = "missMain",
                            .Backend    = ShaderBackend::Slang},
                ShaderEntry{.SourcePath = m_MultipleHitGroupsShaderPath,
                            .EntryPoint = "secondaryMissMain",
                            .Backend    = ShaderBackend::Slang},
            },
        .HitGroups =
            {
                RayTracingHitGroupCompileDesc{
                    .Type       = ShaderRayTracingHitGroupType::Triangles,
                    .ClosestHit = ShaderEntry{.SourcePath = m_MultipleHitGroupsShaderPath,
                                              .EntryPoint = "closestHitMain",
                                              .Backend    = ShaderBackend::Slang},
                },
                RayTracingHitGroupCompileDesc{
                    .Type       = ShaderRayTracingHitGroupType::Triangles,
                    .ClosestHit = ShaderEntry{.SourcePath = m_MultipleHitGroupsShaderPath,
                                              .EntryPoint = "secondaryClosestHitMain",
                                              .Backend    = ShaderBackend::Slang},
                },
            },
    });
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();
    EXPECT_EQ(Result->MissEntryPointNames.size(), 2U);
    EXPECT_EQ(Result->MissEntryPointNames[0], "missMain");
    EXPECT_EQ(Result->MissEntryPointNames[1], "secondaryMissMain");
    EXPECT_EQ(Result->HitGroups.size(), 2U);
    EXPECT_EQ(Result->HitGroups[0].Type, ShaderRayTracingHitGroupType::Triangles);
    EXPECT_EQ(Result->HitGroups[0].ClosestHitEntryPointName, "closestHitMain");
    EXPECT_EQ(Result->HitGroups[1].Type, ShaderRayTracingHitGroupType::Triangles);
    EXPECT_EQ(Result->HitGroups[1].ClosestHitEntryPointName, "secondaryClosestHitMain");
}
TEST_F(RayTracingCompilerTest, MissingRayGenerationEntryReportsContext) {
    auto Desc                     = MakeCompileDesc(m_ShaderPath);
    Desc.RayGeneration.EntryPoint = "doesNotExist";

    auto Result = ShaderCompiler::Get().CompileRayTracing(Desc);
    ASSERT_FALSE(Result.has_value());
    EXPECT_NE(Result.error().ToString().find("Entry point 'doesNotExist' not found"), String::npos)
        << Result.error().ToString();
}

TEST_F(RayTracingCompilerTest, StageMismatchReportsContext) {
    auto Desc                     = MakeCompileDesc(m_ShaderPath);
    Desc.RayGeneration.EntryPoint = "missMain";

    auto Result = ShaderCompiler::Get().CompileRayTracing(Desc);
    ASSERT_FALSE(Result.has_value());
    EXPECT_NE(Result.error().ToString().find("not a Ray-generation shader"), String::npos) << Result.error().ToString();
}

TEST_F(RayTracingCompilerTest, TriangleHitGroupRequiresClosestHitEntry) {
    auto Desc                    = MakeCompileDesc(m_ShaderPath);
    Desc.HitGroups[0].ClosestHit = std::nullopt;

    auto Result = ShaderCompiler::Get().CompileRayTracing(Desc);
    ASSERT_FALSE(Result.has_value());
    EXPECT_NE(Result.error().ToString().find("requires a closest-hit entry point"), String::npos)
        << Result.error().ToString();
}
