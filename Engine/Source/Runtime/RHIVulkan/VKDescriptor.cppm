module;

#include <magic_enum/magic_enum_flags.hpp>

export module RHIVulkan.Descriptor;

import Core;
import RHI;
import vulkan;
import std;
import TaskGraph;

import RHIVulkan.Capability;
import RHIVulkan.Context;
import RHIVulkan.AccelerationStructure;
import RHIVulkan.Buffer;
import RHIVulkan.Sampler;
import RHIVulkan.Texture;
import RHIVulkan.Types;

namespace SoulEngine {

inline constexpr Uint32 BindlessTextureBinding = 2;

/// @brief Owns one Vulkan set layout and its native binding declarations.
export struct VulkanDescriptorSetLayout {
    vk::raii::DescriptorSetLayout               Handle         = nullptr;
    /// @brief Identifies a layout instance in the descriptor set pool.
    ///
    /// Pooled sets can outlive the owning pipeline. A fresh ID keeps a recycled Vulkan handle from
    /// selecting a bucket that belongs to an earlier layout instance.
    VulkanObjectId                              Id             = 0;
    std::vector<vk::DescriptorSetLayoutBinding> NativeBindings = {};
    String DebugNamePrefix = {}; ///< Pipeline name and shader set index shared by all allocated instances.
};

// Descriptor write construction Descriptor writes are a binding-layer concern: resources expose native
// accessors, and these helpers compose each write from the bound view (role, range, direction) plus the
// slot's reflected (type, access) descriptor kind.

/// @brief Collects typed writes for one set on the RHI thread and materializes Vulkan writes on demand.
export class VulkanDescriptorWriteBatch {
    struct BufferWrite {
        VulkanObjectId           BackingId = 0; ///< Identity of the native ring buffer shared by its slices.
        vk::DescriptorBufferInfo Info      = {};

        /// @brief Compares the backing allocation and descriptor byte range.
        auto operator==(const BufferWrite& Other) const -> bool;
    };

    struct TextureWrite {
        Uint64                  TextureId        = 0; ///< RHI identity of the texture that owns or selects the view.
        VulkanObjectId          BackBufferViewId = 0; ///< Native view identity for a rotating back buffer.
        Uint32                  BaseMipLevel     = 0;
        Uint32                  MipLevelCount    = 0;
        vk::DescriptorImageInfo Info             = {};

        /// @brief Compares the texture identity, selected view and image layout.
        auto operator==(const TextureWrite& Other) const -> bool;
    };

    struct SamplerWrite {
        Uint64                  SamplerId = 0;
        vk::DescriptorImageInfo Info      = {};

        /// @brief Compares the sampler identity.
        auto operator==(const SamplerWrite& Other) const -> bool;
    };

    struct TlasWrite {
        Uint64                       TlasId = 0;
        vk::AccelerationStructureKHR Handle = nullptr;

        /// @brief Compares the acceleration structure identity.
        auto operator==(const TlasWrite& Other) const -> bool;
    };

    template <typename T>
    struct Write {
        Uint32 BindingIndex = 0; ///< Binding number declared by the descriptor set layout.
        Uint32 ArrayIndex   = 0; ///< Element within the binding's descriptor array.
        T      Payload;

        /// @brief Returns the slot used to order writes and check coverage.
        [[nodiscard]] auto Slot() const -> std::pair<Uint32, Uint32> {
            return {BindingIndex, ArrayIndex};
        }

        /// @brief Compares the slot and resource contents for writes to the same set layout.
        auto operator==(const Write&) const -> bool = default;
    };

  public:
    /// @brief Compares ordered slots and resource contents for two batches using the same set layout.
    auto operator==(const VulkanDescriptorWriteBatch&) const -> bool = default;

    /// @brief Queues a texture view write and records the view identity and layout for reuse checks.
    auto
    AppendTextureWrite(Uint32 BindingIndex, Uint32 ArrayIndex, const VulkanTexture& Texture, const RHITextureView& View)
        -> void;

