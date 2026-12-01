#include <gtest/gtest.h>

import Core;
import RHI;
import RHIVulkan.Pipeline;
import Shader;
import std;

using namespace SoulEngine;

TEST(PipelineSpecializationTest, PacksMixedWidthsAndExactScalarBits) {
    ShaderReflection        Reflection;
    RHIComputePipelineState State;
    std::vector<std::byte>  ExpectedBytes;
    std::vector<size_t>     ExpectedOffsets;
    std::vector<size_t>     ExpectedSizes;

    const auto Add = [&]<typename T>(StringView Name, ShaderScalarType Type, T Value) -> void {
        const Uint32 Id = static_cast<Uint32>(Reflection.SpecializationConstants.size() + 7);
        Reflection.SpecializationConstants.push_back(
            {.ParameterPath = String(Name), .ConstantId = Id, .ScalarType = Type});
        State.AddSpecializationConstant(Name, Value);

        using PackedType  = std::conditional_t<std::same_as<T, bool>, Uint32, T>;
        const auto Packed = static_cast<PackedType>(Value);
        const auto Bytes  = std::as_bytes(std::span{&Packed, 1});
        ExpectedOffsets.push_back(ExpectedBytes.size());
        ExpectedSizes.push_back(Bytes.size());
        ExpectedBytes.insert(ExpectedBytes.end(), Bytes.begin(), Bytes.end());
    };

    Add("NarrowSigned", ShaderScalarType::Int8, Int8{-7});
    Add("WideFloat", ShaderScalarType::Float64, Float64{-0.0});
    Add("NarrowUnsigned", ShaderScalarType::Uint8, Uint8{251});
    Add("MediumSigned", ShaderScalarType::Int16, Int16{-493});
    Add("Enabled", ShaderScalarType::Bool, true);
    Add("MediumUnsigned", ShaderScalarType::Uint16, Uint16{65351});
    Add("Half", ShaderScalarType::Float16, Float16{1.5});
    Add("StandardSigned", ShaderScalarType::Int32, Int32{-13579});
    Add("StandardUnsigned", ShaderScalarType::Uint32, Uint32{7654321});
    Add("Scale", ShaderScalarType::Float32, Float32{-0.0f});
    Add("WideSigned", ShaderScalarType::Int64, Int64{-0x0102030405060708LL});
    Add("WideUnsigned", ShaderScalarType::Uint64, Uint64{0xf102030405060708ULL});
    Add("Disabled", ShaderScalarType::Bool, false);
    Reflection.SpecializationConstants.push_back(
        {.ParameterPath = "Defaulted", .ConstantId = 80, .ScalarType = ShaderScalarType::Uint32});

    const std::expected<VulkanSpecializationData, ErrorMessage> Data =
        BuildVulkanSpecializationData(State.SpecializationConstants, Reflection);
    ASSERT_TRUE(Data.has_value()) << Data.error().ToString();
    const auto Info = Data->GetInfo();
    ASSERT_TRUE(Info.has_value());
    ASSERT_EQ(Info->mapEntryCount, ExpectedSizes.size());
    ASSERT_EQ(Info->dataSize, ExpectedBytes.size());
    for (size_t Index = 0; Index < ExpectedSizes.size(); ++Index) {
        const auto& Entry = Info->pMapEntries[Index];
        EXPECT_EQ(Entry.constantID, Index + 7);
        EXPECT_EQ(Entry.offset, ExpectedOffsets[Index]);
        EXPECT_EQ(Entry.size, ExpectedSizes[Index]);
    }
    EXPECT_TRUE(
        std::ranges::equal(std::span{static_cast<const std::byte*>(Info->pData), Info->dataSize}, ExpectedBytes));
}

TEST(PipelineSpecializationTest, RejectsInvalidOverrides) {
    const ShaderReflection Reflection{
        .SpecializationConstants =
            {
                {.ParameterPath = "Enabled", .ConstantId = 7, .ScalarType = ShaderScalarType::Bool},
                {.ParameterPath = "Other", .ConstantId = 7, .ScalarType = ShaderScalarType::Bool},
            },
    };
    RHIComputePipelineState WrongType;
    WrongType.AddSpecializationConstant("Enabled", Uint32{1});
    EXPECT_FALSE(BuildVulkanSpecializationData(WrongType.SpecializationConstants, Reflection));

    RHIRayTracingPipelineState SameId;
    SameId.AddSpecializationConstant("Enabled", true);
    SameId.AddSpecializationConstant("Other", false);
    EXPECT_FALSE(BuildVulkanSpecializationData(SameId.SpecializationConstants, Reflection));

    const auto Data = BuildVulkanSpecializationData({}, Reflection);
    ASSERT_TRUE(Data.has_value());
    EXPECT_FALSE(Data->GetInfo().has_value());
}
