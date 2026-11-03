#include <gtest/gtest.h>

import Core;
import Renderer.EditorPasses.SelectionMaskPass;
import Renderer.Raster.GeometryPass;
import Shader;
import ShaderCompiler;
import std;

using namespace SoulEngine;

class RasterShaderCompilationTest : public testing::Test {
  protected:
    static auto SetUpTestSuite() -> void {
        const auto* TestSourceDir = std::getenv("SOUL_ENGINE_TEST_SOURCE_DIR");
        ASSERT_NE(TestSourceDir, nullptr) << "Missing SOUL_ENGINE_TEST_SOURCE_DIR";
        m_TestSourceDir      = Path(TestSourceDir);
        const auto EngineDir = m_TestSourceDir.parent_path().parent_path().parent_path().parent_path();
        EnginePaths::Get().Init(EngineDir);
    }

    [[nodiscard]] static auto CompileCompute(const Path& SourcePath, StringView EntryPoint)
        -> std::expected<ShaderComputeProgram, ErrorMessage> {
        const std::vector IncludeDirs{EnginePaths::Get().EngineShadersDirPath()};
        return ShaderCompiler::Get().CompileCompute(ComputeCompileDesc{
            .Compute     = ShaderEntry{.SourcePath = SourcePath, .EntryPoint = String(EntryPoint)},
            .IncludeDirs = IncludeDirs,
        });
    }

    [[nodiscard]] static auto CompileGraphics(const Path& SourcePath, StringView VertexEntry, StringView FragmentEntry)
        -> std::expected<ShaderGraphicsProgram, ErrorMessage> {
        const std::vector IncludeDirs{EnginePaths::Get().EngineShadersDirPath()};
        return ShaderCompiler::Get().CompileGraphics(GraphicsCompileDesc{
            .Vertex      = ShaderEntry{.SourcePath = SourcePath, .EntryPoint = String(VertexEntry)},
            .Fragment    = ShaderEntry{.SourcePath = SourcePath, .EntryPoint = String(FragmentEntry)},
            .IncludeDirs = IncludeDirs,
        });
    }

    inline static Path m_TestSourceDir = {};
};

TEST_F(RasterShaderCompilationTest, CullingAndSelectionFilterUseTheIndexedCommandAbi) {
    const std::array Consumers{
        m_TestSourceDir / "Slang" / "CullingIndexedCommandConsumer.slang",
        m_TestSourceDir / "Slang" / "SelectionIndexedCommandConsumer.slang",
    };
    for (const auto& Consumer : Consumers) {
        auto Result = CompileCompute(Consumer, "computeMain");
        ASSERT_TRUE(Result.has_value()) << Result.error().ToString();
        EXPECT_FALSE(Result->Code.empty());
    }
}

TEST_F(RasterShaderCompilationTest, CullingAndSelectionFilterEntriesCompileAndReflectResources) {
    const auto&                                      ShaderDir = EnginePaths::Get().EngineShadersDirPath();
    const std::array<std::pair<Path, StringView>, 2> Entries{
        std::pair{ShaderDir / "Raster" / "CullingCompute.slang", StringView{"cullMain"}},
        std::pair{ShaderDir / "Editor" / "SelectionFilter.slang", StringView{"filterMain"}},
    };
    for (const auto& [SourcePath, EntryPoint] : Entries) {
        auto Result = CompileCompute(SourcePath, EntryPoint);
        ASSERT_TRUE(Result.has_value()) << Result.error().ToString();
        EXPECT_FALSE(Result->Code.empty());
        EXPECT_FALSE(Result->Reflection.BindingSets.empty());
    }
}

