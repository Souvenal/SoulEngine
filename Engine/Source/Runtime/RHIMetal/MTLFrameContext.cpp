module;

#include <Metal/Metal.hpp>

module RHIMetal.FrameContext;

import Core;
import RHI;
import std;

namespace SoulEngine {

auto MetalFrameContext::CreateSlots(MTL::Device& Device, Uint32 Count)
    -> std::expected<std::vector<MetalFrameContext>, ErrorMessage> {
    std::vector<MetalFrameContext> Slots(Count);
    auto                           Desc = NS::TransferPtr(MTL4::ArgumentTableDescriptor::alloc()->init());
    Desc->setMaxBufferBindCount(30);
    Desc->setMaxTextureBindCount(128);
    Desc->setMaxSamplerStateBindCount(16);
    Desc->setInitializeBindings(true);
    auto SetDesc = NS::TransferPtr(MTL::ResidencySetDescriptor::alloc()->init());
    for (auto& Frame : Slots) {
        Frame.Allocator = NS::TransferPtr(Device.newCommandAllocator());
        Frame.Command   = NS::TransferPtr(Device.newCommandBuffer());
        Frame.Residency = NS::TransferPtr(Device.newResidencySet(SetDesc.get(), nullptr));
        for (auto* Table : {&Frame.Vertex, &Frame.Fragment, &Frame.Compute})
            *Table = NS::TransferPtr(Device.newArgumentTable(Desc.get(), nullptr));
        if (!Frame.Allocator || !Frame.Command || !Frame.Residency || !Frame.Vertex || !Frame.Fragment ||
            !Frame.Compute)
            return std::unexpected(ErrorMessage("Metal 4 frame allocation failed"));
    }
    return Slots;
}

auto MetalFrameContext::Begin() -> void {
    Residency->removeAllAllocations();
    Resources.clear();
    Samplers.clear();
    DepthStates.clear();
    ResidentTextures = 0;
    Allocator->reset();
    Feedback   = std::make_shared<std::promise<bool>>();
    Completion = Feedback->get_future().share();
    Command->beginCommandBuffer(Allocator.get());
    Command->useResidencySet(Residency.get());
}

auto MetalFrameContext::SetBytes(MTL4::ArgumentTable& Table, Uint32 Slot, const void* Data, Uint64 Size) -> bool {
    auto Buffer = NS::TransferPtr(Command->device()->newBuffer(Data, Size, MTL::ResourceStorageModeShared));
    if (!Buffer)
        return false;
    Table.setAddress(Use(Buffer.get())->gpuAddress(), Slot);
    return true;
}

auto SynchronizeMetal(MTL4::CommandEncoder& Encoder, MTL::Stages Consumers) -> void {
    const auto Producers = MTL::StageBlit | MTL::StageDispatch | MTL::StageVertex | MTL::StageFragment;
    Encoder.barrierAfterQueueStages(Producers, Consumers, MTL4::VisibilityOptionDevice);
}

} // namespace SoulEngine
