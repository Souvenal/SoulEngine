module;

#undef NS_PRIVATE_IMPLEMENTATION
#undef MTL_PRIVATE_IMPLEMENTATION
#include <Metal/Metal.hpp>
#include <spirv_cross/spirv_cross_c.h>

module RHIMetal:Bindings;

import Core;
import Shader;
import RHI;
import std;
import :Shader;
import :Resources;

namespace SoulEngine {

/// @brief Hold device-wide descriptor indices and immutable GPU snapshots across frame submissions.
struct MetalTextureHeap {
    std::mutex                         Mutex;
    std::unordered_map<Uint64, Uint32> Indices;
    std::vector<RHIRef<RHITexture>>    Images;
    NS::SharedPtr<MTL::Buffer>         Table;

    /// @brief Append new sampled textures on RHI and invalidate the cached table on growth.
    auto Register(std::span<const RHIRef<RHITexture>> Textures) -> void {
        std::scoped_lock Lock(Mutex);
        for (const auto& Texture : Textures) {
            if (Indices.emplace(Texture->GetId(), Images.size() + 1).second) {
                Images.push_back(Texture);
                Table.reset();
            }
        }
    }

    /// @brief Slot zero is the null handle. Committed commands retain earlier table versions.
    [[nodiscard]] auto Prepare(MTL::Device& Device) -> std::expected<void, ErrorMessage> {
        if (Table)
            return {};
        std::vector<MTL::ResourceID> Ids(1);
        for (const auto& Image : Images)
            Ids.push_back(static_cast<MetalTexture&>(*Image).GetTexture()->gpuResourceID());
        Table = NS::TransferPtr(
            Device.newBuffer(Ids.data(), Ids.size() * sizeof(MTL::ResourceID), MTL::ResourceStorageModeShared));
        if (!Table)
            return std::unexpected(ErrorMessage("Failed to allocate Metal texture heap"));
        return {};
    }
};

/// @brief Apply the SPIRV-Cross slot mapping for a single stage, ignoring paths used only by other stages.
template <SpvExecutionModel Model, typename T>
[[nodiscard]] auto
BindMetalStage(T& Encoder, const MetalStage& Stage, const RHIShaderBindings& Bindings, MetalTextureHeap& Heap)
    -> std::expected<void, ErrorMessage> {
    const auto BindBuffer = [&](MTL::Buffer* Buffer, Uint64 Offset, Uint32 Slot) -> void {
        if constexpr (Model == SpvExecutionModelVertex)
            Encoder.setVertexBuffer(Buffer, Offset, Slot);
        else if constexpr (Model == SpvExecutionModelFragment)
            Encoder.setFragmentBuffer(Buffer, Offset, Slot);
        else
            Encoder.setBuffer(Buffer, Offset, Slot);
    };
    for (const auto& Resource : Bindings.GetBuffers()) {
        const auto It = Stage.Slots.find(Resource.ParameterPath);
        if (It == Stage.Slots.end())
            continue;
        const auto& View = Resource.View;
        if ((It->second.Type != ShaderResourceType::ConstantBuffer &&
             It->second.Type != ShaderResourceType::StorageBuffer) ||
            Resource.ArrayIndex >= It->second.Count || !View.Buffer || View.Offset >= View.Buffer->GetSize())
            return std::unexpected(ErrorMessage(Format("Invalid Metal buffer '{}'", Resource.ParameterPath)));
        BindBuffer(
            static_cast<MetalBuffer&>(*View.Buffer).GetBuffer(), View.Offset, It->second.First + Resource.ArrayIndex);
    }
    for (const auto& Resource : Bindings.GetTextures()) {
        const auto It = Stage.Slots.find(Resource.ParameterPath);
        if (It == Stage.Slots.end())
            continue;
        if (It->second.Type != ShaderResourceType::Texture || Resource.ArrayIndex >= It->second.Count ||
            !Resource.View.Texture)
            return std::unexpected(ErrorMessage(Format("Invalid Metal texture '{}'", Resource.ParameterPath)));
        auto*      Texture = static_cast<MetalTexture&>(*Resource.View.Texture).GetTexture();
        const auto Slot    = It->second.First + Resource.ArrayIndex;
        if constexpr (Model == SpvExecutionModelVertex)
            Encoder.setVertexTexture(Texture, Slot);
        else if constexpr (Model == SpvExecutionModelFragment)
            Encoder.setFragmentTexture(Texture, Slot);
        else
            Encoder.setTexture(Texture, Slot);
    }
    for (const auto& Resource : Bindings.GetSamplers()) {
        const auto It = Stage.Slots.find(Resource.ParameterPath);
        if (It == Stage.Slots.end())
            continue;
        if (It->second.Type != ShaderResourceType::Sampler || Resource.ArrayIndex >= It->second.Count ||
            !Resource.View.Sampler)
            return std::unexpected(ErrorMessage(Format("Invalid Metal sampler '{}'", Resource.ParameterPath)));
        auto*      Sampler = static_cast<MetalSampler&>(*Resource.View.Sampler).GetSampler();
        const auto Slot    = It->second.First + Resource.ArrayIndex;
        if constexpr (Model == SpvExecutionModelVertex)
            Encoder.setVertexSamplerState(Sampler, Slot);
        else if constexpr (Model == SpvExecutionModelFragment)
            Encoder.setFragmentSamplerState(Sampler, Slot);
        else
            Encoder.setSamplerState(Sampler, Slot);
    }
    if (Stage.IsBindless) {
        if (auto R = Heap.Prepare(*Encoder.device()); !R)
            return R;
        BindBuffer(Heap.Table.get(), 0, MetalHeapSlot);
        for (const auto& Image : Heap.Images)
            Encoder.useResource(static_cast<MetalTexture&>(*Image).GetTexture(), MTL::ResourceUsageRead);
    }
    if (!Stage.Push.empty()) {
        std::vector<std::byte> Data;
        for (const auto& Field : Stage.Push) {
            const auto Values = Bindings.GetPushConstants();
            const auto It =
                std::ranges::find(Values, Field.ParameterPath, &RHIShaderBindings::PushConstant::ParameterPath);
            if (It == Values.end() || It->Data.size() != Field.Size || Uint64(Field.Offset) + Field.Size > 4096)
                return std::unexpected(ErrorMessage(Format("Invalid Metal push constant '{}'", Field.ParameterPath)));
            Data.resize(std::max<std::size_t>(Data.size(), Field.Offset + Field.Size));
            std::memcpy(Data.data() + Field.Offset, It->Data.data(), Field.Size);
        }
        if constexpr (Model == SpvExecutionModelVertex)
            Encoder.setVertexBytes(Data.data(), Data.size(), MetalPushSlot);
        else if constexpr (Model == SpvExecutionModelFragment)
            Encoder.setFragmentBytes(Data.data(), Data.size(), MetalPushSlot);
        else
            Encoder.setBytes(Data.data(), Data.size(), MetalPushSlot);
    }
    return {};
}

} // namespace SoulEngine