TEST_F(RasterShaderCompilationTest, VertexInputEntryReflectsFourAttributes) {
    auto Request = VertexInputGeometryPass::BuildPipelineRequest();
    Request.Shader.IncludeDirs.push_back(EnginePaths::Get().EngineShadersDirPath());
    auto Result = ShaderCompiler::Get().CompileGraphics(Request.Shader);
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();
    ASSERT_EQ(Result->Reflection.VertexInputs.size(), 4u);

    const std::array<StringView, 4> ExpectedSemantics{"POSITION", "NORMAL", "TANGENT", "TEXCOORD"};
    const std::array<Uint32, 4>     ExpectedColumns{3, 3, 4, 2};
    for (std::size_t Index = 0; Index < ExpectedSemantics.size(); ++Index) {
        const auto& Input = Result->Reflection.VertexInputs[Index];
        EXPECT_EQ(Input.SemanticName, ExpectedSemantics[Index]);
        EXPECT_EQ(Input.SemanticIndex, 0u);
        ASSERT_TRUE(Input.Location.has_value());
        EXPECT_EQ(*Input.Location, Index);
        EXPECT_EQ(Input.ValueType.ScalarType, ShaderScalarType::Float32);
        EXPECT_EQ(Input.ValueType.RowCount, 1u);
        EXPECT_EQ(Input.ValueType.ColumnCount, ExpectedColumns[Index]);
    }
    EXPECT_FALSE(Result->Reflection.FindBinding("g_rasterPulling.geometryTable.records").has_value());
}

TEST_F(RasterShaderCompilationTest, SelectionVertexInputEntryReflectsPositionUvAndSharedDrawResources) {
    auto Request = VertexInputSelectionMaskPass::BuildPipelineRequest();
    Request.Shader.IncludeDirs.push_back(EnginePaths::Get().EngineShadersDirPath());
    auto Result = ShaderCompiler::Get().CompileGraphics(Request.Shader);
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();
    ASSERT_EQ(Result->Reflection.VertexInputs.size(), 2u);

    const std::array<StringView, 2> ExpectedSemantics{"POSITION", "TEXCOORD"};
    const std::array<Uint32, 2>     ExpectedColumns{3, 2};
    for (std::size_t Index = 0; Index < ExpectedSemantics.size(); ++Index) {
        const auto& Input = Result->Reflection.VertexInputs[Index];
        EXPECT_EQ(Input.SemanticName, ExpectedSemantics[Index]);
        EXPECT_EQ(Input.SemanticIndex, 0u);
        ASSERT_TRUE(Input.Location.has_value());
        EXPECT_EQ(*Input.Location, Index);
        EXPECT_EQ(Input.ValueType.ScalarType, ShaderScalarType::Float32);
        EXPECT_EQ(Input.ValueType.RowCount, 1u);
        EXPECT_EQ(Input.ValueType.ColumnCount, ExpectedColumns[Index]);
    }

    EXPECT_TRUE(Result->Reflection.FindBinding("g_selectionMaskDraw.instances").has_value());
    EXPECT_TRUE(Result->Reflection.FindBinding("g_selectionMaskDraw.materials").has_value());
    EXPECT_TRUE(Result->Reflection.FindBinding("g_selectionMaskFrameView.linearSampler").has_value());
    EXPECT_FALSE(Result->Reflection.FindBinding("g_selectionMaskPulling.geometryTable.records").has_value());
}

TEST_F(RasterShaderCompilationTest, VertexPullingUsesFixedFunctionIndexAndPullsOnlyAttributes) {
    auto Consumer =
        CompileGraphics(m_TestSourceDir / "Slang" / "VertexPullingLocalIndexConsumer.slang", "vertMain", "fragMain");
    ASSERT_TRUE(Consumer.has_value()) << Consumer.error().ToString();
    EXPECT_FALSE(Consumer->Code.empty());
    EXPECT_TRUE(Consumer->Reflection.VertexInputs.empty());

    const auto&      ShaderDir = EnginePaths::Get().EngineShadersDirPath();
    const std::array Programs{
        std::pair{ShaderDir / "Raster" / "RasterGeometry.slang", "g_rasterPulling.geometryTable.records"},
        std::pair{ShaderDir / "Editor" / "SelectionMask.slang", "g_selectionMaskPulling.geometryTable.records"},
    };
    for (const auto& [SourcePath, GeometryTablePath] : Programs) {
        auto Result = CompileGraphics(SourcePath, "vertMain", "fragMain");
        ASSERT_TRUE(Result.has_value()) << Result.error().ToString();
        EXPECT_FALSE(Result->Code.empty());
        EXPECT_TRUE(Result->Reflection.VertexInputs.empty());
        EXPECT_TRUE(Result->Reflection.FindBinding(GeometryTablePath).has_value());
    }
}