    /// @brief Queues a buffer write at the supplied descriptor offset and records the backing range.
    auto AppendBufferWrite(Uint32 BindingIndex, Uint32 ArrayIndex, const VulkanBuffer& Buffer, vk::DeviceSize Offset)
        -> void;

    /// @brief Queues a sampler write and records the sampler identity for reuse checks.
    auto AppendSamplerWrite(Uint32 BindingIndex, Uint32 ArrayIndex, const VulkanSampler& Sampler) -> void;

    /// @brief Queues a TLAS write and records the TLAS identity for reuse checks.
    auto AppendAccelerationStructureWrite(Uint32                                     BindingIndex,
                                          Uint32                                     ArrayIndex,
                                          const VulkanTopLevelAccelerationStructure& Tlas) -> void;

    /// @brief Reports whether the batch contains any write for the binding.
    [[nodiscard]] auto HasWrite(Uint32 BindingIndex) const -> bool;

    /// @brief Resolves write types from the destination layout and submits the Vulkan writes together.
    ///
    /// Buffer and image payloads borrow stable addresses from the batch during the update.
    [[nodiscard]] auto ApplyTo(const vk::raii::Device&                         Device,
                               vk::DescriptorSet                               Set,
                               std::span<const vk::DescriptorSetLayoutBinding> LayoutBindings) const
        -> std::expected<void, ErrorMessage>;

  private:
    /// @brief Inserts a write in binding and array index order.
    template <typename T>
    static auto InsertWrite(std::vector<Write<T>>& Writes, Write<T> Record) -> void;

    std::vector<Write<BufferWrite>>  m_BufferWrites  = {};
    std::vector<Write<TextureWrite>> m_TextureWrites = {};
    std::vector<Write<SamplerWrite>> m_SamplerWrites = {};
    std::vector<Write<TlasWrite>>    m_TlasWrites    = {};
};

/// @brief Global descriptor pool, persistent descriptor set allocation, and descriptor write primitives.
///
/// Descriptor set layouts and pipeline layouts are created from shader reflection by VulkanPipelineLayout.
export class VulkanDescriptorManager {
  public:
    /// @brief Constructs an empty manager for device initialization.
    VulkanDescriptorManager() = default;

    /// @brief Returns the layout shared by pipelines that use the global bindless texture set.
    [[nodiscard]] auto GetBindlessDescriptorSetLayout() const -> vk::DescriptorSetLayout;

    /// @brief Returns the global bindless texture set, or a null handle before allocation.
    [[nodiscard]] auto GetBindlessDescriptorSet() const -> vk::DescriptorSet;

    VulkanDescriptorManager(const VulkanDescriptorManager&)                    = delete;
    auto operator=(const VulkanDescriptorManager&) -> VulkanDescriptorManager& = delete;

    /// @brief Moves descriptor ownership before the manager is published to the Render and RHI threads.
    VulkanDescriptorManager(VulkanDescriptorManager&& Other) noexcept;

    /// @brief Exchanges descriptor state during device initialization.
    auto operator=(VulkanDescriptorManager&& Other) noexcept -> VulkanDescriptorManager&;

    /// @brief Creates the descriptor pool and shared bindless set.
    ///
    /// Context owns the device, debug utilities, and graphics timeline and stays alive through Shutdown.
    [[nodiscard]] static auto Create(const VulkanResourceContext& Context)
        -> std::expected<VulkanDescriptorManager, ErrorMessage>;

    /// @brief Releases the descriptor sets and pool before the resource context is destroyed.
    auto Shutdown() -> void;

    /// @brief Returns the native pool handle used for external descriptor allocations.
    [[nodiscard]] auto GetDescriptorPool() const -> vk::DescriptorPool;

  public:
    /// @brief Queues texture registration for the RHI thread and retains the textures until it runs.
    [[nodiscard]] auto RegisterBindlessTextures(std::span<const RHIRef<RHITexture>> Textures)
        -> std::expected<void, ErrorMessage>;

