module;

#include <Metal/Metal.hpp>

export module RHIMetal.FrameContext;

import Core;
import RHI;
import std;

namespace SoulEngine {

/// @brief RHI reuses each slot after receiving feedback for its previous submission.
export struct MetalFrameContext {
    NS::SharedPtr<MTL4::CommandAllocator>              Allocator;
    NS::SharedPtr<MTL4::CommandBuffer>                 Command;
    NS::SharedPtr<MTL::ResidencySet>                   Residency;
    NS::SharedPtr<MTL4::ArgumentTable>                 Vertex, Fragment, Compute;
    std::vector<NS::SharedPtr<MTL::Allocation>>        Resources;
    std::vector<NS::SharedPtr<MTL::SamplerState>>      Samplers;
    std::vector<NS::SharedPtr<MTL::DepthStencilState>> DepthStates;
    Uint64                                             ResidentTextures = 0;
    SPtr<std::promise<bool>>                           Feedback;
    std::shared_future<bool>                           Completion;

    /// @brief Allocate one independent set of command resources per in-flight slot.
    [[nodiscard]] static auto CreateSlots(MTL::Device& Device, Uint32 Count)
        -> std::expected<std::vector<MetalFrameContext>, ErrorMessage>;

    /// @brief Recycle the completed slot and start a new command buffer on RHI.
    auto Begin() -> void;

    /// @brief Keep GPU addresses valid until submission completes.
    template <typename T>
    auto Use(T* Resource) -> T* {
        Residency->addAllocation(Resource);
        Resources.emplace_back(NS::RetainPtr(Resource));
        return Resource;
    }

    /// @brief Snapshot inline constants into GPU-addressable storage.
    [[nodiscard]] auto SetBytes(MTL4::ArgumentTable& Table, Uint32 Slot, const void* Data, Uint64 Size) -> bool;
};

/// @brief Order consumers against previous work on the same queue, including earlier frames.
export auto SynchronizeMetal(MTL4::CommandEncoder& Encoder, MTL::Stages Consumers) -> void;

} // namespace SoulEngine
