module;

#include <magic_enum/magic_enum_flags.hpp>

module RHIVulkan.Descriptor;

import Core;
import RHI;
import vulkan;
import std;
import TaskGraph;

import RHIVulkan.Capability;
import RHIVulkan.Context;
import RHIVulkan.Debug;
import RHIVulkan.AccelerationStructure;
import RHIVulkan.Buffer;
import RHIVulkan.Sampler;
import RHIVulkan.Semaphore;
import RHIVulkan.Swapchain;
import RHIVulkan.Texture;

namespace SoulEngine {

/// @brief Binding used for both the global bindless layout and its descriptor writes.
constexpr vk::DescriptorSetLayoutBinding BindlessTextureLayoutBinding{
    .binding        = BindlessTextureBinding,
    .descriptorType = vk::DescriptorType::eSampledImage,
    .stageFlags     = vk::ShaderStageFlagBits::eAll,
};

/// @brief Returns the bindless sampled-image capacity within the device and engine limits.
[[nodiscard]] auto GetBindlessDescriptorCount() -> Uint32 {
    // Cap the engine budget by both the per-stage and per-set sampled-image limits.
    const auto& Limits = VulkanCapability::Get().GetProperties<vk::PhysicalDeviceVulkan12Properties>();
    return (std::min)(Uint32{4096},
                      (std::min)(Limits.maxPerStageDescriptorUpdateAfterBindSampledImages,
                                 Limits.maxDescriptorSetUpdateAfterBindSampledImages));
}

auto VulkanDescriptorWriteBatch::BufferWrite::operator==(const BufferWrite& Other) const -> bool {
    return std::tie(BackingId, Info.offset, Info.range) ==
           std::tie(Other.BackingId, Other.Info.offset, Other.Info.range);
}

auto VulkanDescriptorWriteBatch::TextureWrite::operator==(const TextureWrite& Other) const -> bool {
    return std::tie(TextureId, BackBufferViewId, BaseMipLevel, MipLevelCount, Info.imageLayout) ==
           std::tie(Other.TextureId,
                    Other.BackBufferViewId,
                    Other.BaseMipLevel,
                    Other.MipLevelCount,
                    Other.Info.imageLayout);
}

auto VulkanDescriptorWriteBatch::SamplerWrite::operator==(const SamplerWrite& Other) const -> bool {
    return SamplerId == Other.SamplerId;
}

auto VulkanDescriptorWriteBatch::TlasWrite::operator==(const TlasWrite& Other) const -> bool {
    return TlasId == Other.TlasId;
}

template <typename T>
auto VulkanDescriptorWriteBatch::InsertWrite(std::vector<Write<T>>& Writes, Write<T> Record) -> void {
    const auto Position = std::ranges::lower_bound(Writes, Record.Slot(), {}, &Write<T>::Slot);
    Writes.insert(Position, std::move(Record));
}

auto VulkanDescriptorWriteBatch::HasWrite(Uint32 BindingIndex) const -> bool {
    const auto ContainsBinding = [BindingIndex]<typename T>(const std::vector<Write<T>>& Writes) {
        return std::ranges::binary_search(Writes, BindingIndex, {}, &Write<T>::BindingIndex);
    };
    return ContainsBinding(m_BufferWrites) || ContainsBinding(m_TextureWrites) || ContainsBinding(m_SamplerWrites) ||
           ContainsBinding(m_TlasWrites);
}

auto VulkanDescriptorWriteBatch::ApplyTo(const vk::raii::Device&                         Device,
                                         vk::DescriptorSet                               Set,
                                         std::span<const vk::DescriptorSetLayoutBinding> LayoutBindings) const
    -> std::expected<void, ErrorMessage> {
    const auto Count = m_BufferWrites.size() + m_TextureWrites.size() + m_SamplerWrites.size() + m_TlasWrites.size();
    if (Count == 0)
        return {};

    // Buffer and image payloads already live in the batch. Reserve stable pNext storage for TLAS writes.
    using TlasWriteChain = vk::StructureChain<vk::WriteDescriptorSet, vk::WriteDescriptorSetAccelerationStructureKHR>;
    std::vector<TlasWriteChain> TlasWrites;
    TlasWrites.reserve(m_TlasWrites.size());
    std::vector<vk::WriteDescriptorSet> Writes;
    Writes.reserve(Count);

    const auto AppendWrites =
        [&]<typename T>(const std::vector<Write<T>>& Records) -> std::expected<void, ErrorMessage> {
        for (const auto& Record : Records) {
            // The destination layout determines the type for every array element of a binding.
            const auto Binding =
                std::ranges::find(LayoutBindings, Record.BindingIndex, &vk::DescriptorSetLayoutBinding::binding);
            if (Binding == LayoutBindings.end())
                return std::unexpected(
                    ErrorMessage(Format("Descriptor binding {} is missing from the set layout", Record.BindingIndex)));
            vk::WriteDescriptorSet NativeWrite{
                .dstSet          = Set,
                .dstBinding      = Record.BindingIndex,
                .dstArrayElement = Record.ArrayIndex,
                .descriptorCount = 1,
                .descriptorType  = Binding->descriptorType,
            };

            if constexpr (std::is_same_v<T, BufferWrite>) {
                NativeWrite.pBufferInfo = &Record.Payload.Info;
            } else if constexpr (std::is_same_v<T, TlasWrite>) {
                // Build the chain once writes are in place so it can borrow the handle from its record.
                const auto& Chain = TlasWrites.emplace_back(NativeWrite,
                                                            vk::WriteDescriptorSetAccelerationStructureKHR{
                                                                .accelerationStructureCount = 1,
                                                                .pAccelerationStructures    = &Record.Payload.Handle,
                                                            });
                NativeWrite       = Chain.get<vk::WriteDescriptorSet>();
            } else {
                NativeWrite.pImageInfo = &Record.Payload.Info;
            }
            Writes.push_back(NativeWrite);
        }
        return {};
    };

    if (auto Result = AppendWrites(m_BufferWrites); !Result)
        return Result;
    if (auto Result = AppendWrites(m_TextureWrites); !Result)
        return Result;
    if (auto Result = AppendWrites(m_SamplerWrites); !Result)
        return Result;
    if (auto Result = AppendWrites(m_TlasWrites); !Result)
        return Result;
    Device.updateDescriptorSets(Writes, {});
    return {};
}

auto VulkanDescriptorWriteBatch::AppendTextureWrite(Uint32                BindingIndex,
                                                    Uint32                ArrayIndex,
                                                    const VulkanTexture&  Texture,
                                                    const RHITextureView& View) -> void {
    // A remaining-mips request selects the whole view. An explicit count selects the base mip's view.
    const bool IsWholeView = View.Range.MipLevelCount == kRHIRemainingSubresources;
    const bool IsStorage   = View.Usage == RHITextureUsage::Storage;
    const auto BackBuffer  = Texture.GetProp<BackBufferTextureProp>();
    // Record the selected range and layout alongside the resource and back-buffer view identities.
    InsertWrite(
        m_TextureWrites,
        Write<TextureWrite>{
            .BindingIndex = BindingIndex,
            .ArrayIndex   = ArrayIndex,
            .Payload =
                TextureWrite{
                    .TextureId        = Texture.GetId(),
                    .BackBufferViewId = BackBuffer ? BackBuffer->get().Swapchain.get().GetCurrentImageViewId() : 0,
                    .BaseMipLevel     = IsWholeView ? 0U : View.Range.BaseMipLevel,
                    .MipLevelCount    = IsWholeView ? kRHIRemainingSubresources : 1U,
                    .Info =
                        {
                            .imageView = IsWholeView ? Texture.GetVkImageView()
                                                     : Texture.GetVkImageView(View.Range.BaseMipLevel),
                            .imageLayout =
                                IsStorage ? vk::ImageLayout::eGeneral : vk::ImageLayout::eShaderReadOnlyOptimal,
                        },
                },
        });
}

auto VulkanDescriptorWriteBatch::AppendBufferWrite(Uint32              BindingIndex,
                                                   Uint32              ArrayIndex,
                                                   const VulkanBuffer& Buffer,
                                                   vk::DeviceSize      Offset) -> void {
    // Compare the shared ring buffer identity and the offset and range stored in the descriptor.
    InsertWrite(m_BufferWrites,
                Write<BufferWrite>{
                    .BindingIndex = BindingIndex,
                    .ArrayIndex   = ArrayIndex,
                    .Payload =
                        BufferWrite{
                            .BackingId = Buffer.GetProp<TransientBufferProp>()->get().Allocation.BufferId,
                            .Info =
                                {
                                    .buffer = Buffer.GetVkBuffer(),
                                    .offset = Offset,
                                    .range  = Buffer.GetSize(),
                                },
                        },
                });
}

auto VulkanDescriptorWriteBatch::AppendSamplerWrite(Uint32               BindingIndex,
                                                    Uint32               ArrayIndex,
                                                    const VulkanSampler& Sampler) -> void {
    InsertWrite(m_SamplerWrites,
                Write<SamplerWrite>{
                    .BindingIndex = BindingIndex,
                    .ArrayIndex   = ArrayIndex,
                    .Payload = SamplerWrite{.SamplerId = Sampler.GetId(), .Info = {.sampler = Sampler.GetVkSampler()}},
                });
}

auto VulkanDescriptorWriteBatch::AppendAccelerationStructureWrite(Uint32 BindingIndex,
                                                                  Uint32 ArrayIndex,
                                                                  const VulkanTopLevelAccelerationStructure& Tlas)
    -> void {
    InsertWrite(m_TlasWrites,
                Write<TlasWrite>{
                    .BindingIndex = BindingIndex,
                    .ArrayIndex   = ArrayIndex,
                    .Payload      = TlasWrite{.TlasId = Tlas.GetId(), .Handle = Tlas.GetAccelerationStructure()},
                });
}

auto VulkanDescriptorManager::GetBindlessDescriptorSetLayout() const -> vk::DescriptorSetLayout {
    return *m_BindlessSetLayout;
}

auto VulkanDescriptorManager::GetBindlessDescriptorSet() const -> vk::DescriptorSet {
    return *m_BindlessSet;
}

VulkanDescriptorManager::VulkanDescriptorManager(VulkanDescriptorManager&& Other) noexcept {
    *this = std::move(Other);
}

auto VulkanDescriptorManager::operator=(VulkanDescriptorManager&& Other) noexcept -> VulkanDescriptorManager& {
    if (this == std::addressof(Other))
        return *this;

    // Exchange the descriptor state while each manager keeps its own mutex.
    std::swap(m_Context, Other.m_Context);
    std::swap(m_Pool, Other.m_Pool);
    std::swap(m_BindlessSetLayout, Other.m_BindlessSetLayout);
    std::swap(m_BindlessSet, Other.m_BindlessSet);
    std::swap(m_NextBindlessTexture, Other.m_NextBindlessTexture);
    std::swap(m_BindlessTextureIndices, Other.m_BindlessTextureIndices);
    std::swap(m_BindlessPendingIds, Other.m_BindlessPendingIds);
    std::swap(m_BindlessTextures, Other.m_BindlessTextures);
    std::swap(m_SetPool, Other.m_SetPool);
    return *this;
}

auto VulkanDescriptorManager::Create(const VulkanResourceContext& Context)
    -> std::expected<VulkanDescriptorManager, ErrorMessage> {
    // Verify descriptor indexing features are supported
    const auto& V12 = VulkanCapability::Get().GetFeatures<vk::PhysicalDeviceVulkan12Features>();
    if (!V12.descriptorIndexing || !V12.descriptorBindingPartiallyBound || !V12.runtimeDescriptorArray ||
        !V12.descriptorBindingSampledImageUpdateAfterBind)
        return std::unexpected(ErrorMessage(
            "VulkanDescriptorManager: required Vulkan 1.2 descriptor indexing features not supported by device"));

    auto& Device     = Context.GetDevice();
    auto& DebugUtils = Context.GetDebugUtils();

    // Reserve pool capacity for ordinary pass sets, persistent sampled-image sets, and ImGui.
    constexpr Uint32 ScratchDescriptorCount          = 4096;
    constexpr Uint32 ImGuiDescriptorCount            = 4096;
    constexpr Uint32 SharedDescriptorCount           = ScratchDescriptorCount + ImGuiDescriptorCount;
    constexpr Uint32 PersistentSampledImageSetBudget = 4;
    constexpr Uint32 SampledImageDescriptorCount =
        ScratchDescriptorCount * (PersistentSampledImageSetBudget + 1) + ImGuiDescriptorCount;
    std::vector<vk::DescriptorPoolSize> PoolSizes{
        vk::DescriptorPoolSize{vk::DescriptorType::eSampler, SharedDescriptorCount},
        vk::DescriptorPoolSize{vk::DescriptorType::eCombinedImageSampler, ImGuiDescriptorCount},
        vk::DescriptorPoolSize{vk::DescriptorType::eSampledImage, SampledImageDescriptorCount},
        vk::DescriptorPoolSize{vk::DescriptorType::eStorageImage, SharedDescriptorCount},
        vk::DescriptorPoolSize{vk::DescriptorType::eUniformTexelBuffer, ImGuiDescriptorCount},
        vk::DescriptorPoolSize{vk::DescriptorType::eStorageTexelBuffer, ImGuiDescriptorCount},
        vk::DescriptorPoolSize{vk::DescriptorType::eUniformBuffer, SharedDescriptorCount},
        vk::DescriptorPoolSize{vk::DescriptorType::eStorageBuffer, SharedDescriptorCount},
        vk::DescriptorPoolSize{vk::DescriptorType::eUniformBufferDynamic, SharedDescriptorCount},
        vk::DescriptorPoolSize{vk::DescriptorType::eStorageBufferDynamic, ImGuiDescriptorCount},
        vk::DescriptorPoolSize{vk::DescriptorType::eInputAttachment, ImGuiDescriptorCount},
    };
    if (VulkanCapability::Get().IsRayTracingAvailable())
        PoolSizes.emplace_back(vk::DescriptorType::eAccelerationStructureKHR, ScratchDescriptorCount);
    Uint32                       MaxSets = SharedDescriptorCount + 2;
    vk::DescriptorPoolCreateInfo PoolCI{
        // eFreeDescriptorSet is required because allocated sets are vk::raii::DescriptorSet, whose
        // destructors call vkFreeDescriptorSets.
        .flags =
            vk::DescriptorPoolCreateFlagBits::eUpdateAfterBind | vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet,
        .maxSets       = MaxSets,
        .poolSizeCount = static_cast<Uint32>(PoolSizes.size()),
        .pPoolSizes    = PoolSizes.data(),
    };
    auto PoolRes = Device.createDescriptorPool(PoolCI);
    if (PoolRes.result != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage("VulkanDescriptorManager: failed to create descriptor pool"));
    DebugUtils.SetObjectName(*PoolRes.value, "Internal/DescriptorPool/Global");

    // Define the global sampled-image array and enable updates after binding.
    // Its fixed capacity lets the device keep one shared set as textures occupy new slots.
    auto BindlessBinding            = BindlessTextureLayoutBinding;
    BindlessBinding.descriptorCount = GetBindlessDescriptorCount();
    auto BindlessFlags =
        vk::DescriptorBindingFlagBits::ePartiallyBound | vk::DescriptorBindingFlagBits::eUpdateAfterBind;
    if (V12.descriptorBindingUpdateUnusedWhilePending)
        BindlessFlags |= vk::DescriptorBindingFlagBits::eUpdateUnusedWhilePending;
    vk::DescriptorSetLayoutBindingFlagsCreateInfo FlagsInfo{
        .bindingCount  = 1,
        .pBindingFlags = &BindlessFlags,
    };
    vk::StructureChain<vk::DescriptorSetLayoutCreateInfo, vk::DescriptorSetLayoutBindingFlagsCreateInfo> LayoutChain{
        vk::DescriptorSetLayoutCreateInfo{
            .flags        = vk::DescriptorSetLayoutCreateFlagBits::eUpdateAfterBindPool,
            .bindingCount = 1,
            .pBindings    = &BindlessBinding,
        },
        FlagsInfo,
    };
    auto BindlessLayout = Device.createDescriptorSetLayout(LayoutChain.get<vk::DescriptorSetLayoutCreateInfo>());
    if (BindlessLayout.result != vk::Result::eSuccess)
        return std::unexpected(
            ErrorMessage("VulkanDescriptorManager: failed to create bindless descriptor set layout"));
    DebugUtils.SetObjectName(*BindlessLayout.value, "Internal/DescriptorSetLayout/Bindless");
    // Keep the pool and layout in the factory result so failures release them before publishing the manager.
    VulkanDescriptorManager Result;
    Result.m_Context           = &Context;
    Result.m_Pool              = std::move(PoolRes.value);
    Result.m_BindlessSetLayout = std::move(BindlessLayout.value);
    return Result.AllocateDescriptorSet(*Result.m_BindlessSetLayout, "Internal/DescriptorSet/Bindless")
        .transform([&Result](vk::raii::DescriptorSet&& BindlessSet) {
            Result.m_BindlessSet = std::move(BindlessSet);
            return std::move(Result);
        });
}

auto VulkanDescriptorManager::GetDescriptorPool() const -> vk::DescriptorPool {
    return *m_Pool;
}

auto VulkanDescriptorManager::Shutdown() -> void {
    // Release descriptor allocations before the pool, while the resource context still owns the device.
    m_SetPool.clear();
    m_BindlessTextureIndices.clear();
    m_BindlessPendingIds.clear();
    m_BindlessTextures.clear();
    m_BindlessSet         = nullptr;
    m_BindlessSetLayout   = nullptr;
    m_Pool                = nullptr;
    m_Context             = nullptr;
    m_NextBindlessTexture = 1;
}

auto VulkanDescriptorManager::RegisterBindlessTextures(std::span<const RHIRef<RHITexture>> Textures)
    -> std::expected<void, ErrorMessage> {
    if (Textures.empty())
        return {};
    // Keep the texture refs alive after the caller's span expires.
    std::vector<RHIRef<RHITexture>> Snapshot{Textures.begin(), Textures.end()};
    auto                            EnqueueResult =
        TaskGraph::Get().EnqueueFrameTask(ThreadQueue::RHI, [this, Textures = std::move(Snapshot)]() mutable {
            RegisterBindlessTexturesOnRhiThread(Textures);
        });
    if (!EnqueueResult)
        return std::unexpected(EnqueueResult.error().Append("Bindless texture registration task enqueue failed"));
    return {};
}

auto VulkanDescriptorManager::FindBindlessTextureIndex(const RHIRef<RHITexture>& Texture) const
    -> std::optional<Uint32> {
    if (!Texture)
        return std::nullopt;
    std::scoped_lock Lock(m_BindlessMutex);
    if (const auto It = m_BindlessTextureIndices.find(Texture->GetId()); It != m_BindlessTextureIndices.end())
        return It->second;
    return std::nullopt;
}

auto VulkanDescriptorManager::RegisterBindlessTexturesOnRhiThread(std::span<const RHIRef<RHITexture>> Textures)
    -> void {
    VulkanDescriptorWriteBatch             Batch     = {};
    std::vector<std::pair<Uint64, Uint32>> Published = {};

    // Reserve one index per eligible texture and build the writes while holding the index lock.
    {
        std::scoped_lock Lock(m_BindlessMutex);
        for (const auto& Texture : Textures) {
            auto* Payload = Texture.TryGet();
            if (!Payload || !magic_enum::enum_flags_test(Payload->GetUsage(), RHITextureUsage::Sampled))
                continue;
            const Uint64 Id = Payload->GetId();
            if (m_BindlessTextureIndices.contains(Id) || m_BindlessPendingIds.contains(Id))
                continue;
            if (m_NextBindlessTexture >= GetBindlessDescriptorCount()) {
                LogError("VulkanDescriptorManager: bindless texture capacity exhausted");
                continue;
            }
            const Uint32 Index = m_NextBindlessTexture++;
            m_BindlessPendingIds.insert(Id);
            RHITextureView View{.Texture = Texture, .Usage = RHITextureUsage::Sampled};
            Batch.AppendTextureWrite(BindlessTextureBinding, Index, static_cast<const VulkanTexture&>(*Payload), View);
            m_BindlessTextures.emplace(Id, Texture);
            Published.emplace_back(Id, Index);
        }
    }

    // Apply the writes outside the lock so Render can keep looking up existing indices.
    if (auto Updated = Batch.ApplyTo(
            m_Context->GetDevice(), GetBindlessDescriptorSet(), std::span{&BindlessTextureLayoutBinding, 1});
        !Updated) {
        LogError("Bindless descriptor update failed: {}", Updated.error().ToString());
        return;
    }

    // Make new indices visible only after their descriptors have been written.
    {
        std::scoped_lock Lock(m_BindlessMutex);
        for (const auto& [Id, Index] : Published) {
            m_BindlessTextureIndices.emplace(Id, Index);
            m_BindlessPendingIds.erase(Id);
        }
    }
}

auto VulkanDescriptorManager::AllocateDescriptorSet(vk::DescriptorSetLayout Layout, StringView Name)
    -> std::expected<vk::raii::DescriptorSet, ErrorMessage> {
    // Device initialization allocates the bindless set. The RHI thread allocates and frees sets at runtime.
    // All instances of a layout have the same capacity, so one pool bucket serves every write batch.
    vk::DescriptorSetAllocateInfo AllocateInfo{
        .descriptorPool     = *m_Pool,
        .descriptorSetCount = 1,
        .pSetLayouts        = &Layout,
    };
    auto Result = m_Context->GetDevice().allocateDescriptorSets(AllocateInfo);
    if (Result.result != vk::Result::eSuccess || Result.value.size() != 1)
        return std::unexpected(ErrorMessage(Format("Failed to allocate descriptor set '{}'", Name)));

    auto& Set = Result.value.front();
    m_Context->GetDebugUtils().SetObjectName(*Set, Name);
    return std::move(Set);
}

auto VulkanDescriptorManager::AcquireDescriptorSet(const VulkanDescriptorSetLayout& Layout,
                                                   VulkanDescriptorWriteBatch&      Batch)
    -> std::expected<vk::DescriptorSet, ErrorMessage> {
    // A single device query lets all candidates in the bucket use the same completion value.
    auto&        Timeline       = m_Context->GetTimeline();
    const Uint64 CompletedValue = Timeline.GetDeviceValue();
    auto&        Bucket         = m_SetPool[Layout.Id];
    PoolEntry*   Available      = nullptr;
    // Keep the first idle set as a fallback while looking for an exact content match.
    for (auto& Entry : Bucket.Entries) {
        if (Entry.LastUseTimelineValue > CompletedValue)
            continue;
        if (Batch == Entry.LastWrites) {
            Entry.LastUseTimelineValue = Timeline.IncreaseHostValue();
            Entry.IdleTicks            = 0;
            return *Entry.Set;
        }
        if (!Available)
            Available = &Entry;
    }

    // With no exact match, update a compatible idle set or allocate a new one.
    if (!Available) {
        const auto Name      = Format("{}/Instance{}", Layout.DebugNamePrefix, Bucket.AllocateInstanceIndex());
        auto       Allocated = AllocateDescriptorSet(*Layout.Handle, Name);
        if (!Allocated)
            return std::unexpected(Allocated.error());
        Available = &Bucket.Entries.emplace_back(PoolEntry{.Set = std::move(*Allocated)});
    }

    // Update the requested slots. Shader accesses to partially bound arrays use the slots in this batch.
    if (auto Updated = Batch.ApplyTo(m_Context->GetDevice(), *Available->Set, Layout.NativeBindings); !Updated)
        return std::unexpected(std::move(Updated.error()));
    Available->LastWrites           = std::move(Batch);
    Available->LastUseTimelineValue = Timeline.IncreaseHostValue();
    Available->IdleTicks            = 0;
    return *Available->Set;
}

auto VulkanDescriptorManager::Tick() -> void {
    const Uint64 CompletedValue = m_Context->GetTimeline().GetDeviceValue();
    // Count idle ticks only after the submission that used the set has completed.
    for (auto It = m_SetPool.begin(); It != m_SetPool.end();) {
        auto& Entries = It->second.Entries;
        std::erase_if(Entries, [CompletedValue](PoolEntry& Entry) -> bool {
            return Entry.LastUseTimelineValue <= CompletedValue && ++Entry.IdleTicks >= s_IdleLifetimeTicks;
        });
        // An empty bucket releases its numbering along with its last completed set.
        if (Entries.empty())
            It = m_SetPool.erase(It);
        else
            ++It;
    }
}

} // namespace SoulEngine
