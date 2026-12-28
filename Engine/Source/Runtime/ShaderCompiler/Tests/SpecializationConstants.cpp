/// @file   SpecializationConstants.cpp
/// @brief  Tests for [SpecializationConstant] reflection and SPIR-V emission.

#include <gtest/gtest.h>

import Core;
import Shader;
import ShaderCompiler;
import std;

using namespace SoulEngine;
// Helpers

static auto CompileComputeForReflection(const Path& SourcePath, StringView Entry = "computeMain")
    -> std::expected<ShaderComputeProgram, ErrorMessage> {
    return ShaderCompiler::Get().CompileCompute(ComputeCompileDesc{
        .Compute = ShaderEntry{.SourcePath = SourcePath, .EntryPoint = String(Entry), .Backend = ShaderBackend::Slang},
    });
}

class SpecializationConstantTest : public ::testing::Test {
  protected:
    static inline Path m_SlangDir = {};

    static auto SetUpTestSuite() -> void {
        const char* TestSourceDir = std::getenv("SOUL_ENGINE_TEST_SOURCE_DIR");
        ASSERT_NE(TestSourceDir, nullptr) << "Missing SOUL_ENGINE_TEST_SOURCE_DIR";

        m_SlangDir = Path(TestSourceDir) / "Slang";

        auto Source = ReadFile(ShaderPath("ReflectionSpecializationConstants.slang"));
        ASSERT_TRUE(Source.has_value()) << Source.error().ToString();
    }

    [[nodiscard]] static auto ShaderPath(StringView Name) -> Path {
        return m_SlangDir / Path(String(Name));
    }
};
// SpecializationConstant reflection

TEST_F(SpecializationConstantTest, ReflectionEntries) {
    auto Result = CompileComputeForReflection(ShaderPath("ReflectionSpecializationConstants.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    const auto& Constants = Result->Reflection.SpecializationConstants;
    ASSERT_EQ(Constants.size(), 12UL);

    const auto FindByPath = [&Constants](StringView ParameterPath) {
        return std::ranges::find(Constants, ParameterPath, &ShaderSpecializationConstant::ParameterPath);
    };

    // bool constant: integer-channel default reads back as 0/1.
    const auto BoolIt = FindByPath("kIsInputEnvironmentMap");
    ASSERT_NE(BoolIt, Constants.end());
    EXPECT_EQ(BoolIt->ConstantId, 0U);
    EXPECT_EQ(BoolIt->ScalarType, ShaderScalarType::Bool);
    ASSERT_TRUE(BoolIt->DefaultValue.has_value());
    EXPECT_EQ(*BoolIt->DefaultValue, 1);

    // int constant: default available through the Slang integer channel.
    const auto IntIt = FindByPath("kSeedValue");
    ASSERT_NE(IntIt, Constants.end());
    EXPECT_EQ(IntIt->ConstantId, 1U);
    EXPECT_EQ(IntIt->ScalarType, ShaderScalarType::Int32);
    ASSERT_TRUE(IntIt->DefaultValue.has_value());
    EXPECT_EQ(*IntIt->DefaultValue, 7);

    // float constant: the Slang API exposes no float default getter, so the reflected default stays unknown.
    const auto FloatIt = FindByPath("kScale");
    ASSERT_NE(FloatIt, Constants.end());
    EXPECT_EQ(FloatIt->ConstantId, 2U);
    EXPECT_EQ(FloatIt->ScalarType, ShaderScalarType::Float32);
    EXPECT_FALSE(FloatIt->DefaultValue.has_value());

    const std::array ExpectedTypes{
        std::pair{"kInt8", ShaderScalarType::Int8},
        std::pair{"kUint8", ShaderScalarType::Uint8},
        std::pair{"kInt16", ShaderScalarType::Int16},
        std::pair{"kUint16", ShaderScalarType::Uint16},
        std::pair{"kUint32", ShaderScalarType::Uint32},
        std::pair{"kInt64", ShaderScalarType::Int64},
        std::pair{"kUint64", ShaderScalarType::Uint64},
        std::pair{"kFloat16", ShaderScalarType::Float16},
        std::pair{"kFloat64", ShaderScalarType::Float64},
    };
    for (size_t Index = 0; Index < ExpectedTypes.size(); ++Index) {
        const auto& [Name, Type] = ExpectedTypes[Index];
        const auto It            = FindByPath(Name);
        ASSERT_NE(It, Constants.end()) << Name;
        EXPECT_EQ(It->ConstantId, Index + 3) << Name;
        EXPECT_EQ(It->ScalarType, Type) << Name;
    }
}
// SPIR-V spec-constant emission

TEST_F(SpecializationConstantTest, SpirvEmitsSpecConstants) {
    auto Result = CompileComputeForReflection(ShaderPath("ReflectionSpecializationConstants.slang"));
    ASSERT_TRUE(Result.has_value()) << Result.error().ToString();

    ASSERT_EQ(Result->Code.Target, ShaderTarget::SPIRV);
    ASSERT_EQ(Result->Code.Data.size() % sizeof(Uint32), 0U);
    const auto Code =
        std::span(reinterpret_cast<const Uint32*>(Result->Code.Data.data()), Result->Code.Data.size() / sizeof(Uint32));
    ASSERT_GE(Code.size(), 5UL);
    EXPECT_EQ(Code[0], 0x07230203UL);

    // Slang may emit OpSpecConstantTrue (48) / OpSpecConstantFalse (49) or OpSpecConstant (50); all carry the
    // SpecId decoration (decoration 1) via OpDecorate (71). The fixture uses every declared constant.
    constexpr std::array<Uint32, 3> SpecConstantOpcodes{48U, 49U, 50U};
    Uint32                          SpecConstantCount = 0;
    Uint32                          SpecIdDecorations = 0;
    for (size_t Index = 5; Index < Code.size();) {
        const Uint32 WordCount = Code[Index] >> 16U;
        const Uint32 Opcode    = Code[Index] & 0xFFFFU;
        if (std::ranges::find(SpecConstantOpcodes, Opcode) != SpecConstantOpcodes.end())
            ++SpecConstantCount;
        if (Opcode == 71U && WordCount >= 3U && Index + 2 < Code.size() && Code[Index + 2] == 1U)
            ++SpecIdDecorations;
        if (WordCount == 0U)
            break; // Defensive: malformed stream would loop forever.
        Index += WordCount;
    }
    EXPECT_EQ(SpecConstantCount, 12U);
    EXPECT_EQ(SpecIdDecorations, 12U);
}
