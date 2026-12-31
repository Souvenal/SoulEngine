module;

// magic_enum::enum_flags_test is not exported by the v0.9.8 module.
#include <magic_enum/magic_enum_flags.hpp>

module RHIVulkan.PipelineLayout;

import RHI;
import Shader;
import vulkan;
import std;
import Core;
import magic_enum;

import RHIVulkan.AccelerationStructure;
import RHIVulkan.Buffer;
import RHIVulkan.Capability;
import RHIVulkan.Context;
import RHIVulkan.Debug;
import RHIVulkan.Descriptor;
import RHIVulkan.Sampler;
import RHIVulkan.Texture;
import RHIVulkan.Types;

namespace SoulEngine {

CVar<Int32> CVarRhiVulkanMaxTextures{"RHI.Vulkan.MaxTextures", 4096, "Bindless descriptor array size cap"};

/// @brief Maps a reflected shader binding to its Vulkan descriptor type.
[[nodiscard]] auto ToVkDescriptorType(const ShaderBinding& Binding) -> vk::DescriptorType {
    switch (Binding.Type) {
    case ShaderResourceType::ConstantBuffer:
        return Binding.ArrayCount == 1 ? vk::DescriptorType::eUniformBufferDynamic : vk::DescriptorType::eUniformBuffer;
    case ShaderResourceType::StorageBuffer:
        // Descriptor-bound storage buffers are always transient belt slices; persistent buffers use vertex
        // input or device addresses instead.
        return Binding.ArrayCount == 1 ? vk::DescriptorType::eStorageBufferDynamic : vk::DescriptorType::eStorageBuffer;
    case ShaderResourceType::Texture:
        // The image descriptor kind follows the binding's shader-declared access: read-only bindings take
        // sampled images, writable bindings storage images.
        return Binding.Access == ShaderBindingAccess::ReadWrite ? vk::DescriptorType::eStorageImage
                                                                : vk::DescriptorType::eSampledImage;
    case ShaderResourceType::Sampler:
        return vk::DescriptorType::eSampler;
    case ShaderResourceType::AccelerationStructure:
        return vk::DescriptorType::eAccelerationStructureKHR;
    default:
        return {};
    }
}

[[nodiscard]] auto ToVkShaderStageFlags(ShaderStage Stages) -> vk::ShaderStageFlags {
    if (Stages == ShaderStage::Unknown)
        return vk::ShaderStageFlagBits::eAll;

    // Manual bit tests: magic_enum's bitwise operators would be ambiguous with vulkan-hpp's own flag
    // operators in this scope.
    const auto Raw = std::to_underlying(Stages);
    const auto Has = [Raw](ShaderStage Flag) { return (Raw & std::to_underlying(Flag)) != 0; };

    static constexpr std::array StageMap{
        std::pair{ShaderStage::Vertex, vk::ShaderStageFlagBits::eVertex},
        std::pair{ShaderStage::Fragment, vk::ShaderStageFlagBits::eFragment},
        std::pair{ShaderStage::Compute, vk::ShaderStageFlagBits::eCompute},
        std::pair{ShaderStage::Hull, vk::ShaderStageFlagBits::eTessellationControl},
        std::pair{ShaderStage::Domain, vk::ShaderStageFlagBits::eTessellationEvaluation},
        std::pair{ShaderStage::Geometry, vk::ShaderStageFlagBits::eGeometry},
        std::pair{ShaderStage::Mesh, vk::ShaderStageFlagBits::eMeshEXT},
        std::pair{ShaderStage::Amplification, vk::ShaderStageFlagBits::eTaskEXT},
        std::pair{ShaderStage::RayGeneration, vk::ShaderStageFlagBits::eRaygenKHR},
        std::pair{ShaderStage::Intersection, vk::ShaderStageFlagBits::eIntersectionKHR},
        std::pair{ShaderStage::AnyHit, vk::ShaderStageFlagBits::eAnyHitKHR},
        std::pair{ShaderStage::ClosestHit, vk::ShaderStageFlagBits::eClosestHitKHR},
        std::pair{ShaderStage::Miss, vk::ShaderStageFlagBits::eMissKHR},
        std::pair{ShaderStage::Callable, vk::ShaderStageFlagBits::eCallableKHR},
    };

    vk::ShaderStageFlags Result = {};
    for (const auto& [Stage, VkFlag] : StageMap)
        if (Has(Stage))
            Result |= VkFlag;
    return Result;
}

[[nodiscard]] auto GetBindingStages(const ShaderReflection& Reflection,
                                    Uint32                  SetIndex,
                                    Uint32                  BindingIndex,
                                    vk::ShaderStageFlags    Fallback) -> vk::ShaderStageFlags {
    vk::ShaderStageFlags Stages = {};
    for (const auto& StageBindings : Reflection.StageBindings) {
        const auto Set = std::ranges::find(StageBindings.BindingSets, SetIndex, &ShaderBindingSet::SetIndex);
        if (Set == StageBindings.BindingSets.end())
            continue;
        if (std::ranges::find(Set->Bindings, BindingIndex, &ShaderBinding::BindingIndex) != Set->Bindings.end())
            Stages |= ToVkShaderStageFlags(StageBindings.Stage);
    }
    return Stages ? Stages : Fallback;
}

[[nodiscard]] auto GetMaxRuntimeSampledTextureCount() -> Uint32 {
    const auto& Properties = VulkanCapability::Get().GetProperties<vk::PhysicalDeviceVulkan12Properties>();
    return std::min(static_cast<Uint32>(CVarRhiVulkanMaxTextures.Get()),
                    std::min(Properties.maxPerStageDescriptorUpdateAfterBindSampledImages,
                             Properties.maxDescriptorSetUpdateAfterBindSampledImages));
}

/// @brief Device-side ceiling for one array binding of the given resource type.
///
/// Min of per-stage and per-set limits, capped at RHI.Vulkan.MaxTextures. Used both to size unbounded layouts
/// and as the guardrail for fixed arrays.
[[nodiscard]] auto GetMaxDescriptorArrayCount(ShaderResourceType Type, ShaderBindingAccess Access) -> Uint32 {
    const auto& Limits   = VulkanCapability::Get().GetProperties().limits;
    Uint32      PerStage = 0;
    Uint32      PerSet   = 0;
    switch (Type) {
    case ShaderResourceType::Texture:
        // Sampled and storage images occupy separate per-stage/per-set pools.
        if (Access == ShaderBindingAccess::ReadWrite) {
            PerStage = Limits.maxPerStageDescriptorStorageImages;
            PerSet   = Limits.maxDescriptorSetStorageImages;
        } else {
            PerStage = Limits.maxPerStageDescriptorSampledImages;
            PerSet   = Limits.maxDescriptorSetSampledImages;
        }
        break;
    case ShaderResourceType::ConstantBuffer:
        PerStage = Limits.maxPerStageDescriptorUniformBuffers;
        PerSet   = Limits.maxDescriptorSetUniformBuffers;
        break;
    case ShaderResourceType::StorageBuffer:
        PerStage = Limits.maxPerStageDescriptorStorageBuffers;
        PerSet   = Limits.maxDescriptorSetStorageBuffers;
        break;
    case ShaderResourceType::Sampler:
        PerStage = Limits.maxPerStageDescriptorSamplers;
        PerSet   = Limits.maxDescriptorSetSamplers;
        break;
    case ShaderResourceType::AccelerationStructure: {
        if (!VulkanCapability::Get().IsRayTracingAvailable())
            return 0;
        const auto& ASLimits =
            VulkanCapability::Get().GetProperties<vk::PhysicalDeviceAccelerationStructurePropertiesKHR>();
        PerStage = ASLimits.maxPerStageDescriptorAccelerationStructures;
        PerSet   = ASLimits.maxDescriptorSetAccelerationStructures;
        break;
    }
    default:
        return 1;
    }
    return (std::min)(static_cast<Uint32>(CVarRhiVulkanMaxTextures.Get()), (std::min)(PerStage, PerSet));
}

[[nodiscard]] auto ValidateDescriptorSetIndices(const ShaderReflection& Reflection)
    -> std::expected<void, ErrorMessage> {
    const Uint32 MaxBoundDescriptorSets = VulkanCapability::Get().GetProperties().limits.maxBoundDescriptorSets;

    // Validate the optional bindless descriptor set index.
    if (Reflection.BindlessSpace && *Reflection.BindlessSpace >= MaxBoundDescriptorSets)
        return std::unexpected(
            ErrorMessage(Format("Shader bindless space {} exceeds the device limit of {} bound descriptor sets",
                                *Reflection.BindlessSpace,
                                MaxBoundDescriptorSets)));

    // Validate set indices before expanding the sparse reflection into a Vulkan layout.
    for (const auto& Set : Reflection.BindingSets) {
        if (Set.SetIndex >= MaxBoundDescriptorSets)
            return std::unexpected(
                ErrorMessage(Format("Shader set {} exceeds the device limit of {} bound descriptor sets",
                                    Set.SetIndex,
                                    MaxBoundDescriptorSets)));
    }
    return {};
}

// Slang's default SPIR-V lowering assigns read-only textures to binding 2 inside the reflected bindless
// descriptor space. The descriptor set index is not hard-coded here; it comes from
// ShaderReflection::BindlessSpace. The descriptor array's slot 0 is reserved for the zero/null material
// handle; RHIRefArray supplies descriptor-facing slots starting at 1.

[[nodiscard]] auto ValidateBindlessSpace(std::span<const ShaderBinding> Bindings) -> std::expected<void, ErrorMessage> {
    // The bindless space is synthesized by the backend and must not overlap with ordinary reflected bindings.
    if (!Bindings.empty())
        return std::unexpected(ErrorMessage("Bindless descriptor space overlaps ordinary shader bindings"));

    const auto&  Properties      = VulkanCapability::Get().GetProperties<vk::PhysicalDeviceVulkan12Properties>();
    const Uint32 DescriptorCount = GetMaxRuntimeSampledTextureCount();

    if (DescriptorCount > Properties.maxPerStageDescriptorUpdateAfterBindSampledImages)
        return std::unexpected(ErrorMessage(Format("Bindless space declares {} sampled-image descriptors, exceeding "
                                                   "the per-stage update-after-bind limit of {}",
                                                   DescriptorCount,
                                                   Properties.maxPerStageDescriptorUpdateAfterBindSampledImages)));

    if (DescriptorCount > Properties.maxDescriptorSetUpdateAfterBindSampledImages)
        return std::unexpected(ErrorMessage(Format("Bindless space declares {} sampled-image descriptors, exceeding "
                                                   "the update-after-bind descriptor-set limit of {}",
                                                   DescriptorCount,
                                                   Properties.maxDescriptorSetUpdateAfterBindSampledImages)));

    return {};
}

auto ResolveVulkanPushConstants(const ShaderReflection& Reflection, const RHIShaderBindings& Bindings)
    -> std::expected<std::vector<VulkanPushConstantWrite>, ErrorMessage> {
    std::vector<VulkanPushConstantWrite> PushConstants;
    PushConstants.reserve(Bindings.GetPushConstants().size());
    for (const auto& Request : Bindings.GetPushConstants()) {
        const auto Reflected = Reflection.FindPushConstant(Request.ParameterPath);
        if (!Reflected)
            return std::unexpected(ErrorMessage(
                Format("Push-constant parameter '{}' is not present in reflection", Request.ParameterPath)));
        const auto& Parameter = Reflected->get();
        if (Request.Data.size() != Parameter.Size)
            return std::unexpected(ErrorMessage(Format("Push-constant parameter '{}' expects {} bytes, received {}",
                                                       Request.ParameterPath,
                                                       Parameter.Size,
                                                       Request.Data.size())));
        const Uint64 End = static_cast<Uint64>(Parameter.Offset) + Parameter.Size;
        if (std::ranges::any_of(PushConstants, [&](const auto& Write) {
                const Uint64 WriteEnd = static_cast<Uint64>(Write.Offset) + Write.Data.size();
                return Parameter.Offset < WriteEnd && Write.Offset < End;
            }))
            return std::unexpected(
                ErrorMessage(Format("Push-constant parameter '{}' overlaps another write", Request.ParameterPath)));
        PushConstants.push_back({.Offset = Parameter.Offset, .Data = Request.Data});
    }

    return PushConstants;
}

auto VulkanPipelineLayout::Create(const ShaderReflection&      Reflection,
                                  ShaderStage                  Stages,
                                  const VulkanResourceContext& Context,
                                  VulkanDescriptorManager&     Descriptors,
                                  StringView Name) -> std::expected<VulkanPipelineLayout, ErrorMessage> {
    if (auto R = ValidateDescriptorSetIndices(Reflection); !R)
        return std::unexpected(R.error());

    VulkanPipelineLayout Result{Descriptors};
    Result.m_Reflection = Reflection;
    Result.m_Stages     = ToVkShaderStageFlags(Stages);

    // Expand the sparse reflection to Vulkan's set indices, leaving intervening sets empty.
    Uint32 SetCount = Reflection.BindlessSpace ? *Reflection.BindlessSpace + 1 : 0;
    for (const auto& Set : Reflection.BindingSets)
        SetCount = std::max(SetCount, Set.SetIndex + 1);
    Result.m_SetLayouts.resize(SetCount);
    // Check the shared bindless set against the ordinary reflected sets.
    if (Reflection.BindlessSpace) {
        const auto Set =
            std::ranges::find(Reflection.BindingSets, *Reflection.BindlessSpace, &ShaderBindingSet::SetIndex);
        const std::span<const ShaderBinding> Bindings =
            Set == Reflection.BindingSets.end() ? std::span<const ShaderBinding>{} : Set->Bindings;
        if (auto R = ValidateBindlessSpace(Bindings); !R)
            return std::unexpected(R.error());
    }

    // Step 3: build the push-constant range shared by the pipeline's shader stages.
    std::optional<vk::PushConstantRange> PushConstantRange;
    if (!Reflection.PushConstants.empty()) {
        auto   Offset = Reflection.PushConstants.front().Offset;
        Uint64 End    = 0;
        for (const auto& Parameter : Reflection.PushConstants) {
            Offset = std::min(Offset, Parameter.Offset);
            End    = std::max(End, static_cast<Uint64>(Parameter.Offset) + Parameter.Size);
        }
        const auto Limit = VulkanCapability::Get().GetProperties().limits.maxPushConstantsSize;
        if (End > Limit)
            return std::unexpected(
                ErrorMessage(Format("Push-constant layout needs {} bytes, device supports {}", End, Limit)));

        PushConstantRange = vk::PushConstantRange{
            .stageFlags = Result.m_Stages,
            .offset     = Offset,
            .size       = static_cast<Uint32>(End - Offset),
        };
    }

    // Step 4: Allocate all set layouts
    for (Uint32 SetIndex = 0; SetIndex < Result.m_SetLayouts.size(); ++SetIndex) {
        if (Reflection.BindlessSpace && SetIndex == *Reflection.BindlessSpace)
            continue;

        auto&      SetLayout = Result.m_SetLayouts[SetIndex];
        const auto Set       = std::ranges::find(Reflection.BindingSets, SetIndex, &ShaderBindingSet::SetIndex);
        const std::span<const ShaderBinding> SetBindings =
            Set == Reflection.BindingSets.end() ? std::span<const ShaderBinding>{} : Set->Bindings;
        auto& VkBindings = SetLayout.NativeBindings;
        VkBindings.reserve(SetBindings.size());

        const auto CreateLayout =
            [&Context, &SetLayout, &Name, SetIndex](
                const vk::DescriptorSetLayoutCreateInfo& CreateInfo) -> std::expected<void, ErrorMessage> {
            auto Created = Context.GetDevice().createDescriptorSetLayout(CreateInfo);
            if (Created.result != vk::Result::eSuccess)
                return std::unexpected(ErrorMessage("Failed to create shader binding descriptor set layout"));
            Context.GetDebugUtils().SetObjectName(*Created.value,
                                                  Format("Internal/PipelineLayout/{}/Set{}", Name, SetIndex));
            SetLayout.Handle          = std::move(Created.value);
            SetLayout.Id              = AllocateVulkanObjectId();
            // Layout IDs distinguish buckets for pipelines with the same debug name.
            SetLayout.DebugNamePrefix = Format("{}::DescriptorSet{}/Layout{}", Name, SetIndex, SetLayout.Id);
            return {};
        };

        // Step 4b: size ordinary arrays from reflection or the device ceiling and allow sparse writes.
        std::vector<vk::DescriptorBindingFlags> BindingFlags(SetBindings.size(), vk::DescriptorBindingFlags{});

        for (Uint32 BindingIdx = 0; BindingIdx < SetBindings.size(); ++BindingIdx) {
            const auto& Binding = SetBindings[BindingIdx];
            auto        Type    = ToVkDescriptorType(Binding);

            Uint32 DescriptorCount = Binding.ArrayCount;
            if (DescriptorCount == kShaderReflectionArrayUnboundedSize) {
                // A shader runtime array still gets a fixed Vulkan capacity. Keeping it in the layout
                // lets passes change which slots they populate while sharing the same set pool bucket.
                DescriptorCount = GetMaxDescriptorArrayCount(Binding.Type, Binding.Access);
                if (DescriptorCount == 0)
                    return std::unexpected(ErrorMessage(
                        Format("Device does not support descriptors for shader array '{}'", Binding.ParameterPath)));
                BindingFlags[BindingIdx] = vk::DescriptorBindingFlagBits::ePartiallyBound;
            } else {
                const Uint32 MaxCount = GetMaxDescriptorArrayCount(Binding.Type, Binding.Access);
                if (DescriptorCount > MaxCount)
                    return std::unexpected(ErrorMessage(
                        Format("Fixed descriptor array '{}' requests {} elements, exceeding the device limit of {}",
                               Binding.ParameterPath,
                               DescriptorCount,
                               MaxCount)));
                if (DescriptorCount > 1)
                    BindingFlags[BindingIdx] = vk::DescriptorBindingFlagBits::ePartiallyBound;
            }

            VkBindings.push_back(vk::DescriptorSetLayoutBinding{
                .binding            = Binding.BindingIndex,
                .descriptorType     = Type,
                .descriptorCount    = DescriptorCount,
                .stageFlags         = GetBindingStages(Reflection, SetIndex, Binding.BindingIndex, Result.m_Stages),
                .pImmutableSamplers = nullptr,
            });
        }

        if (std::ranges::any_of(BindingFlags, [](auto Flags) { return static_cast<bool>(Flags); })) {
            vk::DescriptorSetLayoutBindingFlagsCreateInfo FlagsInfo{
                .bindingCount  = static_cast<Uint32>(BindingFlags.size()),
                .pBindingFlags = BindingFlags.data(),
            };
            vk::StructureChain<vk::DescriptorSetLayoutCreateInfo, vk::DescriptorSetLayoutBindingFlagsCreateInfo> Chain{
                vk::DescriptorSetLayoutCreateInfo{
                    .bindingCount = static_cast<Uint32>(VkBindings.size()),
                    .pBindings    = VkBindings.data(),
                },
                FlagsInfo};
            if (auto R = CreateLayout(Chain.get<vk::DescriptorSetLayoutCreateInfo>()); !R)
                return std::unexpected(R.error());
        } else {
            vk::DescriptorSetLayoutCreateInfo CreateInfo{
                .bindingCount = static_cast<Uint32>(VkBindings.size()),
                .pBindings    = VkBindings.data(),
            };
            auto Created = CreateLayout(CreateInfo);
            if (!Created)
                return std::unexpected(Created.error());
        }
    }

    // Step 5: create the pipeline layout
    std::vector<vk::DescriptorSetLayout> RawSetLayouts;
    RawSetLayouts.reserve(Result.m_SetLayouts.size());
    // Vulkan takes a contiguous array of native handles in set index order.
    for (Uint32 SetIndex = 0; SetIndex < Result.m_SetLayouts.size(); ++SetIndex) {
        if (Reflection.BindlessSpace && SetIndex == *Reflection.BindlessSpace)
            RawSetLayouts.push_back(Descriptors.GetBindlessDescriptorSetLayout());
        else
            RawSetLayouts.push_back(*Result.m_SetLayouts[SetIndex].Handle);
    }

    vk::PipelineLayoutCreateInfo PipelineLayoutCI{
        .setLayoutCount         = static_cast<Uint32>(RawSetLayouts.size()),
        .pSetLayouts            = RawSetLayouts.data(),
        .pushConstantRangeCount = PushConstantRange ? 1U : 0U,
        .pPushConstantRanges    = PushConstantRange ? &*PushConstantRange : nullptr,
    };
    auto PipelineLayout = Context.GetDevice().createPipelineLayout(PipelineLayoutCI);
    if (PipelineLayout.result != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage("Failed to create shader binding pipeline layout"));
    Context.GetDebugUtils().SetObjectName(*PipelineLayout.value, Format("Internal/PipelineLayout/{}", Name));
    Result.m_PipelineLayout = std::move(PipelineLayout.value);

    return Result;
}

auto VulkanPipelineLayout::Get() const -> vk::PipelineLayout {
    return *m_PipelineLayout;
}

auto VulkanPipelineLayout::PrepareBindings(const RHIShaderBindings& Bindings) const
    -> std::expected<VulkanPipelineBindings, ErrorMessage> {
    // Resolve push constants up front so invalid byte ranges fail before borrowing any sets.
    auto PushConstants = ResolveVulkanPushConstants(m_Reflection, Bindings);
    if (!PushConstants)
        return std::unexpected(std::move(PushConstants.error()));

    VulkanPipelineBindings State{
        .Layout        = Get(),
        .Stages        = m_Stages,
        .PushConstants = std::move(*PushConstants),
    };
    std::vector<VulkanDescriptorWriteBatch> Batches(m_SetLayouts.size());
    // Resolve names from reflection and check each resource before accessing its native object.
    const auto                              FindBinding =
        [&](StringView          ParameterPath,
            Uint32              ArrayIndex,
            bool                IsReady,
            ShaderResourceType  Type,
            ShaderBindingAccess Access =
                ShaderBindingAccess::Unknown) -> std::expected<std::pair<Uint32, const ShaderBinding&>, ErrorMessage> {
        const auto Location = m_Reflection.FindBinding(ParameterPath);
        if (!Location)
            return std::unexpected(ErrorMessage(
                Format("Shader parameter '{}' is not present in the shader binding layout", ParameterPath)));
        const auto& Binding = Location->second;
        if (Type != Binding.Type)
            return std::unexpected(ErrorMessage(Format("Shader parameter '{}' expects {}, received {}",
                                                       ParameterPath,
                                                       magic_enum::enum_name(Binding.Type),
                                                       magic_enum::enum_name(Type))));
        if (Access != ShaderBindingAccess::Unknown && Binding.Access != ShaderBindingAccess::Unknown &&
            Access != Binding.Access)
            return std::unexpected(ErrorMessage(Format("Shader parameter '{}' expects {} access, received {}",
                                                       ParameterPath,
                                                       magic_enum::enum_name(Binding.Access),
                                                       magic_enum::enum_name(Access))));
        if (!IsReady)
            return std::unexpected(ErrorMessage(Format("Shader parameter '{}' has no ready resource", ParameterPath)));
        // Use the capacity chosen for this device, including for shader-declared runtime arrays.
        const auto& NativeBindings = m_SetLayouts[Location->first].NativeBindings;
        const auto  Native =
            std::ranges::find(NativeBindings, Binding.BindingIndex, &vk::DescriptorSetLayoutBinding::binding);
        if (Native == NativeBindings.end())
            return std::unexpected(
                ErrorMessage(Format("Shader parameter '{}' has no native descriptor binding", ParameterPath)));
        if (ArrayIndex >= Native->descriptorCount)
            return std::unexpected(
                ErrorMessage(Format("Shader parameter '{}' index {} exceeds the array capacity of {}",
                                    ParameterPath,
                                    ArrayIndex,
                                    Native->descriptorCount)));
        return *Location;
    };

    std::optional<vk::Buffer>                       UniformBuffer;
    std::optional<vk::Buffer>                       StorageBuffer;
    std::vector<std::tuple<Uint32, Uint32, Uint32>> DynamicOffsets;
    for (const auto& Resource : Bindings.GetBuffers()) {
        const auto Type = magic_enum::enum_flags_test(Resource.View.Usage, RHIBufferUsage::Constant)
                              ? ShaderResourceType::ConstantBuffer
                              : ShaderResourceType::StorageBuffer;
        auto       Location =
            FindBinding(Resource.ParameterPath, Resource.ArrayIndex, static_cast<bool>(Resource.View), Type);
        if (!Location)
            return std::unexpected(std::move(Location.error()));
        const auto& [SetIndex, Info] = *Location;
        const auto  ArrayIndex       = Resource.ArrayIndex;
        const auto& Buffer           = static_cast<const VulkanBuffer&>(*Resource.View.Buffer);
        const auto  Prop             = Buffer.GetProp<TransientBufferProp>();
        if (!Prop)
            return std::unexpected(
                ErrorMessage(Format("Shader binding '{}' has no ready transient buffer", Info.ParameterPath)));
        const auto SliceOffset = Prop->get().Allocation.Offset;

        // Single-descriptor bindings use a bind-time slice offset so a new slice can match the same write.
        // Buffer arrays store the slice offset on each written descriptor and can leave slots sparse.
        const bool IsDynamic = Info.ArrayCount == 1;
        if (IsDynamic) {
            auto&      BeltSlot      = Info.Type == ShaderResourceType::ConstantBuffer ? UniformBuffer : StorageBuffer;
            const auto CurrentBuffer = Buffer.GetVkBuffer();
            if (!BeltSlot)
                BeltSlot = CurrentBuffer;
            else if (*BeltSlot != CurrentBuffer)
                return std::unexpected(
                    ErrorMessage("All transient buffers of one kind in a binding set must use the same belt buffer"));
            DynamicOffsets.emplace_back(SetIndex, Info.BindingIndex, static_cast<Uint32>(SliceOffset));
        }
        Batches[SetIndex].AppendBufferWrite(Info.BindingIndex, ArrayIndex, Buffer, IsDynamic ? 0 : SliceOffset);
    }

    for (const auto& Resource : Bindings.GetTextures()) {
        const auto Access   = Resource.View.Usage == RHITextureUsage::Storage ? ShaderBindingAccess::ReadWrite
                                                                              : ShaderBindingAccess::Read;
        auto       Location = FindBinding(Resource.ParameterPath,
                                          Resource.ArrayIndex,
                                          static_cast<bool>(Resource.View),
                                          ShaderResourceType::Texture,
                                          Access);
        if (!Location)
            return std::unexpected(std::move(Location.error()));
        const auto& [SetIndex, Info] = *Location;
        const auto ArrayIndex        = Resource.ArrayIndex;
        Batches[SetIndex].AppendTextureWrite(
            Info.BindingIndex, ArrayIndex, static_cast<const VulkanTexture&>(*Resource.View.Texture), Resource.View);
    }
    for (const auto& Resource : Bindings.GetSamplers()) {
        auto Location = FindBinding(Resource.ParameterPath,
                                    Resource.ArrayIndex,
                                    static_cast<bool>(Resource.View.Sampler),
                                    ShaderResourceType::Sampler);
        if (!Location)
            return std::unexpected(std::move(Location.error()));
        const auto& [SetIndex, Info] = *Location;
        const auto ArrayIndex        = Resource.ArrayIndex;
        Batches[SetIndex].AppendSamplerWrite(
            Info.BindingIndex, ArrayIndex, static_cast<const VulkanSampler&>(*Resource.View.Sampler));
    }
    for (const auto& Resource : Bindings.GetTlas()) {
        auto Location = FindBinding(Resource.ParameterPath,
                                    Resource.ArrayIndex,
                                    static_cast<bool>(Resource.View.Tlas),
                                    ShaderResourceType::AccelerationStructure);
        if (!Location)
            return std::unexpected(std::move(Location.error()));
        const auto& [SetIndex, Info] = *Location;
        const auto ArrayIndex        = Resource.ArrayIndex;
        Batches[SetIndex].AppendAccelerationStructureWrite(
            Info.BindingIndex,
            ArrayIndex,
            static_cast<const VulkanTopLevelAccelerationStructure&>(*Resource.View.Tlas));
    }

    // Every reflected binding needs a write before borrowing sets. Individual array slots may stay empty.
    for (const auto& Set : m_Reflection.BindingSets) {
        for (const auto& Binding : Set.Bindings) {
            if (!Batches[Set.SetIndex].HasWrite(Binding.BindingIndex))
                return std::unexpected(
                    ErrorMessage(Format("Shader binding has unbound parameter '{}'", Binding.ParameterPath)));
        }
    }

    // Collect sets in layout order. The bindless table is shared across passes and owns its own writes.
    State.DescriptorSets.reserve(m_SetLayouts.size());
    for (Uint32 SetIndex = 0; SetIndex < m_SetLayouts.size(); ++SetIndex) {
        if (m_Reflection.BindlessSpace && SetIndex == *m_Reflection.BindlessSpace) {
            const auto Set = m_Descriptors.GetBindlessDescriptorSet();
            if (!Set)
                return std::unexpected(ErrorMessage("Bindless descriptor set is unavailable"));
            State.DescriptorSets.push_back(Set);
            continue;
        }
        const auto& Layout = m_SetLayouts[SetIndex];
        auto        Set    = m_Descriptors.AcquireDescriptorSet(Layout, Batches[SetIndex]);
        if (!Set)
            return std::unexpected(Set.error().Append(Format("Failed to acquire descriptor set {}", SetIndex)));
        State.DescriptorSets.push_back(*Set);
    }

    // Vulkan consumes dynamic offsets in set and binding order, independent of parameter order.
    std::ranges::sort(DynamicOffsets);
    State.DynamicOffsets.reserve(DynamicOffsets.size());
    for (const auto& Entry : DynamicOffsets)
        State.DynamicOffsets.push_back(std::get<2>(Entry));
    return State;
}

} // namespace SoulEngine
