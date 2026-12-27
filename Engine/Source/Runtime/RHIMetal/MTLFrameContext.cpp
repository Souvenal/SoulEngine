module;

#include <Metal/Metal.hpp>

module RHIMetal.FrameContext;

import Core;
import RHI;
import std;

namespace SoulEngine {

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
