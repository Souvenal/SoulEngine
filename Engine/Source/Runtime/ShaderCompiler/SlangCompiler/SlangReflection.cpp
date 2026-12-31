/// @file   SlangCompiler/SlangReflection.cpp
/// @brief  Slang shader reflection implementation.

module;

#include <slang.h>

module Slang.Reflection;

import Slang.Types;
import Slang.Utils;
import std;
import Core;
import Shader;

namespace SoulEngine {

// Reflection DFS
// The whole program interface is collected by one depth-first walk over the Slang variable tree. Two
// orthogonal dimensions meet at every node:
//
//   * Location coordinates accumulate along the path.  Slang reports every
//     variable's binding space / binding index relative to its enclosing
//     scope, so the walk accumulates a cursor: space -> descriptor set, slot
//     -> binding, PushConstantBuffer / Uniform categories -> byte offsets for
//     push constants.  A ParameterBlock is the space-boundary case: the block
//     variable reports its set through its binding index, and its fields
//     re-bind from slot zero inside that set.
//   * The type-layout kind drives recursion: containers (ParameterBlock,
//     struct) descend into their children, resource leaves emit bindings.
//
// Push constants and descriptor bindings are therefore emitted by the same walk instead of two separate
// extraction passes.

struct ReflectionCursor {
    String Path        = {};
    size_t Set         = 0; // binding-space axis
    size_t BindingBase = 0; // descriptor-slot axis
    size_t PushBase    = 0; // PushConstantBuffer axis (bytes)
    size_t UniformBase = 0; // Uniform axis (bytes)
};

struct ReflectionSinks {
    slang::ShaderReflection*                      ProgramLayout           = nullptr;
    std::map<Uint32, std::vector<ShaderBinding>>* BindingsBySet           = nullptr;
    std::map<Uint32, std::vector<ShaderBinding>>* StageBindingsBySet      = nullptr;
    std::vector<ShaderPushConstant>*              PushConstants           = nullptr;
    std::vector<ShaderSpecializationConstant>*    SpecializationConstants = nullptr;
};

[[nodiscard]] auto AppendPath(const String& Prefix, const char* Name) -> String;

[[nodiscard]] auto ToUint32LayoutValue(size_t Value, StringView ParameterPath, StringView Property)
    -> std::expected<Uint32, ErrorMessage> {
    if (Value == SLANG_UNKNOWN_SIZE || Value == SLANG_UNBOUNDED_SIZE || Value > std::numeric_limits<Uint32>::max())
        return std::unexpected(ErrorMessage(Format("Buffer member '{}' has unsupported {}", ParameterPath, Property)));
    return static_cast<Uint32>(Value);
}

/// @brief Collect struct fields and the dimensions and element fields of array members.
[[nodiscard]] auto CollectBufferMembers(slang::ShaderReflection*         ProgramLayout,
                                        slang::TypeLayoutReflection*     TypeLayout,
                                        slang::ParameterCategory         Category,
                                        const String&                    ParentPath,
                                        size_t                           ParentOffset,
                                        std::vector<ShaderBufferMember>& Members) -> std::expected<void, ErrorMessage> {
    if (!TypeLayout || TypeLayout->getKind() != slang::TypeReflection::Kind::Struct)
        return {};

    for (unsigned Index = 0; Index < TypeLayout->getFieldCount(); ++Index) {
        auto* Field       = TypeLayout->getFieldByIndex(Index);
        auto* FieldLayout = Field ? Field->getTypeLayout() : nullptr;
        if (!FieldLayout)
            continue;
        const String Path   = AppendPath(ParentPath, Field->getName());
        const auto   Offset = Field->getOffset(Category);
        if (Offset == SLANG_UNKNOWN_SIZE || Offset == SLANG_UNBOUNDED_SIZE ||
            ParentOffset > std::numeric_limits<Uint32>::max() ||
            Offset > std::numeric_limits<Uint32>::max() - ParentOffset)
            return std::unexpected(ErrorMessage(Format("Buffer member '{}' has unsupported offset", Path)));
        auto Size = ToUint32LayoutValue(FieldLayout->getSize(Category), Path, "size");
        if (!Size)
            return std::unexpected(std::move(Size.error()));
        const auto FieldOffset = static_cast<Uint32>(ParentOffset + Offset);
        auto       Stride      = ToUint32LayoutValue(FieldLayout->getStride(Category), Path, "stride");
        if (!Stride)
            return std::unexpected(std::move(Stride.error()));
        Members.push_back({.ParameterPath = Path,
                           .ValueType     = ToShaderValueType(FieldLayout),
                           .Offset        = FieldOffset,
                           .Size          = *Size,
                           .Stride        = *Stride});
        if (FieldLayout->getKind() == slang::TypeReflection::Kind::Struct) {
            if (auto R = CollectBufferMembers(ProgramLayout, FieldLayout, Category, Path, FieldOffset, Members); !R)
                return R;
        }
        if (FieldLayout->isArray()) {
            auto&  Member      = Members.back();
            String ElementPath = Path;

            // Walk each dimension once, then start the struct element's offsets at zero.
            do {
                auto Count = ToUint32LayoutValue(FieldLayout->getElementCount(ProgramLayout), Path, "element count");
                if (!Count)
                    return std::unexpected(std::move(Count.error()));
                auto ElementStride =
                    ToUint32LayoutValue(FieldLayout->getElementStride(static_cast<SlangParameterCategory>(Category)),
                                        Path,
                                        "element stride");
                if (!ElementStride)
                    return std::unexpected(std::move(ElementStride.error()));

                Member.ArrayDimensions.emplace_back(*Count, *ElementStride);
                ElementPath += "[]";
                FieldLayout  = FieldLayout->getElementTypeLayout();
                if (!FieldLayout)
                    return std::unexpected(
                        ErrorMessage(Format("Buffer member '{}' is missing its element layout", Path)));
            } while (FieldLayout->isArray());

            if (auto R = CollectBufferMembers(
                    ProgramLayout, FieldLayout, Category, ElementPath, 0, Member.ArrayElementMembers);
                !R)
                return R;
        }
    }
    return {};
}

/// @brief Extract the value layout of a constant buffer or a structured buffer element.
[[nodiscard]] auto ExtractBufferLayout(slang::ShaderReflection*     ProgramLayout,
                                       slang::TypeLayoutReflection* TypeLayout,
                                       slang::ParameterCategory     Category,
                                       const String& ParameterPath) -> std::expected<ShaderBufferLayout, ErrorMessage> {
    if (!TypeLayout)
        return std::unexpected(ErrorMessage(Format("Buffer '{}' is missing its type layout", ParameterPath)));
    if (TypeLayout->getKind() == slang::TypeReflection::Kind::Resource) {
        auto* ElementLayout = TypeLayout->getElementTypeLayout();
        if (!ElementLayout)
            return std::unexpected(ErrorMessage(Format("Buffer '{}' is missing its element layout", ParameterPath)));
        constexpr auto ElementCategory = slang::ParameterCategory::Uniform;
        auto Size = ToUint32LayoutValue(ElementLayout->getSize(ElementCategory), ParameterPath, "element size");
        if (!Size)
            return std::unexpected(std::move(Size.error()));
        auto Stride = ToUint32LayoutValue(ElementLayout->getStride(ElementCategory), ParameterPath, "element stride");
        if (!Stride)
            return std::unexpected(std::move(Stride.error()));
        ShaderBufferLayout Layout{.Size = *Size, .Stride = *Stride};
        if (ElementLayout->getKind() == slang::TypeReflection::Kind::Struct) {
            if (auto R = CollectBufferMembers(
                    ProgramLayout, ElementLayout, ElementCategory, ParameterPath, 0, Layout.Members);
                !R)
                return std::unexpected(R.error());
        }
        return Layout;
    }
    auto* ContentLayout = TypeLayout->getKind() == slang::TypeReflection::Kind::ConstantBuffer
                              ? TypeLayout->getElementTypeLayout()
                              : TypeLayout;
    if (!ContentLayout)
        return std::unexpected(ErrorMessage(Format("Buffer '{}' is missing its content layout", ParameterPath)));
    auto Size = ToUint32LayoutValue(ContentLayout->getSize(Category), ParameterPath, "size");
    if (!Size)
        return std::unexpected(std::move(Size.error()));
    auto Stride = ToUint32LayoutValue(ContentLayout->getStride(Category), ParameterPath, "stride");
    if (!Stride)
        return std::unexpected(std::move(Stride.error()));
    ShaderBufferLayout Layout{.Size = *Size, .Stride = *Stride};
    if (ContentLayout->getKind() == slang::TypeReflection::Kind::Struct) {
        if (auto R = CollectBufferMembers(ProgramLayout, ContentLayout, Category, ParameterPath, 0, Layout.Members); !R)
            return std::unexpected(R.error());
    }
    return Layout;
}

enum class ReflectionVisitMode {
    Full,             // global-scope parameters: bindings + push constants
    PushConstantsOnly // entry-point parameters: push constants only
};

constexpr auto UnknownBindingIndex = static_cast<unsigned>(SLANG_UNKNOWN_SIZE);

[[nodiscard]] auto AppendPath(const String& Prefix, const char* Name) -> String {
    const String Segment = Name ? String(Name) : String("<unnamed>");
    return Prefix.empty() ? Segment : Format("{}.{}", Prefix, Segment);
}

[[nodiscard]] auto ExtractArrayCount(slang::ShaderReflection*     ProgramLayout,
                                     slang::TypeLayoutReflection* TypeLayout,
                                     StringView ParameterName) -> std::expected<Uint32, ErrorMessage> {
    if (!TypeLayout || !TypeLayout->isArray())
        return 1U;

    // Slang needs the full program layout to resolve array element counts, especially for arrays whose size
    // is derived after composition/linking.
    const auto ElementCount = TypeLayout->getElementCount(ProgramLayout);
    if (ElementCount == SLANG_UNKNOWN_SIZE) {
        return std::unexpected(
            ErrorMessage(Format("Shader parameter '{}' has an unsupported array count in reflection", ParameterName)));
    }

    // Normalize runtime-array sentinels into the backend-independent Shader reflection contract. Slang
    // documents SLANG_UNBOUNDED_SIZE, but the current SDK can return INT32_MAX for unsized descriptor arrays.
    if (ElementCount == SLANG_UNBOUNDED_SIZE || ElementCount == static_cast<size_t>(std::numeric_limits<Int32>::max()))
        return kShaderReflectionArrayUnboundedSize;
    return static_cast<Uint32>(ElementCount);
}

/// @brief Records the byte range of a uniquely named push-constant parameter.
[[nodiscard]] auto EmitPushConstantParameter(slang::VariableLayoutReflection* Var,
                                             size_t                           Base,
                                             slang::ParameterCategory         Category,
                                             const String&                    Path,
                                             ReflectionSinks& Sinks) -> std::expected<void, ErrorMessage> {
    auto* TypeLayout = Var->getTypeLayout();
    if (!TypeLayout)
        return {};

    const auto Offset = Var->getOffset(Category);
    const auto Size   = TypeLayout->getSize(Category);
    if (Offset == SLANG_UNKNOWN_SIZE || Size == SLANG_UNKNOWN_SIZE || Size == SLANG_UNBOUNDED_SIZE) {
        return std::unexpected(
            ErrorMessage(Format("Push-constant parameter '{}' has an unsupported layout in reflection", Path)));
    }

    if (Size == 0)
        return {};

    // Global and entry-point parameters share one path namespace in the compiled program.
    if (std::ranges::contains(*Sinks.PushConstants, Path, &ShaderPushConstant::ParameterPath))
        return std::unexpected(
            ErrorMessage(Format("Duplicate push-constant parameter path '{}' in the linked shader program", Path)));

    Sinks.PushConstants->push_back({
        .ParameterPath = Path,
        .Offset        = static_cast<Uint32>(Base + Offset),
        .Size          = static_cast<Uint32>(Size),
    });
    return {};
}

[[nodiscard]] auto EmitSpecializationConstant(slang::VariableLayoutReflection* Var,
                                              const String&                    Path,
                                              ReflectionSinks& Sinks) -> std::expected<void, ErrorMessage> {
    auto* TypeLayout = Var->getTypeLayout();
    if (!TypeLayout)
        return {};

    const auto ConstantId = Var->getOffset(slang::ParameterCategory::SpecializationConstant);
    if (ConstantId == SLANG_UNKNOWN_SIZE)
        return std::unexpected(ErrorMessage(Format("Specialization constant '{}' is missing a constant id", Path)));

    const auto ScalarType = ToShaderScalarType(TypeLayout->getScalarType());
    if (ScalarType == ShaderScalarType::Unknown)
        return std::unexpected(
            ErrorMessage(Format("Specialization constant '{}' has an unsupported scalar type", Path)));

    std::optional<Int64> DefaultValue = std::nullopt;
    if (ScalarType != ShaderScalarType::Float16 && ScalarType != ShaderScalarType::Float32 &&
        ScalarType != ShaderScalarType::Float64) {
        // Slang's signed integer getter supplies integer and boolean defaults in the Int64 range.
        Int64 Value = 0;
        if (auto* Variable = Var->getVariable(); Variable && SLANG_SUCCEEDED(Variable->getDefaultValueInt(&Value)) &&
                                                 (ScalarType != ShaderScalarType::Uint64 || Value >= 0))
            DefaultValue = Value;
    }

    Sinks.SpecializationConstants->push_back(ShaderSpecializationConstant{
        .ParameterPath = Path,
        .ConstantId    = static_cast<Uint32>(ConstantId),
        .ScalarType    = ScalarType,
        .DefaultValue  = DefaultValue,
    });
    return {};
}

[[nodiscard]] auto VisitVariable(slang::VariableLayoutReflection* Var,
                                 const ReflectionCursor&          Parent,
                                 ReflectionSinks&                 Sinks,
                                 ReflectionVisitMode              Mode,
                                 bool bAllowParameterBlock) -> std::expected<void, ErrorMessage> {
    if (!Var)
        return {};

    const String Path = AppendPath(Parent.Path, Var->getName());

    // Push constants live on the category axis, independent of the type kind. Slang lowers ordinary-data
    // `uniform` entry-point parameters to SPIR-V push constants and reports them under the Uniform category,
    // while explicitly attributed global push-constant parameters use PushConstantBuffer. A variable that
    // occupies push-constant space holds ordinary data only, so the walk never descends past it.
    if (Mode == ReflectionVisitMode::PushConstantsOnly) {
        if (!HasCategory(Var, slang::ParameterCategory::Uniform))
            return {};
        return EmitPushConstantParameter(Var, Parent.UniformBase, slang::ParameterCategory::Uniform, Path, Sinks);
    }
    if (HasCategory(Var, slang::ParameterCategory::PushConstantBuffer)) {
        return EmitPushConstantParameter(
            Var, Parent.PushBase, slang::ParameterCategory::PushConstantBuffer, Path, Sinks);
    }

    // Slang [SpecializationConstant] globals live on the SpecializationConstant category axis: the offset is
    // the Vulkan constant id. They occupy no descriptor slot.
    if (HasCategory(Var, slang::ParameterCategory::SpecializationConstant))
        return EmitSpecializationConstant(Var, Path, Sinks);

    auto* TypeLayout = Var->getTypeLayout();
    if (!TypeLayout)
        return {};

    // Slang reports a variable's register-space (set) and descriptor-slot (binding) coordinates relative to
    // its enclosing scope; both come back as UnknownBindingIndex when the variable does not occupy that axis.
    const auto SpaceIndex = Var->getBindingSpace();
    const auto SlotIndex  = Var->getBindingIndex();

    // A descriptor array occupies one binding as a whole, so array layers are peeled only to classify the
    // element kind; the count is extracted from the un-stripped layout at leaf emission.
    auto* LeafLayout = StripArrayTypeLayout(TypeLayout);
    if (!LeafLayout)
        return {};

    switch (LeafLayout->getKind()) {
    case slang::TypeReflection::Kind::ParameterBlock: {
        // A ParameterBlock owns an entire descriptor set: the block variable carries the set on the
        // RegisterSpace axis and its element-struct fields bind from slot zero inside that set.
        if (!bAllowParameterBlock) {
            return std::unexpected(ErrorMessage(
                Format("Nested ParameterBlock '{}' is not supported; flatten shader parameter groups instead", Path)));
        }
        // A ParameterBlock reports its descriptor set through its binding index rather than a register-space
        // coordinate.
        if (SlotIndex == UnknownBindingIndex) {
            return std::unexpected(
                ErrorMessage(Format("Shader parameter '{}' is missing a concrete descriptor set location", Path)));
        }
        auto* ElementLayout = LeafLayout->getElementVarLayout();
        auto* ElementType   = ElementLayout ? ElementLayout->getTypeLayout() : nullptr;
        if (!ElementType || ElementType->getKind() != slang::TypeReflection::Kind::Struct) {
            return std::unexpected(
                ErrorMessage(Format("ParameterBlock '{}' is missing a reflected element struct", Path)));
        }
        const ReflectionCursor BlockScope{
            .Path        = Path,
            .Set         = Parent.Set + SlotIndex,
            .BindingBase = 0,
            .PushBase    = Parent.PushBase,
            .UniformBase = Parent.UniformBase,
        };
        for (unsigned int FieldIndex = 0; FieldIndex < ElementType->getFieldCount(); ++FieldIndex) {
            if (auto R = VisitVariable(ElementType->getFieldByIndex(FieldIndex),
                                       BlockScope,
                                       Sinks,
                                       ReflectionVisitMode::Full,
                                       /*bAllowParameterBlock=*/false);
                !R)
                return R;
        }
        return {};
    }
    case slang::TypeReflection::Kind::Struct: {
        // A plain struct is a resource facade or aggregate (e.g. GeometryRecordTable): its descriptor
        // bindings live on the inner fields, so descend instead of treating the struct itself as a leaf.
        if (TypeLayout->isArray()) {
            return std::unexpected(ErrorMessage(Format(
                "Shader parameter '{}' is an array of structs with resource members, which is not supported", Path)));
        }
        const ReflectionCursor StructScope{
            .Path        = Path,
            .Set         = SpaceIndex != UnknownBindingIndex ? Parent.Set + SpaceIndex : Parent.Set,
            .BindingBase = SlotIndex != UnknownBindingIndex ? Parent.BindingBase + SlotIndex : Parent.BindingBase,
            .PushBase    = Parent.PushBase,
            .UniformBase = Parent.UniformBase,
        };
        for (unsigned int FieldIndex = 0; FieldIndex < LeafLayout->getFieldCount(); ++FieldIndex) {
            if (auto R = VisitVariable(LeafLayout->getFieldByIndex(FieldIndex),
                                       StructScope,
                                       Sinks,
                                       ReflectionVisitMode::Full,
                                       /*bAllowParameterBlock=*/false);
                !R)
                return R;
        }
        return {};
    }
    default: {
        // Ordinary data (scalars, vectors, matrices) occupies no descriptor slot; it lives in an implicit
        // constant buffer and never becomes an engine binding.
        if (!HasCategory(Var, slang::ParameterCategory::DescriptorTableSlot))
            return {};
        if (SlotIndex == UnknownBindingIndex) {
            return std::unexpected(
                ErrorMessage(Format("Shader parameter '{}' is missing a concrete descriptor binding location", Path)));
        }

        auto ArrayCount = ExtractArrayCount(Sinks.ProgramLayout, TypeLayout, Path);
        if (!ArrayCount)
            return std::unexpected(std::move(ArrayCount.error()));

        auto Shape = ToShaderBindingShapeFromLeafLayout(LeafLayout);
        if (!Shape) {
            return std::unexpected(Shape.error().Append(Format("Failed to normalize shader parameter '{}'", Path)));
        }

        // Keep the final set coordinate on the group and the slot coordinate on the binding.
        const auto SetIndex =
            static_cast<Uint32>(SpaceIndex != UnknownBindingIndex ? Parent.Set + SpaceIndex : Parent.Set);
        std::optional<ShaderBufferLayout> BufferLayout;
        bool                              bHasBufferValueLayout = Shape->Type == ShaderResourceType::ConstantBuffer;
        if (Shape->Type == ShaderResourceType::StorageBuffer &&
            LeafLayout->getKind() == slang::TypeReflection::Kind::Resource) {
            const auto BaseResourceShape = static_cast<SlangResourceShapeIntegral>(LeafLayout->getResourceShape()) &
                                           static_cast<SlangResourceShapeIntegral>(SLANG_RESOURCE_BASE_SHAPE_MASK);
            bHasBufferValueLayout =
                BaseResourceShape == static_cast<SlangResourceShapeIntegral>(SLANG_STRUCTURED_BUFFER);
        }
        if (bHasBufferValueLayout) {
            const auto Category = Shape->Type == ShaderResourceType::ConstantBuffer
                                      ? slang::ParameterCategory::Uniform
                                      : slang::ParameterCategory::ShaderResource;
            auto       Layout   = ExtractBufferLayout(Sinks.ProgramLayout, LeafLayout, Category, Path);
            if (!Layout)
                return std::unexpected(Layout.error());
            BufferLayout = std::move(*Layout);
        }
        const ShaderBinding Binding{
            .ParameterPath = Path,
            .BindingIndex  = static_cast<Uint32>(Parent.BindingBase + SlotIndex),
            .Type          = Shape->Type,
            .Access        = Shape->Access,
            .ArrayCount    = *ArrayCount,
            .BufferLayout  = std::move(BufferLayout),
        };
        (*Sinks.BindingsBySet)[SetIndex].push_back(Binding);
        if (Sinks.StageBindingsBySet)
            (*Sinks.StageBindingsBySet)[SetIndex].push_back(Binding);
        return {};
    }
    }
}

[[nodiscard]] auto CollectProgramInterface(slang::ShaderReflection*                      ProgramLayout,
                                           std::span<slang::EntryPointReflection* const> EntryPoints,
                                           std::vector<ShaderBindingSet>&                BindingSets,
                                           std::vector<ShaderStageBindings>&             StageBindings,
                                           std::vector<ShaderPushConstant>&              PushConstants,
                                           std::vector<ShaderSpecializationConstant>&    SpecializationConstants)
    -> std::expected<void, ErrorMessage> {
    if (!ProgramLayout)
        return {};

    std::map<Uint32, std::vector<ShaderBinding>> BindingsBySet;
    ReflectionSinks                              Sinks{
        .ProgramLayout           = ProgramLayout,
        .BindingsBySet           = &BindingsBySet,
        .PushConstants           = &PushConstants,
        .SpecializationConstants = &SpecializationConstants,
    };

    // Global parameters carry every descriptor binding plus explicitly attributed push-constant blocks.
    for (unsigned Index = 0; Index < ProgramLayout->getParameterCount(); ++Index) {
        if (auto R = VisitVariable(ProgramLayout->getParameterByIndex(Index),
                                   ReflectionCursor{},
                                   Sinks,
                                   ReflectionVisitMode::Full,
                                   /*bAllowParameterBlock=*/true);
            !R)
            return R;
    }

    for (auto* EntryPoint : EntryPoints) {
        if (!EntryPoint)
            return std::unexpected(ErrorMessage("Shader reflection contains a null entry point"));
        std::map<Uint32, std::vector<ShaderBinding>> StageBindingsBySet;
        ReflectionSinks                              StageSinks{.ProgramLayout           = ProgramLayout,
                                                                .BindingsBySet           = &StageBindingsBySet,
                                                                .StageBindingsBySet      = &StageBindingsBySet,
                                                                .PushConstants           = &PushConstants,
                                                                .SpecializationConstants = &SpecializationConstants};
        for (unsigned Index = 0; Index < EntryPoint->getParameterCount(); ++Index) {
            if (auto R = VisitVariable(EntryPoint->getParameterByIndex(Index),
                                       ReflectionCursor{},
                                       StageSinks,
                                       ReflectionVisitMode::Full,
                                       /*bAllowParameterBlock=*/true);
                !R)
                return R;
        }
        for (unsigned Index = 0; Index < EntryPoint->getParameterCount(); ++Index) {
            if (auto R = VisitVariable(EntryPoint->getParameterByIndex(Index),
                                       ReflectionCursor{},
                                       Sinks,
                                       ReflectionVisitMode::PushConstantsOnly,
                                       /*bAllowParameterBlock=*/false);
                !R)
                return R;
        }
        std::vector<ShaderPushConstant> StagePushConstants;
        ReflectionSinks                 StagePushSinks{.ProgramLayout           = ProgramLayout,
                                                       .PushConstants           = &StagePushConstants,
                                                       .SpecializationConstants = &SpecializationConstants};
        for (unsigned Index = 0; Index < EntryPoint->getParameterCount(); ++Index) {
            if (auto R = VisitVariable(EntryPoint->getParameterByIndex(Index),
                                       ReflectionCursor{},
                                       StagePushSinks,
                                       ReflectionVisitMode::PushConstantsOnly,
                                       /*bAllowParameterBlock=*/false);
                !R)
                return R;
        }
        for (auto& [SetIndex, Bindings] : StageBindingsBySet) {
            std::ranges::sort(Bindings, {}, &ShaderBinding::BindingIndex);
            const auto Stage    = ToShaderStage(EntryPoint->getStage());
            auto       StageSet = std::ranges::find(StageBindings, Stage, &ShaderStageBindings::Stage);
            if (StageSet == StageBindings.end()) {
                StageBindings.push_back({.Stage = Stage});
                StageSet = std::prev(StageBindings.end());
            }
            StageSet->BindingSets.push_back({.SetIndex = SetIndex, .Bindings = std::move(Bindings)});
        }
        if (!StagePushConstants.empty()) {
            const auto Stage    = ToShaderStage(EntryPoint->getStage());
            auto       StageSet = std::ranges::find(StageBindings, Stage, &ShaderStageBindings::Stage);
            if (StageSet == StageBindings.end()) {
                StageBindings.push_back({.Stage = Stage});
                StageSet = std::prev(StageBindings.end());
            }
            StageSet->PushConstants = std::move(StagePushConstants);
        }
    }

    // Publish only populated sets, with deterministic ordering by set and binding index.
    BindingSets.reserve(BindingsBySet.size());
    for (auto& [SetIndex, Bindings] : BindingsBySet) {
        std::ranges::sort(Bindings, {}, &ShaderBinding::BindingIndex);
        BindingSets.push_back(ShaderBindingSet{.SetIndex = SetIndex, .Bindings = std::move(Bindings)});
    }
    return {};
}

[[nodiscard]] auto ExtractBindlessSpace(slang::ShaderReflection* ProgramLayout) -> std::optional<Uint32> {
    if (!ProgramLayout)
        return std::nullopt;
    const auto Space = ProgramLayout->getBindlessSpaceIndex();
    if (Space == SLANG_UNKNOWN_SIZE)
        return std::nullopt;
    return static_cast<Uint32>(Space);
}

[[nodiscard]] auto ExtractVertexInputsFromVarLayout(slang::VariableLayoutReflection*         VarLayout,
                                                    std::vector<ShaderVertexInputAttribute>& VertexInputs)
    -> std::expected<void, ErrorMessage> {
    if (!VarLayout || HasCategory(VarLayout, slang::ParameterCategory::Uniform))
        return {};

    auto* TypeLayout = VarLayout->getTypeLayout();
    if (!TypeLayout)
        return {};

    // Entry-point inputs are often reflected as a single struct parameter. Flatten it into individual vertex
    // attributes so RHI vertex input validation can reason about locations and formats directly.
    if (TypeLayout->getKind() == slang::TypeReflection::Kind::Struct) {
        for (unsigned int FieldIndex = 0; FieldIndex < TypeLayout->getFieldCount(); ++FieldIndex) {
            if (auto R = ExtractVertexInputsFromVarLayout(TypeLayout->getFieldByIndex(FieldIndex), VertexInputs); !R) {
                return std::unexpected(std::move(R.error()));
            }
        }
        return {};
    }

    StringView SemanticName = VarLayout->getSemanticName() ? StringView(VarLayout->getSemanticName()) : StringView{};
    // System-value semantics such as SV_VertexID are generated by the pipeline and must not be matched
    // against CPU vertex-buffer layout.
    if (IsSystemValueSemantic(SemanticName))
        return {};

    std::optional<Uint32> Location     = std::nullopt;
    const auto            BindingIndex = VarLayout->getBindingIndex();
    if (BindingIndex != static_cast<unsigned>(SLANG_UNKNOWN_SIZE))
        Location = static_cast<Uint32>(BindingIndex);

    VertexInputs.emplace_back(ShaderVertexInputAttribute{
        .SemanticName  = String(SemanticName),
        .SemanticIndex = static_cast<Uint32>(VarLayout->getSemanticIndex()),
        .Location      = Location,
        .ValueType     = ToShaderValueType(TypeLayout),
    });
    return {};
}

[[nodiscard]] auto ExtractVertexInputs(slang::EntryPointReflection* EntryPoint)
    -> std::expected<std::vector<ShaderVertexInputAttribute>, ErrorMessage> {
    std::vector<ShaderVertexInputAttribute> VertexInputs;
    // Only vertex entry points consume fixed-function vertex inputs.
    if (!EntryPoint || EntryPoint->getStage() != SLANG_STAGE_VERTEX)
        return VertexInputs;

    for (unsigned Index = 0; Index < EntryPoint->getParameterCount(); ++Index) {
        if (auto R = ExtractVertexInputsFromVarLayout(EntryPoint->getParameterByIndex(Index), VertexInputs); !R) {
            return std::unexpected(std::move(R.error()));
        }
    }

    return VertexInputs;
}

[[nodiscard]] auto BuildGraphicsShaderReflection(slang::ShaderReflection*     ProgramLayout,
                                                 slang::EntryPointReflection* VertexEntryPoint,
                                                 slang::EntryPointReflection* FragmentEntryPoint)
    -> std::expected<ShaderReflection, ErrorMessage> {
    if (!ProgramLayout || !VertexEntryPoint || !FragmentEntryPoint)
        return std::unexpected(ErrorMessage("Shader reflection is incomplete for a compiled entry point"));

    // Bindings and push constants come from the linked program layout so they include all graphics stages.
    // Vertex inputs come specifically from the vertex entry point because fragment inputs are interpolants,
    // not CPU vertex-buffer attributes.
    std::vector<ShaderBindingSet>             BindingSets;
    std::vector<ShaderStageBindings>          StageBindings;
    std::vector<ShaderPushConstant>           PushConstants;
    std::vector<ShaderSpecializationConstant> SpecializationConstants;
    const std::array                          EntryPoints{VertexEntryPoint, FragmentEntryPoint};
    return CollectProgramInterface(
               ProgramLayout, EntryPoints, BindingSets, StageBindings, PushConstants, SpecializationConstants)
        .and_then([VertexEntryPoint]() -> std::expected<std::vector<ShaderVertexInputAttribute>, ErrorMessage> {
            return ExtractVertexInputs(VertexEntryPoint);
        })
        .transform([&](std::vector<ShaderVertexInputAttribute>&& VertexInputs) {
            return ShaderReflection{
                .BindingSets             = std::move(BindingSets),
                .StageBindings           = std::move(StageBindings),
                .PushConstants           = std::move(PushConstants),
                .VertexInputs            = std::move(VertexInputs),
                .SpecializationConstants = std::move(SpecializationConstants),
                .BindlessSpace           = ExtractBindlessSpace(ProgramLayout),
            };
        });
}

/// @brief Collect linked-program reflection shared by compute and ray-tracing shaders.
[[nodiscard]] auto BuildProgramShaderReflection(slang::ShaderReflection*                      ProgramLayout,
                                                std::span<slang::EntryPointReflection* const> EntryPoints)
    -> std::expected<ShaderReflection, ErrorMessage> {
    ShaderReflection Reflection;
    return CollectProgramInterface(ProgramLayout,
                                   EntryPoints,
                                   Reflection.BindingSets,
                                   Reflection.StageBindings,
                                   Reflection.PushConstants,
                                   Reflection.SpecializationConstants)
        .transform([&] {
            Reflection.BindlessSpace = ExtractBindlessSpace(ProgramLayout);
            return std::move(Reflection);
        });
}

[[nodiscard]] auto BuildComputeShaderReflection(slang::ShaderReflection*     ProgramLayout,
                                                slang::EntryPointReflection* ComputeEntryPoint)
    -> std::expected<ShaderReflection, ErrorMessage> {
    if (!ProgramLayout || !ComputeEntryPoint)
        return std::unexpected(ErrorMessage("Shader reflection is incomplete for a compiled entry point"));

    const std::array EntryPoints{ComputeEntryPoint};
    return BuildProgramShaderReflection(ProgramLayout, EntryPoints);
}

[[nodiscard]] auto BuildRayTracingShaderReflection(slang::ShaderReflection*                      ProgramLayout,
                                                   std::span<slang::EntryPointReflection* const> EntryPoints)
    -> std::expected<ShaderReflection, ErrorMessage> {
    if (!ProgramLayout || EntryPoints.empty())
        return std::unexpected(ErrorMessage("Shader reflection is incomplete for a compiled entry point"));

    return BuildProgramShaderReflection(ProgramLayout, EntryPoints);
}

} // namespace SoulEngine
