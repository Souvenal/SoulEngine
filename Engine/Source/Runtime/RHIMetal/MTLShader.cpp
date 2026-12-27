module;

#include <Metal/Metal.hpp>
#include <spirv_cross/spirv_cross_c.h>

module RHIMetal.RenderDevice:Shader;

import Core;
import Shader;
import RHI;
import std;

namespace SoulEngine {

/// @brief Reserve separate buffer ranges for reflected resources, vertex streams and implicit arguments.
constexpr Uint32 MetalVertexBase = 20;
constexpr Uint32 MetalHeapSlot   = 28;
constexpr Uint32 MetalPushSlot   = 29;

/// @brief Keep the native function and only the bindings consumed by this entry point.
struct MetalStage {
    /// @brief Each reflected array owns a contiguous range in one Metal resource namespace.
    struct SlotRange {
        Uint32             First;
        Uint32             Count;
        ShaderResourceType Type;
    };
    NS::SharedPtr<MTL::Function>          Function;
    std::unordered_map<String, SlotRange> Slots;
    std::vector<ShaderPushConstant>       Push;
    MTL::Size                             Threads    = {};
    bool                                  IsBindless = false;
};

/// @brief Match the scalar representation copied by RHISpecializationConstant.
[[nodiscard]] auto MetalConstantType(ShaderScalarType Type) -> MTL::DataType {
    switch (Type) {
    case ShaderScalarType::Bool:
        return MTL::DataTypeBool;
    case ShaderScalarType::Int8:
        return MTL::DataTypeChar;
    case ShaderScalarType::Uint8:
        return MTL::DataTypeUChar;
    case ShaderScalarType::Int16:
        return MTL::DataTypeShort;
    case ShaderScalarType::Uint16:
        return MTL::DataTypeUShort;
    case ShaderScalarType::Int32:
        return MTL::DataTypeInt;
    case ShaderScalarType::Uint32:
        return MTL::DataTypeUInt;
    case ShaderScalarType::Int64:
        return MTL::DataTypeLong;
    case ShaderScalarType::Uint64:
        return MTL::DataTypeULong;
    case ShaderScalarType::Float16:
        return MTL::DataTypeHalf;
    case ShaderScalarType::Float32:
        return MTL::DataTypeFloat;
    default:
        return MTL::DataTypeNone;
    }
}

/// @brief Translate the selected SPIR-V entry point and preserve the RHI parameter paths for encoding.
[[nodiscard]] auto CompileMetalStage(MTL::Device&                               Device,
                                     std::span<const Uint32>                    Code,
                                     const String&                              Entry,
                                     SpvExecutionModel                          Model,
                                     const ShaderReflection&                    Reflection,
                                     std::span<const RHISpecializationConstant> Overrides,
                                     std::span<const RHIColorAttachmentState>   Colors = {})
    -> std::expected<MetalStage, ErrorMessage> {
    if (Code.empty() || Entry.empty())
        return std::unexpected(ErrorMessage("Missing Metal shader code or entry point"));

    spvc_context Context = nullptr;
    if (spvc_context_create(&Context) != SPVC_SUCCESS)
        return std::unexpected(ErrorMessage("Failed to create SPIRV-Cross context"));
    // NOLINT-RAW-MEM: the C context owns all compiler objects and generated strings.
    const std::unique_ptr<spvc_context_s, decltype(&spvc_context_destroy)> Owner(Context, spvc_context_destroy);
    const auto Failure = [&]() -> std::unexpected<ErrorMessage> {
        return std::unexpected(
            ErrorMessage(Format("SPIRV-Cross '{}': {}", Entry, spvc_context_get_last_error_string(Context))));
    };
    spvc_parsed_ir        IR       = nullptr;
    spvc_compiler         Compiler = nullptr;
    spvc_compiler_options Options  = nullptr;
    if (spvc_context_parse_spirv(Context, Code.data(), Code.size(), &IR) != SPVC_SUCCESS ||
        spvc_context_create_compiler(Context, SPVC_BACKEND_MSL, IR, SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &Compiler) !=
            SPVC_SUCCESS ||
        spvc_compiler_set_entry_point(Compiler, Entry.c_str(), Model) != SPVC_SUCCESS ||
        spvc_compiler_create_compiler_options(Compiler, &Options) != SPVC_SUCCESS ||
        spvc_compiler_options_set_uint(Options, SPVC_COMPILER_OPTION_MSL_VERSION, SPVC_MAKE_MSL_VERSION(3, 0, 0)) !=
            SPVC_SUCCESS)
        return Failure();

    // Metal requires at least as many output components as the destination, including RGB normals in RGBA.
    if (!Colors.empty()) {
        if (spvc_compiler_options_set_bool(
                Options, SPVC_COMPILER_OPTION_MSL_PAD_FRAGMENT_OUTPUT_COMPONENTS, SPVC_TRUE) != SPVC_SUCCESS)
            return Failure();
        for (Uint32 I = 0; I < Colors.size(); ++I) {
            Uint32 Components = 4;
            switch (Colors[I].Format) {
            case RHIFormat::R32_UINT:
            case RHIFormat::R32_SFLOAT:
            case RHIFormat::R8_UNORM:
                Components = 1;
                break;
            case RHIFormat::R8G8_UNORM:
            case RHIFormat::R32G32_SFLOAT:
                Components = 2;
                break;
            default:
                break;
            }
            if (spvc_compiler_msl_set_fragment_output_components(Compiler, I, Components) != SPVC_SUCCESS)
                return Failure();
        }
    }

    // Discrete resources use native slots. Only the unbounded texture heap needs a device argument buffer.
    const auto Map = [&](Uint32 Set, Uint32 Binding, Uint32 Slot, Uint32 Count = 1) -> bool {
        spvc_msl_resource_binding_2 Resource;
        spvc_msl_resource_binding_init_2(&Resource);
        Resource.stage      = Model;
        Resource.desc_set   = Set;
        Resource.binding    = Binding;
        Resource.count      = Count;
        Resource.msl_buffer = Resource.msl_sampler = Resource.msl_texture = Slot;
        return spvc_compiler_msl_add_resource_binding_2(Compiler, &Resource) == SPVC_SUCCESS;
    };
    if (Reflection.BindlessSpace) {
        const auto Set = *Reflection.BindlessSpace;
        if (spvc_compiler_options_set_bool(Options, SPVC_COMPILER_OPTION_MSL_ARGUMENT_BUFFERS, SPVC_TRUE) !=
                SPVC_SUCCESS ||
            spvc_compiler_options_set_uint(Options, SPVC_COMPILER_OPTION_MSL_ARGUMENT_BUFFERS_TIER, 1) !=
                SPVC_SUCCESS ||
            spvc_compiler_msl_set_argument_buffer_device_address_space(Compiler, Set, SPVC_TRUE) != SPVC_SUCCESS ||
            !Map(Set, SPVC_MSL_ARGUMENT_BUFFER_BINDING, MetalHeapSlot))
            return Failure();
    }
    if (!Map(SPVC_MSL_PUSH_CONSTANT_DESC_SET, SPVC_MSL_PUSH_CONSTANT_BINDING, MetalPushSlot) ||
        spvc_compiler_install_compiler_options(Compiler, Options) != SPVC_SUCCESS)
        return Failure();

    MetalStage Stage;
    Uint32     Buffers = 0, Textures = 0, Samplers = 0;
    for (const auto& Set : Reflection.BindingSets) {
        if (Set.SetIndex == Reflection.BindlessSpace)
            continue;
        if (spvc_compiler_msl_add_discrete_descriptor_set(Compiler, Set.SetIndex) != SPVC_SUCCESS)
            return Failure();
        for (const auto& Binding : Set.Bindings) {
            auto&        Slot  = Binding.Type == ShaderResourceType::Texture   ? Textures
                                 : Binding.Type == ShaderResourceType::Sampler ? Samplers
                                                                               : Buffers;
            const Uint32 Limit = Binding.Type == ShaderResourceType::Texture   ? 128
                                 : Binding.Type == ShaderResourceType::Sampler ? 16
                                                                               : MetalVertexBase;
            if (!Binding.ArrayCount || Binding.ArrayCount > Limit - Slot)
                return std::unexpected(
                    ErrorMessage(Format("Metal slot limit exceeded for '{}'", Binding.ParameterPath)));
            if (!Map(Set.SetIndex, Binding.BindingIndex, Slot, Binding.ArrayCount))
                return Failure();
            Stage.Slots.emplace(Binding.ParameterPath, MetalStage::SlotRange{Slot, Binding.ArrayCount, Binding.Type});
            Slot += Binding.ArrayCount;
        }
    }
    const char* Source = nullptr;
    if (spvc_compiler_compile(Compiler, &Source) != SPVC_SUCCESS)
        return Failure();
    for (const auto& Set : Reflection.BindingSets)
        for (const auto& Binding : Set.Bindings)
            if (!spvc_compiler_msl_is_resource_used(Compiler, Model, Set.SetIndex, Binding.BindingIndex))
                Stage.Slots.erase(Binding.ParameterPath);
    Stage.Push       = Reflection.PushConstants;
    Stage.IsBindless = Reflection.BindlessSpace.has_value();
    if (Model == SpvExecutionModelGLCompute) {
        const auto Size = [&](Uint32 Axis) -> Uint32 {
            return spvc_compiler_get_execution_mode_argument_by_index(Compiler, SpvExecutionModeLocalSize, Axis);
        };
        Stage.Threads = MTL::Size::Make(Size(0), Size(1), Size(2));
        if (!Stage.Threads.width || !Stage.Threads.height || !Stage.Threads.depth)
            return std::unexpected(ErrorMessage("Missing Metal compute threadgroup dimensions"));
    }

    NS::Error* Error = nullptr;
    auto       Library =
        NS::TransferPtr(Device.newLibrary(NS::String::string(Source, NS::UTF8StringEncoding), nullptr, &Error));
    if (!Library)
        return std::unexpected(ErrorMessage(Format(
            "Metal compile '{}': {}", Entry, Error ? Error->localizedDescription()->utf8String() : "unknown error")));
    const auto* Name         = spvc_compiler_get_cleansed_entry_point_name(Compiler, Entry.c_str(), Model);
    auto*       FunctionName = NS::String::string(Name, NS::UTF8StringEncoding);
    if (Reflection.SpecializationConstants.empty() && Overrides.empty()) {
        Stage.Function = NS::TransferPtr(Library->newFunction(FunctionName));
    } else {
        // Even with no overrides, specialize with an empty value set to apply the shader defaults.
        auto                       Values = NS::TransferPtr(MTL::FunctionConstantValues::alloc()->init());
        std::unordered_set<Uint32> Assigned;
        for (const auto& Value : Overrides) {
            const auto Path     = Value.GetParameterPath();
            const auto Constant = Reflection.FindSpecializationConstant(Path);
            const auto Type     = MetalConstantType(Value.GetScalarType());
            if (!Constant || Constant->get().ScalarType != Value.GetScalarType() || Type == MTL::DataTypeNone ||
                !Assigned.insert(Constant->get().ConstantId).second)
                return std::unexpected(ErrorMessage(Format("Invalid Metal function constant '{}'", Path)));
            Values->setConstantValue(Value.GetBytes().data(), Type, Constant->get().ConstantId);
        }
        Stage.Function = NS::TransferPtr(Library->newFunction(FunctionName, Values.get(), &Error));
    }
    if (!Stage.Function)
        return std::unexpected(
            ErrorMessage(Format("Metal function '{}': {}",
                                Entry,
                                Error ? Error->localizedDescription()->utf8String() : "missing entry point")));
    return Stage;
}

} // namespace SoulEngine
