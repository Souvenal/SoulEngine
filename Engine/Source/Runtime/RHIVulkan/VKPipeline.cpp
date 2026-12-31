module;

#include <vk_mem_alloc.h>

module RHIVulkan.Pipeline;

import magic_enum;
import vulkan;

import RHI;
import Shader;
import TaskGraph;
import std;

import RHIVulkan.Types;
import RHIVulkan.Capability;
import RHIVulkan.Descriptor;
import RHIVulkan.PipelineLayout;
import RHIVulkan.Context;
import RHIVulkan.Debug;
import RHIVulkan.Staging;
import Core;

namespace SoulEngine {

/// @brief Checks the numeric conversion for a single scalar or vector shader input.
[[nodiscard]] auto IsVertexFormatCompatible(RHIFormat Storage, const ShaderValueType& Type) -> bool {
    if (Type.RowCount != 1 || Type.ColumnCount == 0 || Type.ColumnCount > 4)
        return false;

    // Vulkan fills missing components and discards excess components during vertex fetch.
    switch (Storage) {
    case RHIFormat::R32_UINT:
        return Type.ScalarType == ShaderScalarType::Uint32;
    case RHIFormat::R8_UNORM:
    case RHIFormat::R8G8_UNORM:
    case RHIFormat::R8G8B8A8_UNORM:
    case RHIFormat::B8G8R8A8_UNORM:
    case RHIFormat::R8G8B8A8_SRGB:
    case RHIFormat::B8G8R8A8_SRGB:
    case RHIFormat::R16G16B16A16_SFLOAT:
    case RHIFormat::R32G32B32A32_SFLOAT:
    case RHIFormat::R32G32B32_SFLOAT:
    case RHIFormat::R32G32_SFLOAT:
    case RHIFormat::R32_SFLOAT:
        return Type.ScalarType == ShaderScalarType::Float32;
    default:
        return false;
    }
}

auto ResolveVulkanVertexInputLayout(const RHIVertexInputLayoutDesc&             Layout,
                                    std::span<const ShaderVertexInputAttribute> Inputs,
                                    Uint32                                      MaxVertexInputBindings)
    -> std::expected<VulkanVertexInputLayout, ErrorMessage> {
    if (Layout.Bindings.size() > MaxVertexInputBindings)
        return std::unexpected(ErrorMessage(Format(
            "Vertex layout requires {} bindings, device supports {}", Layout.Bindings.size(), MaxVertexInputBindings)));

    VulkanVertexInputLayout Result;
    Result.Bindings.reserve(Layout.Bindings.size());
    Result.Attributes.reserve(Inputs.size());
    for (Uint32 Slot = 0; Slot < Layout.Bindings.size(); ++Slot) {
        const auto& Binding = Layout.Bindings[Slot];
        if (Binding.Stride == 0)
            return std::unexpected(ErrorMessage(Format("Vertex input binding {} has zero stride", Slot)));
        for (const auto& Attr : Binding.Attributes) {
            if (Attr.SemanticName.empty())
                return std::unexpected(ErrorMessage("Vertex attribute requires a semantic name"));
        }
        Result.Bindings.push_back(
            {.binding   = Slot,
             .stride    = Binding.Stride,
             .inputRate = Binding.IsPerInstance ? vk::VertexInputRate::eInstance : vk::VertexInputRate::eVertex});
    }

    // Resolve only attributes consumed by this shader, preserving reflection order for device checks.
    for (const auto& Input : Inputs) {
        const auto Matches = [&](const auto& Attr) {
            return Attr.SemanticName == Input.SemanticName && Attr.SemanticIndex == Input.SemanticIndex;
        };
        if (Input.SemanticName.empty() || !Input.Location)
            return std::unexpected(ErrorMessage(Format(
                "Vertex input {}{} lacks a reflected semantic or location", Input.SemanticName, Input.SemanticIndex)));
        std::optional<std::reference_wrapper<const RHIVertexInputAttributeDesc>> Match;
        Uint32                                                                   Slot = 0;
        for (Uint32 Index = 0; Index < Layout.Bindings.size(); ++Index) {
            for (const auto& Attribute : Layout.Bindings[Index].Attributes) {
                if (!Matches(Attribute))
                    continue;
                if (Match || std::ranges::count_if(Inputs, Matches) > 1)
                    return std::unexpected(
                        ErrorMessage(Format("Ambiguous vertex input {}{}", Input.SemanticName, Input.SemanticIndex)));
                Match = std::cref(Attribute);
                Slot  = Index;
            }
        }
        if (!Match)
            return std::unexpected(
                ErrorMessage(Format("Missing vertex input {}{}", Input.SemanticName, Input.SemanticIndex)));
        const auto& Attr = Match->get();
        if (std::ranges::any_of(Result.Attributes, [&](const auto& A) { return A.location == *Input.Location; }))
            return std::unexpected(ErrorMessage(Format(
                "Vertex input {}{} duplicates location {}", Input.SemanticName, Input.SemanticIndex, *Input.Location)));
        if (!IsVertexFormatCompatible(Attr.Format, Input.ValueType))
            return std::unexpected(ErrorMessage(Format("Vertex input {}{} format {} is incompatible with {} ({}x{})",
                                                       Input.SemanticName,
                                                       Input.SemanticIndex,
                                                       magic_enum::enum_name(Attr.Format),
                                                       magic_enum::enum_name(Input.ValueType.ScalarType),
                                                       Input.ValueType.RowCount,
                                                       Input.ValueType.ColumnCount)));
        Result.Attributes.push_back(
            {.location = *Input.Location, .binding = Slot, .format = ToVkFormat(Attr.Format), .offset = Attr.Offset});
    }
    return Result;
}

auto VulkanSpecializationData::GetInfo() const -> std::optional<vk::SpecializationInfo> {
    if (MapEntries.empty())
        return std::nullopt;
    return vk::SpecializationInfo{
        .mapEntryCount = static_cast<Uint32>(MapEntries.size()),
        .pMapEntries   = MapEntries.data(),
        .dataSize      = Bytes.size(),
        .pData         = Bytes.data(),
    };
}

/// @brief Rejects duplicate or unknown specialization paths and scalar-type mismatches.
[[nodiscard]] auto ValidateSpecializationConstants(std::span<const RHISpecializationConstant> Values,
                                                   const ShaderReflection&                    Reflection)
    -> std::expected<void, ErrorMessage> {
    // Each reflected parameter path can receive one override per pipeline.
    std::vector<StringView> Seen;
    Seen.reserve(Values.size());
    for (const auto& Value : Values) {
        const auto ParameterPath = Value.GetParameterPath();
        if (std::ranges::contains(Seen, ParameterPath))
            return std::unexpected(
                ErrorMessage(Format("Specialization constant '{}' is provided more than once", ParameterPath)));
        Seen.push_back(ParameterPath);

        const auto Declaration = Reflection.FindSpecializationConstant(ParameterPath);
        if (!Declaration)
            return std::unexpected(ErrorMessage(
                Format("Specialization constant '{}' is not present in the shader reflection", ParameterPath)));

        if (Value.GetScalarType() != Declaration->get().ScalarType)
            return std::unexpected(ErrorMessage(
                Format("Specialization constant '{}' holds a value of the wrong scalar type (reflected as {})",
                       ParameterPath,
                       magic_enum::enum_name(Declaration->get().ScalarType))));
    }
    return {};
}

auto BuildVulkanSpecializationData(std::span<const RHISpecializationConstant> Values,
                                   const ShaderReflection&                    Reflection)
    -> std::expected<VulkanSpecializationData, ErrorMessage> {
    if (auto Result = ValidateSpecializationConstants(Values, Reflection); !Result)
        return std::unexpected(std::move(Result.error()));

    // Constants the host omits keep their shader-declared defaults.
    VulkanSpecializationData Data;
    Data.MapEntries.reserve(Values.size());
    for (const auto& Value : Values) {
        const auto   ParameterPath = Value.GetParameterPath();
        const auto   Declaration   = Reflection.FindSpecializationConstant(ParameterPath);
        const Uint32 Id            = Declaration->get().ConstantId;
        if (std::ranges::contains(Data.MapEntries, Id, &vk::SpecializationMapEntry::constantID))
            return std::unexpected(ErrorMessage(
                Format("Specialization constant '{}' shares SPIR-V ID {} with another override", ParameterPath, Id)));

        // Vulkan reads booleans as VkBool32 and numeric values at their reflected scalar width.
        auto       Bytes     = Value.GetBytes();
        vk::Bool32 BoolValue = VK_FALSE;
        if (Bytes.empty())
            return std::unexpected(
                ErrorMessage(Format("Specialization constant '{}' has no value bytes", ParameterPath)));

        if (Value.GetScalarType() == ShaderScalarType::Bool) {
            bool IsTrue = false;
            std::memcpy(&IsTrue, Bytes.data(), sizeof(IsTrue));
            BoolValue = IsTrue ? VK_TRUE : VK_FALSE;
            Bytes     = std::as_bytes(std::span{&BoolValue, 1});
        }

        if (Data.Bytes.size() > std::numeric_limits<Uint32>::max())
            return std::unexpected(ErrorMessage("Specialization constant data exceeds Vulkan's offset range"));

        Data.MapEntries.push_back({
            .constantID = Id,
            .offset     = static_cast<Uint32>(Data.Bytes.size()),
            .size       = Bytes.size(),
        });
        Data.Bytes.insert(Data.Bytes.end(), Bytes.begin(), Bytes.end());
    }
    return Data;
}

auto VulkanGraphicsPipeline::Create(const VulkanResourceContext&   Context,
                                    VulkanDescriptorManager&       Descriptors,
                                    StringView                     Name,
                                    const RHIGraphicsPipelineDesc& Desc)
    -> std::expected<UPtr<VulkanGraphicsPipeline>, ErrorMessage> {
    const auto& Code = Desc.Program.Code;
    if (Code.Target != ShaderTarget::SPIRV || Code.Data.empty() || Code.Data.size() % sizeof(Uint32))
        return std::unexpected(ErrorMessage("Vulkan requires SPIR-V shader code"));
    std::vector<Uint32> CodeWords(Code.Data.size() / sizeof(Uint32));
    std::memcpy(CodeWords.data(), Code.Data.data(), Code.Data.size());
    const std::span<const Uint32> Words(CodeWords);
    auto                          Layout = VulkanPipelineLayout::Create(
        Desc.Program.Reflection, ShaderStage::Vertex | ShaderStage::Fragment, Context, Descriptors, Name);
    if (!Layout)
        return std::unexpected(Layout.error().Append("Failed to create graphics pipeline layout"));
    // Shader stages
    const auto                 CodeVec = Words;
    vk::ShaderModuleCreateInfo ModuleCI{
        .codeSize = CodeVec.size() * sizeof(Uint32),
        .pCode    = CodeVec.data(),
    };
    auto [Res, Module] = Context.GetDevice().createShaderModule(ModuleCI);
    if (Res != vk::Result::eSuccess) {
        return std::unexpected(ErrorMessage(Format("Failed to create shader module for graphics program '{} + {}': {}",
                                                   Desc.Program.VertexEntryPointName,
                                                   Desc.Program.FragmentEntryPointName,
                                                   vk::to_string(Res))));
    }

    Context.GetDebugUtils().SetObjectName(
        *Module, Format("Internal/ShaderModule/Graphics/{}", Desc.Program.VertexEntryPointName));

    const auto Specialization =
        BuildVulkanSpecializationData(Desc.State.SpecializationConstants, Desc.Program.Reflection);
    if (!Specialization)
        return std::unexpected(Specialization.error());
    const auto       SpecInfo = Specialization->GetInfo();
    const std::array Stages{
        vk::PipelineShaderStageCreateInfo{
            .stage               = vk::ShaderStageFlagBits::eVertex,
            .module              = *Module,
            .pName               = Desc.Program.VertexEntryPointName.c_str(),
            .pSpecializationInfo = SpecInfo ? &*SpecInfo : nullptr,
        },
        vk::PipelineShaderStageCreateInfo{
            .stage               = vk::ShaderStageFlagBits::eFragment,
            .module              = *Module,
            .pName               = Desc.Program.FragmentEntryPointName.c_str(),
            .pSpecializationInfo = SpecInfo ? &*SpecInfo : nullptr,
        },
    };

    // Keep the resolved arrays alive until Vulkan consumes the pipeline create info.
    const auto& Inputs      = Desc.Program.Reflection.VertexInputs;
    auto        VertexInput = ResolveVulkanVertexInputLayout(
        Desc.State.VertexInputLayout, Inputs, VulkanCapability::Get().GetProperties().limits.maxVertexInputBindings);
    if (!VertexInput)
        return std::unexpected(std::move(VertexInput.error()).Append("Resolving Vulkan vertex inputs"));
    for (std::size_t Index = 0; Index < Inputs.size(); ++Index) {
        const auto Storage  = VertexInput->Attributes[Index].format;
        const auto Features = Context.GetPhysicalDevice().getFormatProperties(Storage).bufferFeatures;
        if (!(Features & vk::FormatFeatureFlagBits::eVertexBuffer))
            return std::unexpected(ErrorMessage(Format("Vertex input {}{} uses unsupported vertex buffer format {}",
                                                       Inputs[Index].SemanticName,
                                                       Inputs[Index].SemanticIndex,
                                                       vk::to_string(Storage))));
    }
    const vk::PipelineVertexInputStateCreateInfo VertexInputCI{
        .vertexBindingDescriptionCount   = static_cast<Uint32>(VertexInput->Bindings.size()),
        .pVertexBindingDescriptions      = VertexInput->Bindings.data(),
        .vertexAttributeDescriptionCount = static_cast<Uint32>(VertexInput->Attributes.size()),
        .pVertexAttributeDescriptions    = VertexInput->Attributes.data(),
    };

    // Most pipeline state is baked at creation time and cannot change, but some can be changed at draw
    // time without recreating the pipeline.
    //
    // e.g. viewport size, line width, blend constants.
    //
    // Declaring these dynamic states will cause the config of these value to be ignored.
    std::array<vk::DynamicState, 2> DynamicStates{
        vk::DynamicState::eViewport,
        vk::DynamicState::eScissor,
    };
    vk::PipelineDynamicStateCreateInfo DynamicStateCI{
        .dynamicStateCount = static_cast<Uint32>(DynamicStates.size()),
        .pDynamicStates    = DynamicStates.data(),
    };

    // If specifying statically:
    //
    // Viewport describes the region of the framebuffer to render to, and remember the size of the
    // swapchain images may be different from the window size, so we'll stick to the swapchain extent.
    //
    // Almost always (0, 0) -> (width, height) Defines the transformation from image to framebuffer, so
    // only the targeted region of the framebuffer will be affected.
    //
    // minDepth and maxDepth specify the depth range for the framebuffer, must be within [0.0, 1.0], but
    // min can be higher than max. If nothing special, just use standard (0.0, 1.0). vk::Viewport Viewport{
    //     .x = 0.0f, .y = 0.0f,
    //     .width = static_cast<float>(SwapchainExtent.width),
    //     .height = static_cast<float>(SwapchainExtent.height),
    //     .minDepth = 0.0f, .maxDepth = 1.0f,
    // };
    //
    // Scissor defines the region in which pixels will be stored, so outside the rect, no storage.
    // vk::Rect2D Scissor{
    //     .offset = vk::Offset2D{0, 0},
    //     .extent = SwapchainExtent,
    // };
    vk::PipelineViewportStateCreateInfo ViewportStateCI{
        .viewportCount = 1,
        .scissorCount  = 1,
    };

    // TODO: Support tessellation and geometry shader
    vk::PipelineInputAssemblyStateCreateInfo InputAssemblyCI{
        .topology = vk::PrimitiveTopology::eTriangleList,
    };

    // Besides rasterization, rasterizer in vulkan also performs depth testing, face culling and scissor test.
    //
    // Can also configure fill entire polygons or just the edges (wireframe-rendering).
    //
    // TODO: shadow maps
    vk::PipelineRasterizationStateCreateInfo RasterizerCI{
        // If true, fragments beyond the near and far planes are clamped to them instead of discarded.
        // Useful for *shadow mapping*. Requires a GPU feature.
        .depthClampEnable        = false,
        // If true, rasterization is disabled, basically disabling any output.
        .rasterizerDiscardEnable = false,
        // fill / line / point (line and point require GPU feature) TODO: support all of these in RHI
        // .polygonMode = Desc.State.Rasterizer.FillMode ? vk::PolygonMode::eFill : vk::PolygonMode::eLine,
        .polygonMode             = vk::PolygonMode::eFill,
        // none / back / front TODO: support all of these in RHI .cullMode = Desc.State.Rasterizer.CullMode ?
        // vk::CullModeFlagBits::eBack
        //                                        : vk::CullModeFlagBits::eNone,
        .cullMode                = vk::CullModeFlagBits::eNone,
        // clockwise / counter-clockwise TODO: support changing in RHI
        .frontFace               = vk::FrontFace::eCounterClockwise,
        // describe the thickness in terms of number of fragments thicker than 1.0f needs *wideLines* GPU
        // feature .lineWidth = Desc.State.Rasterizer.LineWidth,
        .lineWidth               = 1.0f};

    // Why is MSAA cheaper than SSAA? Because MSAA is selective, only in edges of polygons, and there are
    // hardware optimizations for MSAA.
    //
    // TODO: implement MSAA
    vk::PipelineMultisampleStateCreateInfo MultisampleCI{
        .rasterizationSamples = vk::SampleCountFlagBits::e1,
    };

    bool                                    HasDepth = Desc.State.DepthFormat != RHIFormat::Unknown;
    vk::PipelineDepthStencilStateCreateInfo DepthStencilCI{
        .depthTestEnable       = Desc.State.DepthStencil.DepthTestEnable ? vk::True : vk::False,
        .depthWriteEnable      = Desc.State.DepthStencil.DepthWriteEnable ? vk::True : vk::False,
        .depthCompareOp        = vk::CompareOp::eLessOrEqual,
        .depthBoundsTestEnable = vk::False,
        .stencilTestEnable     = vk::False,
        .front                 = {},
        .back                  = {},
        .minDepthBounds        = 0.0f,
        .maxDepthBounds        = 1.0f,
    };

    // After fragment shader returns a color, it needs to be combined with that in the framebuffer. There
    // are 2 ways:
    // - mix old and new
    // - combine old and new with bitwise operations
    //
    // PipelineColorBlendAttachmentState is for per attached framebuffer PipelineColorBlendStateCreateInfo
    // is for global settings
    //
    std::vector<vk::PipelineColorBlendAttachmentState> BlendAttachments;
    BlendAttachments.reserve(Desc.State.ColorAttachments.size());
    for (const auto& ColorAttachment : Desc.State.ColorAttachments) {
        const auto& Blend           = ColorAttachment.Blend;
        const auto  ToVkBlendFactor = [](RHIBlendFactor F) -> vk::BlendFactor {
            switch (F) {
            case RHIBlendFactor::Zero:
                return vk::BlendFactor::eZero;
            case RHIBlendFactor::One:
                return vk::BlendFactor::eOne;
            case RHIBlendFactor::SrcColor:
                return vk::BlendFactor::eSrcColor;
            case RHIBlendFactor::OneMinusSrcColor:
                return vk::BlendFactor::eOneMinusSrcColor;
            case RHIBlendFactor::DstColor:
                return vk::BlendFactor::eDstColor;
            case RHIBlendFactor::OneMinusDstColor:
                return vk::BlendFactor::eOneMinusDstColor;
            case RHIBlendFactor::SrcAlpha:
                return vk::BlendFactor::eSrcAlpha;
            case RHIBlendFactor::OneMinusSrcAlpha:
                return vk::BlendFactor::eOneMinusSrcAlpha;
            case RHIBlendFactor::DstAlpha:
                return vk::BlendFactor::eDstAlpha;
            case RHIBlendFactor::OneMinusDstAlpha:
                return vk::BlendFactor::eOneMinusDstAlpha;
            }
            return vk::BlendFactor::eZero;
        };
        const auto ToVkBlendOp = [](RHIBlendOp Op) -> vk::BlendOp {
            switch (Op) {
            case RHIBlendOp::Add:
                return vk::BlendOp::eAdd;
            case RHIBlendOp::Subtract:
                return vk::BlendOp::eSubtract;
            case RHIBlendOp::ReverseSubtract:
                return vk::BlendOp::eReverseSubtract;
            case RHIBlendOp::Min:
                return vk::BlendOp::eMin;
            case RHIBlendOp::Max:
                return vk::BlendOp::eMax;
            }
            return vk::BlendOp::eAdd;
        };
        BlendAttachments.push_back(vk::PipelineColorBlendAttachmentState{
            .blendEnable         = Blend.BlendEnable ? vk::True : vk::False,
            .srcColorBlendFactor = ToVkBlendFactor(Blend.SrcColorBlendFactor),
            .dstColorBlendFactor = ToVkBlendFactor(Blend.DstColorBlendFactor),
            .colorBlendOp        = ToVkBlendOp(Blend.ColorBlendOp),
            .srcAlphaBlendFactor = ToVkBlendFactor(Blend.SrcAlphaBlendFactor),
            .dstAlphaBlendFactor = ToVkBlendFactor(Blend.DstAlphaBlendFactor),
            .alphaBlendOp        = ToVkBlendOp(Blend.AlphaBlendOp),
            .colorWriteMask      = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                                   vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA,
        });
    }
    vk::PipelineColorBlendStateCreateInfo BlendCI{
        // set to True if we want bitwise op, which will disable blending settings above
        .logicOpEnable   = vk::False,
        .logicOp         = vk::LogicOp::eCopy,
        .attachmentCount = static_cast<Uint32>(BlendAttachments.size()),
        .pAttachments    = BlendAttachments.data(),
    };

    const auto ColorRHIFormats = Desc.State.ColorAttachments | std::views::transform(&RHIColorAttachmentState::Format) |
                                 std::ranges::to<std::vector<RHIFormat>>();
    const auto ColorFormats =
        ColorRHIFormats | std::views::transform(ToVkFormat) | std::ranges::to<std::vector<vk::Format>>();
    vk::Format DepthVkFormat = HasDepth ? ToVkFormat(Desc.State.DepthFormat) : vk::Format::eUndefined;

    // Dynamic rendering allows us to specify color, depth, stencil attachments directly after the
    // pipeline is created
    vk::PipelineRenderingCreateInfo RenderingCI{
        .colorAttachmentCount    = static_cast<Uint32>(ColorFormats.size()),
        .pColorAttachmentFormats = ColorFormats.data(),
        .depthAttachmentFormat   = DepthVkFormat,
    };
    vk::StructureChain<vk::GraphicsPipelineCreateInfo, vk::PipelineRenderingCreateInfo> PipelineChain = {
        {.stageCount          = static_cast<Uint32>(Stages.size()),
         .pStages             = Stages.data(),
         .pVertexInputState   = &VertexInputCI,
         .pInputAssemblyState = &InputAssemblyCI,
         .pViewportState      = &ViewportStateCI,
         .pRasterizationState = &RasterizerCI,
         .pMultisampleState   = &MultisampleCI,
         .pDepthStencilState  = HasDepth ? &DepthStencilCI : nullptr,
         .pColorBlendState    = &BlendCI,
         .pDynamicState       = &DynamicStateCI,
         .layout              = Layout->Get(),
         // using dynamic rendering rather than traditional render pass
         .renderPass          = nullptr},
        RenderingCI};

    auto [PipelineResult, VkPipeline] =
        Context.GetDevice().createGraphicsPipeline(nullptr, PipelineChain.get<vk::GraphicsPipelineCreateInfo>());
    if (PipelineResult != vk::Result::eSuccess)
        return std::unexpected(
            ErrorMessage(Format("Failed to create graphics pipeline: {}", vk::to_string(PipelineResult))));

    Context.GetDebugUtils().SetObjectName(*VkPipeline, Name);

    auto Ret            = std::make_unique<VulkanGraphicsPipeline>(String(Name), std::move(*Layout));
    Ret->m_VkPipeline   = std::move(VkPipeline);
    Ret->m_ColorFormats = ColorRHIFormats;
    Ret->m_DepthFormat  = Desc.State.DepthFormat;
    return Ret;
}

auto VulkanComputePipeline::Create(const VulkanResourceContext&  Context,
                                   VulkanDescriptorManager&      Descriptors,
                                   StringView                    Name,
                                   const RHIComputePipelineDesc& Desc)
    -> std::expected<UPtr<VulkanComputePipeline>, ErrorMessage> {
    const auto& Code = Desc.Program.Code;
    if (Code.Target != ShaderTarget::SPIRV || Code.Data.empty() || Code.Data.size() % sizeof(Uint32))
        return std::unexpected(ErrorMessage("Vulkan requires SPIR-V shader code"));
    std::vector<Uint32> CodeWords(Code.Data.size() / sizeof(Uint32));
    std::memcpy(CodeWords.data(), Code.Data.data(), Code.Data.size());
    const std::span<const Uint32> Words(CodeWords);
    auto                          Layout =
        VulkanPipelineLayout::Create(Desc.Program.Reflection, ShaderStage::Compute, Context, Descriptors, Name);
    if (!Layout)
        return std::unexpected(Layout.error().Append("Failed to create compute pipeline layout"));

    vk::raii::ShaderModule ShaderModule = nullptr;
    {
        vk::ShaderModuleCreateInfo ModuleCI{
            .codeSize = Words.size() * sizeof(Uint32),
            .pCode    = Words.data(),
        };
        auto [ModuleResult, Module] = Context.GetDevice().createShaderModule(ModuleCI);
        if (ModuleResult != vk::Result::eSuccess)
            return std::unexpected(
                ErrorMessage(Format("Failed to create compute shader module: {}", vk::to_string(ModuleResult))));
        ShaderModule = std::move(Module);
        Context.GetDebugUtils().SetObjectName(*ShaderModule, Name);
    }

    const auto Specialization =
        BuildVulkanSpecializationData(Desc.State.SpecializationConstants, Desc.Program.Reflection);
    if (!Specialization)
        return std::unexpected(Specialization.error());
    const auto SpecInfo = Specialization->GetInfo();

    // VkSpecializationInfo rides the dedicated pSpecializationInfo field; it is not a pNext-chainable
    // struct (no sType).
    vk::PipelineShaderStageCreateInfo StageCI{
        .stage               = vk::ShaderStageFlagBits::eCompute,
        .module              = *ShaderModule,
        .pName               = Desc.Program.ComputeEntryPointName.c_str(),
        .pSpecializationInfo = SpecInfo ? &*SpecInfo : nullptr,
    };

    vk::ComputePipelineCreateInfo PipelineCI{
        .stage  = StageCI,
        .layout = Layout->Get(),
    };

    auto [PipelineResult, Pipeline] = Context.GetDevice().createComputePipeline(nullptr, PipelineCI);
    if (PipelineResult != vk::Result::eSuccess)
        return std::unexpected(
            ErrorMessage(Format("Failed to create compute pipeline: {}", vk::to_string(PipelineResult))));

    Context.GetDebugUtils().SetObjectName(*Pipeline, Name);

    auto Ret          = std::make_unique<VulkanComputePipeline>(String(Name), std::move(*Layout));
    Ret->m_VkPipeline = std::move(Pipeline);
    return Ret;
}

[[nodiscard]] auto AlignUp(Uint64 Value, Uint64 Alignment) -> std::expected<Uint64, ErrorMessage> {
    if (Alignment == 0)
        return std::unexpected(ErrorMessage("SBT alignment must be non-zero"));
    const Uint64 Remainder = Value % Alignment;
    if (Remainder == 0)
        return Value;
    const Uint64 Padding = Alignment - Remainder;
    if (Value > std::numeric_limits<Uint64>::max() - Padding)
        return std::unexpected(ErrorMessage("SBT size alignment overflow"));
    return Value + Padding;
}

[[nodiscard]] auto AddRecordRegion(Uint64&                               Cursor,
                                   Uint64                                RecordStride,
                                   Uint64                                BaseAlignment,
                                   Uint32                                RecordCount,
                                   VulkanShaderBindingTableRegionLayout& Out) -> std::expected<void, ErrorMessage> {
    Out = {.Offset = 0, .Stride = 0, .Size = 0, .RecordCount = RecordCount};
    if (RecordCount == 0)
        return {};

    auto AlignedOffset = AlignUp(Cursor, BaseAlignment);
    if (!AlignedOffset)
        return std::unexpected(AlignedOffset.error());
    if (RecordCount > std::numeric_limits<Uint64>::max() / RecordStride)
        return std::unexpected(ErrorMessage("SBT region size overflow"));

    Out.Offset = *AlignedOffset;
    Out.Stride = RecordStride;
    Out.Size   = static_cast<Uint64>(RecordCount) * RecordStride;
    if (Out.Offset > std::numeric_limits<Uint64>::max() - Out.Size)
        return std::unexpected(ErrorMessage("SBT total size overflow"));
    Cursor = Out.Offset + Out.Size;
    return {};
}

struct VulkanRayTracingShaderGroupIndices {
    Uint32              RayGeneration = vk::ShaderUnusedKHR;
    std::vector<Uint32> Miss          = {};
    std::vector<Uint32> Hit           = {};
    std::vector<Uint32> Callable      = {};
};

struct VulkanRayTracingShaderStates {
    vk::raii::ShaderModule                              Module       = nullptr;
    std::vector<vk::PipelineShaderStageCreateInfo>      Stages       = {};
    std::vector<vk::RayTracingShaderGroupCreateInfoKHR> Groups       = {};
    VulkanRayTracingShaderGroupIndices                  GroupIndices = {};
};

[[nodiscard]] auto CreateRayTracingShaderStates(vk::raii::Device&                Device,
                                                VulkanDebugUtils&                DebugUtils,
                                                const RHIRayTracingPipelineDesc& Desc)
    -> std::expected<VulkanRayTracingShaderStates, ErrorMessage> {
    const auto& Program = Desc.Program;
    if (Program.Code.Target != ShaderTarget::SPIRV || Program.Code.Data.empty() ||
        Program.Code.Data.size() % sizeof(Uint32))
        return std::unexpected(ErrorMessage("Ray-tracing shader program has no SPIR-V code"));
    if (Program.RayGenerationEntryPointName.empty())
        return std::unexpected(ErrorMessage("Ray-tracing shader program has no ray-generation entry point"));

    std::vector<Uint32> CodeWords(Program.Code.Data.size() / sizeof(Uint32));
    std::memcpy(CodeWords.data(), Program.Code.Data.data(), Program.Code.Data.size());
    vk::ShaderModuleCreateInfo ModuleCI{
        .codeSize = Program.Code.Data.size(),
        .pCode    = CodeWords.data(),
    };
    auto [ModuleResult, Module] = Device.createShaderModule(ModuleCI);
    if (ModuleResult != vk::Result::eSuccess) {
        return std::unexpected(ErrorMessage(Format("Failed to create shader module for ray-tracing program '{}': {}",
                                                   Program.RayGenerationEntryPointName,
                                                   vk::to_string(ModuleResult))));
    }
    DebugUtils.SetObjectName(*Module,
                             Format("Internal/ShaderModule/RayTracing/{}", Program.RayGenerationEntryPointName));

    VulkanRayTracingShaderStates Result{.Module = std::move(Module)};
    const auto                   AppendStage = [&](vk::ShaderStageFlagBits Stage, const String& EntryPoint) -> Uint32 {
        Result.Stages.push_back(vk::PipelineShaderStageCreateInfo{
            .stage  = Stage,
            .module = *Result.Module,
            .pName  = EntryPoint.c_str(),
        });
        return static_cast<Uint32>(Result.Stages.size() - 1);
    };
    const auto AppendOptionalStage = [&](vk::ShaderStageFlagBits      Stage,
                                         const std::optional<String>& EntryPoint) -> Uint32 {
        if (!EntryPoint.has_value())
            return vk::ShaderUnusedKHR;
        return AppendStage(Stage, *EntryPoint);
    };

    const Uint32 RayGenerationStage =
        AppendStage(vk::ShaderStageFlagBits::eRaygenKHR, Program.RayGenerationEntryPointName);
    Result.Groups.push_back(vk::RayTracingShaderGroupCreateInfoKHR{
        .type               = vk::RayTracingShaderGroupTypeKHR::eGeneral,
        .generalShader      = RayGenerationStage,
        .closestHitShader   = vk::ShaderUnusedKHR,
        .anyHitShader       = vk::ShaderUnusedKHR,
        .intersectionShader = vk::ShaderUnusedKHR,
    });
    Result.GroupIndices.RayGeneration = 0;

    for (const auto& EntryPoint : Program.MissEntryPointNames) {
        const Uint32 Stage = AppendStage(vk::ShaderStageFlagBits::eMissKHR, EntryPoint);
        Result.Groups.push_back(vk::RayTracingShaderGroupCreateInfoKHR{
            .type               = vk::RayTracingShaderGroupTypeKHR::eGeneral,
            .generalShader      = Stage,
            .closestHitShader   = vk::ShaderUnusedKHR,
            .anyHitShader       = vk::ShaderUnusedKHR,
            .intersectionShader = vk::ShaderUnusedKHR,
        });
        Result.GroupIndices.Miss.push_back(static_cast<Uint32>(Result.Groups.size() - 1));
    }

    for (const auto& HitGroup : Program.HitGroups) {
        const Uint32 ClosestHit =
            AppendOptionalStage(vk::ShaderStageFlagBits::eClosestHitKHR, HitGroup.ClosestHitEntryPointName);
        const Uint32 AnyHit = AppendOptionalStage(vk::ShaderStageFlagBits::eAnyHitKHR, HitGroup.AnyHitEntryPointName);
        const Uint32 Intersection =
            AppendOptionalStage(vk::ShaderStageFlagBits::eIntersectionKHR, HitGroup.IntersectionEntryPointName);

        vk::RayTracingShaderGroupTypeKHR Type = vk::RayTracingShaderGroupTypeKHR::eTrianglesHitGroup;
        switch (HitGroup.Type) {
        case ShaderRayTracingHitGroupType::Triangles:
            if (Intersection != vk::ShaderUnusedKHR)
                return std::unexpected(ErrorMessage("Triangle hit groups cannot contain an intersection shader"));
            break;
        case ShaderRayTracingHitGroupType::Procedural:
            if (Intersection == vk::ShaderUnusedKHR)
                return std::unexpected(ErrorMessage("Procedural hit groups require an intersection shader"));
            Type = vk::RayTracingShaderGroupTypeKHR::eProceduralHitGroup;
            break;
        case ShaderRayTracingHitGroupType::Unknown:
            return std::unexpected(ErrorMessage("Ray-tracing hit group has an unknown type"));
        }

        Result.Groups.push_back(vk::RayTracingShaderGroupCreateInfoKHR{
            .type               = Type,
            .generalShader      = vk::ShaderUnusedKHR,
            .closestHitShader   = ClosestHit,
            .anyHitShader       = AnyHit,
            .intersectionShader = Intersection,
        });
        Result.GroupIndices.Hit.push_back(static_cast<Uint32>(Result.Groups.size() - 1));
    }

    for (const auto& EntryPoint : Program.CallableEntryPointNames) {
        const Uint32 Stage = AppendStage(vk::ShaderStageFlagBits::eCallableKHR, EntryPoint);
        Result.Groups.push_back(vk::RayTracingShaderGroupCreateInfoKHR{
            .type               = vk::RayTracingShaderGroupTypeKHR::eGeneral,
            .generalShader      = Stage,
            .closestHitShader   = vk::ShaderUnusedKHR,
            .anyHitShader       = vk::ShaderUnusedKHR,
            .intersectionShader = vk::ShaderUnusedKHR,
        });
        Result.GroupIndices.Callable.push_back(static_cast<Uint32>(Result.Groups.size() - 1));
    }

    if (!Desc.State.ShaderGroups.empty()) {
        if (Desc.State.ShaderGroups.size() != Result.Groups.size()) {
            return std::unexpected(ErrorMessage(Format(
                "Ray-tracing pipeline descriptor specifies {} shader groups, but the linked program produces {} groups",
                Desc.State.ShaderGroups.size(),
                Result.Groups.size())));
        }
        for (Uint32 GroupIndex = 0; GroupIndex < Desc.State.ShaderGroups.size(); ++GroupIndex) {
            const auto Expected = Desc.State.ShaderGroups[GroupIndex].Type;
            const auto Actual   = Result.Groups[GroupIndex].type;
            const bool bMatches = (Expected == RHIRayTracingShaderGroupType::General &&
                                   Actual == vk::RayTracingShaderGroupTypeKHR::eGeneral) ||
                                  (Expected == RHIRayTracingShaderGroupType::TrianglesHit &&
                                   Actual == vk::RayTracingShaderGroupTypeKHR::eTrianglesHitGroup) ||
                                  (Expected == RHIRayTracingShaderGroupType::ProceduralHit &&
                                   Actual == vk::RayTracingShaderGroupTypeKHR::eProceduralHitGroup);
            if (!bMatches) {
                return std::unexpected(ErrorMessage(Format(
                    "Ray-tracing shader group {} does not match the linked program's group category", GroupIndex)));
            }
        }
    }

    return Result;
}

[[nodiscard]] auto MakeRegion(vk::DeviceAddress Address, const VulkanShaderBindingTableRegionLayout& Layout)
    -> vk::StridedDeviceAddressRegionKHR {
    if (Layout.RecordCount == 0)
        return {};
    return vk::StridedDeviceAddressRegionKHR{
        .deviceAddress = Address + Layout.Offset,
        .stride        = Layout.Stride,
        .size          = Layout.Size,
    };
}

[[nodiscard]] auto PopulateShaderBindingTableData(const std::vector<Uint8>&                 Handles,
                                                  Uint32                                    HandleSize,
                                                  const VulkanRayTracingShaderGroupIndices& Groups,
                                                  const VulkanShaderBindingTableLayout&     Layout)
    -> std::expected<std::vector<Uint8>, ErrorMessage> {
    std::vector<Uint8> Data(Layout.TotalSize, 0);
    const auto         WriteRegion =
        [&](const std::vector<Uint32>&                  GroupIndices,
            const VulkanShaderBindingTableRegionLayout& Region) -> std::expected<void, ErrorMessage> {
        if (GroupIndices.size() != Region.RecordCount)
            return std::unexpected(ErrorMessage("SBT group-index count does not match region record count"));
        for (Uint32 RecordIndex = 0; RecordIndex < GroupIndices.size(); ++RecordIndex) {
            const Uint32 GroupIndex   = GroupIndices[RecordIndex];
            const Uint64 HandleOffset = static_cast<Uint64>(GroupIndex) * HandleSize;
            const Uint64 Destination  = Region.Offset + static_cast<Uint64>(RecordIndex) * Region.Stride;
            if (HandleOffset + HandleSize > Handles.size() || Destination + HandleSize > Data.size())
                return std::unexpected(ErrorMessage("SBT shader group handle copy exceeds allocated storage"));
            std::memcpy(Data.data() + Destination, Handles.data() + HandleOffset, HandleSize);
        }
        return {};
    };

    if (Groups.RayGeneration == vk::ShaderUnusedKHR)
        return std::unexpected(ErrorMessage("SBT is missing its ray-generation shader group"));
    if (auto R = WriteRegion(std::vector<Uint32>{Groups.RayGeneration}, Layout.RayGeneration); !R)
        return std::unexpected(R.error());
    if (auto R = WriteRegion(Groups.Miss, Layout.Miss); !R)
        return std::unexpected(R.error());
    if (auto R = WriteRegion(Groups.Hit, Layout.Hit); !R)
        return std::unexpected(R.error());
    if (auto R = WriteRegion(Groups.Callable, Layout.Callable); !R)
        return std::unexpected(R.error());
    return Data;
}

auto VulkanCreateShaderBindingTableLayout(Uint32 HandleSize,
                                          Uint32 HandleAlignment,
                                          Uint32 BaseAlignment,
                                          Uint32 MaxShaderGroupStride,
                                          Uint32 RayGenerationRecordCount,
                                          Uint32 MissRecordCount,
                                          Uint32 HitRecordCount,
                                          Uint32 CallableRecordCount)
    -> std::expected<VulkanShaderBindingTableLayout, ErrorMessage> {
    if (HandleSize == 0 || HandleAlignment == 0 || BaseAlignment == 0)
        return std::unexpected(ErrorMessage("Vulkan ray-tracing SBT properties must be non-zero"));
    if (RayGenerationRecordCount != 1)
        return std::unexpected(
            ErrorMessage("A Vulkan ray-tracing pipeline requires exactly one ray-generation SBT record"));

    auto RecordStride = AlignUp(HandleSize, HandleAlignment);
    if (!RecordStride)
        return std::unexpected(RecordStride.error());
    if (*RecordStride > MaxShaderGroupStride) {
        return std::unexpected(ErrorMessage(Format(
            "SBT record stride {} exceeds device maxShaderGroupStride {}", *RecordStride, MaxShaderGroupStride)));
    }

    VulkanShaderBindingTableLayout Result{
        .HandleSize   = HandleSize,
        .RecordStride = *RecordStride,
    };
    Uint64 Cursor = 0;
    if (auto R =
            AddRecordRegion(Cursor, Result.RecordStride, BaseAlignment, RayGenerationRecordCount, Result.RayGeneration);
        !R)
        return std::unexpected(R.error());
    if (auto R = AddRecordRegion(Cursor, Result.RecordStride, BaseAlignment, MissRecordCount, Result.Miss); !R)
        return std::unexpected(R.error());
    if (auto R = AddRecordRegion(Cursor, Result.RecordStride, BaseAlignment, HitRecordCount, Result.Hit); !R)
        return std::unexpected(R.error());
    if (auto R = AddRecordRegion(Cursor, Result.RecordStride, BaseAlignment, CallableRecordCount, Result.Callable); !R)
        return std::unexpected(R.error());
    Result.TotalSize = Cursor;
    return Result;
}

VulkanRayTracingPipeline::~VulkanRayTracingPipeline() {
    if (m_SbtAllocation)
        m_DeferredQueue->Enqueue(m_SbtBuffer, m_SbtAllocation);
}

auto VulkanRayTracingPipeline::Create(const VulkanResourceContext&     Context,
                                      VulkanDescriptorManager&         Descriptors,
                                      VulkanStagingBelt&               Staging,
                                      StringView                       Name,
                                      const RHIRayTracingPipelineDesc& Desc)
    -> std::expected<UPtr<VulkanRayTracingPipeline>, ErrorMessage> {
    if (!VulkanCapability::Get().IsRayTracingAvailable())
        return std::unexpected(ErrorMessage("Hardware ray tracing is unavailable"));

    const auto& Properties = VulkanCapability::Get().GetProperties<vk::PhysicalDeviceRayTracingPipelinePropertiesKHR>();
    if (Desc.State.MaxRecursionDepth == 0 || Desc.State.MaxRecursionDepth > Properties.maxRayRecursionDepth) {
        return std::unexpected(ErrorMessage(Format("Requested ray recursion depth {} exceeds device limit {}",
                                                   Desc.State.MaxRecursionDepth,
                                                   Properties.maxRayRecursionDepth)));
    }

    auto Layout =
        VulkanPipelineLayout::Create(Desc.Program.Reflection,
                                     ShaderStage::RayGeneration | ShaderStage::Intersection | ShaderStage::AnyHit |
                                         ShaderStage::ClosestHit | ShaderStage::Miss | ShaderStage::Callable,
                                     Context,
                                     Descriptors,
                                     Name);
    if (!Layout)
        return std::unexpected(Layout.error().Append("Failed to create raytracing pipeline layout"));
    auto ShaderStates = CreateRayTracingShaderStates(Context.GetDevice(), Context.GetDebugUtils(), Desc);
    if (!ShaderStates)
        return std::unexpected(ShaderStates.error().Append("Failed to lower ray-tracing shader stages and groups"));

    const auto Specialization =
        BuildVulkanSpecializationData(Desc.State.SpecializationConstants, Desc.Program.Reflection);
    if (!Specialization)
        return std::unexpected(Specialization.error());
    const auto SpecInfo = Specialization->GetInfo();
    if (SpecInfo)
        for (auto& Stage : ShaderStates->Stages)
            Stage.pSpecializationInfo = &*SpecInfo;

    vk::RayTracingPipelineCreateInfoKHR PipelineCI{
        .stageCount                   = static_cast<Uint32>(ShaderStates->Stages.size()),
        .pStages                      = ShaderStates->Stages.data(),
        .groupCount                   = static_cast<Uint32>(ShaderStates->Groups.size()),
        .pGroups                      = ShaderStates->Groups.data(),
        .maxPipelineRayRecursionDepth = Desc.State.MaxRecursionDepth,
        .layout                       = Layout->Get(),
    };
    auto [PipelineResult, VkPipeline] =
        Context.GetDevice().createRayTracingPipelineKHR(nullptr, nullptr, PipelineCI, nullptr);
    if (PipelineResult != vk::Result::eSuccess) {
        return std::unexpected(
            ErrorMessage(Format("Failed to create ray-tracing pipeline: {}", vk::to_string(PipelineResult))));
    }
    Context.GetDebugUtils().SetObjectName(*VkPipeline, Name);

    const Uint32 GroupCount     = static_cast<Uint32>(ShaderStates->Groups.size());
    const Uint64 HandleDataSize = static_cast<Uint64>(GroupCount) * Properties.shaderGroupHandleSize;
    if (HandleDataSize > std::numeric_limits<std::size_t>::max())
        return std::unexpected(ErrorMessage("Ray-tracing shader group handle query size exceeds host address space"));
    std::vector<Uint8> Handles(HandleDataSize);
    const auto         HandleResult =
        VkPipeline.getRayTracingShaderGroupHandlesKHR(0, GroupCount, Handles.size(), Handles.data());
    if (HandleResult != vk::Result::eSuccess) {
        return std::unexpected(
            ErrorMessage(Format("Failed to query ray-tracing shader group handles: {}", vk::to_string(HandleResult))));
    }

    const auto PopulateTable = [&](VulkanShaderBindingTableLayout&& Layout)
        -> std::expected<std::pair<VulkanShaderBindingTableLayout, std::vector<Uint8>>, ErrorMessage> {
        return PopulateShaderBindingTableData(
                   Handles, Properties.shaderGroupHandleSize, ShaderStates->GroupIndices, Layout)
            .transform_error([](const ErrorMessage& Error) {
                return Error.Append("Failed to populate shader-binding-table records");
            })
            .transform([&Layout](std::vector<Uint8>&& Data) { return std::pair{std::move(Layout), std::move(Data)}; });
    };
    auto Sbt = VulkanCreateShaderBindingTableLayout(Properties.shaderGroupHandleSize,
                                                    Properties.shaderGroupHandleAlignment,
                                                    Properties.shaderGroupBaseAlignment,
                                                    Properties.maxShaderGroupStride,
                                                    1,
                                                    static_cast<Uint32>(ShaderStates->GroupIndices.Miss.size()),
                                                    static_cast<Uint32>(ShaderStates->GroupIndices.Hit.size()),
                                                    static_cast<Uint32>(ShaderStates->GroupIndices.Callable.size()))
                   .transform_error([](const ErrorMessage& Error) {
                       return Error.Append("Failed to calculate shader-binding-table layout");
                   })
                   .and_then(PopulateTable);
    if (!Sbt)
        return std::unexpected(std::move(Sbt.error()));
    auto& [SbtLayout, SbtData] = *Sbt;

    // Device-local SBT storage with the base address aligned at creation, so the strided regions bake
    // below without a post-hoc alignment check. The packed bytes ride a frame-affined task to the
    // frame-start upload batch (GpuOnly buffer contract): a same-frame trace pass is safe by submission
    // order. The SBT read access is outside the RHIBufferUsage vocabulary, so the explicit-access belt
    // entry supplies eShaderRead directly.
    const vk::BufferCreateInfo SbtCI{
        .size        = SbtLayout.TotalSize,
        .usage       = vk::BufferUsageFlagBits::eShaderBindingTableKHR | vk::BufferUsageFlagBits::eShaderDeviceAddress |
                       vk::BufferUsageFlagBits::eTransferDst,
        .sharingMode = vk::SharingMode::eExclusive,
    };
    const VmaAllocationCreateInfo SbtAllocInfo{
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
    };
    vk::Buffer    SbtBuffer;
    VmaAllocation SbtAllocation = nullptr;
    if (vmaCreateBufferWithAlignment(Context.GetAllocator(),
                                     reinterpret_cast<const VkBufferCreateInfo*>(&SbtCI),
                                     &SbtAllocInfo,
                                     Properties.shaderGroupBaseAlignment,
                                     reinterpret_cast<VkBuffer*>(&SbtBuffer),
                                     &SbtAllocation,
                                     nullptr) != VK_SUCCESS)
        return std::unexpected(ErrorMessage("Failed to allocate shader-binding-table buffer via VMA"));
    Context.GetDebugUtils().SetObjectName(SbtBuffer, Format("{}#ShaderBindingTable", Name));
    const vk::DeviceAddress SbtAddress =
        Context.GetDevice().getBufferAddress(vk::BufferDeviceAddressInfo{.buffer = SbtBuffer});

    auto EnqueueResult = TaskGraph::Get().EnqueueFrameTask(
        ThreadQueue::RHI, [&Staging, Name = String(Name), SbtBuffer, Data = std::move(SbtData)]() mutable {
            Staging.EnqueueBufferUpload(
                Name, SbtBuffer, vk::AccessFlagBits2::eShaderRead, std::as_bytes(std::span{Data}));
        });
    if (!EnqueueResult) {
        // Never GPU-visible: destroy in place instead of retiring.
        vmaDestroyBuffer(Context.GetAllocator(), static_cast<VkBuffer>(SbtBuffer), SbtAllocation);
        return std::unexpected(EnqueueResult.error().Append("Failed to enqueue shader-binding-table upload"));
    }

    auto Result                   = std::make_unique<VulkanRayTracingPipeline>(String(Name), std::move(*Layout));
    Result->m_VkPipeline          = std::move(VkPipeline);
    Result->m_DeferredQueue       = &Context.GetDeferredDeletionQueue();
    Result->m_SbtBuffer           = SbtBuffer;
    Result->m_SbtAllocation       = SbtAllocation;
    Result->m_RayGenerationRegion = MakeRegion(SbtAddress, SbtLayout.RayGeneration);
    Result->m_MissRegion          = MakeRegion(SbtAddress, SbtLayout.Miss);
    Result->m_HitRegion           = MakeRegion(SbtAddress, SbtLayout.Hit);
    Result->m_CallableRegion      = MakeRegion(SbtAddress, SbtLayout.Callable);
    return Result;
}

} // namespace SoulEngine