    /// @brief Returns a texture's published bindless index, or an empty result while it is unavailable.
    [[nodiscard]] auto FindBindlessTextureIndex(const RHIRef<RHITexture>& Texture) const -> std::optional<Uint32>;

  private:
    /// @brief Writes descriptors for eligible textures, then publishes their indices on the RHI thread.
    auto RegisterBindlessTexturesOnRhiThread(std::span<const RHIRef<RHITexture>> Textures) -> void;

    /// @brief Allocates and names one descriptor set at its layout's full capacity.
    [[nodiscard]] auto AllocateDescriptorSet(vk::DescriptorSetLayout Layout, StringView Name)
        -> std::expected<vk::raii::DescriptorSet, ErrorMessage>;

  public:
    /// @brief Acquires a descriptor set on the RHI thread, preferring an exact binding-content match.
    ///
    /// The object pool groups sets by layout ID. Each set remembers its last written bindings so an exact
    /// match can skip the descriptor update. With a cache miss, an idle set is updated with the new batch.
    /// Shader accesses to partially bound arrays use only the slots supplied by that batch.
    ///
    /// Reads the completed device value once per call. A set becomes available when that value reaches its
    /// last-use value. Successful borrows reserve a new value that the next frame submission covers.
    ///
    /// @param Layout Set layout that keys the pool bucket and supplies the native allocation and write types.
    /// @param Batch Typed writes for this set, moved into the pool when the set is updated.
    ///
    /// @pre The manager is initialized and Batch matches the destination layout.
    [[nodiscard]] auto AcquireDescriptorSet(const VulkanDescriptorSetLayout& Layout, VulkanDescriptorWriteBatch& Batch)
        -> std::expected<vk::DescriptorSet, ErrorMessage>;

    /// @brief Reads device completion, ages completed sets, and evicts long-idle sets on the RHI thread.
    auto Tick() -> void;

  private:
    const VulkanResourceContext* m_Context = nullptr; ///< Borrowed from Create through Shutdown.

    struct PoolEntry {
        vk::raii::DescriptorSet    Set                  = nullptr;
        /// @brief Stores the most recent batch in slot order for comparison.
        VulkanDescriptorWriteBatch LastWrites           = {};
        Uint64                     LastUseTimelineValue = 0; ///< Timeline value reserved by the last borrow.
        Uint64                     IdleTicks            = 0; ///< Ticks spent available since the last borrow.
    };

    /// @brief Holds the sets and allocation numbering for one layout on the RHI thread.
    struct PoolBucket {
        std::vector<PoolEntry> Entries = {};

        /// @brief Reserves a debug instance index for a new set in this bucket.
        [[nodiscard]] auto AllocateInstanceIndex() -> Uint64 {
            return NextInstanceIndex++;
        }

      private:
        Uint64 NextInstanceIndex = 0; ///< Increases for the lifetime of this bucket.
    };

    // Declare the pool before its sets so the sets release their allocations first.
    vk::raii::DescriptorPool                       m_Pool                   = nullptr;
    vk::raii::DescriptorSetLayout                  m_BindlessSetLayout      = nullptr;
    vk::raii::DescriptorSet                        m_BindlessSet            = nullptr;
    /// @brief Protects bindless index lookups on the Render thread and index publication on the RHI thread.
    mutable std::mutex                             m_BindlessMutex          = {};
    Uint32                                         m_NextBindlessTexture    = 1;
    std::unordered_map<Uint64, Uint32>             m_BindlessTextureIndices = {};
    std::unordered_set<Uint64>                     m_BindlessPendingIds     = {};
    std::unordered_map<Uint64, RHIRef<RHITexture>> m_BindlessTextures       = {};
    /// @brief Pools ordinary descriptor sets by descriptor set layout instance ID on the RHI thread.
    std::unordered_map<VulkanObjectId, PoolBucket> m_SetPool                = {};
    static constexpr Uint64                        s_IdleLifetimeTicks      = 10;
};

} // namespace SoulEngine
