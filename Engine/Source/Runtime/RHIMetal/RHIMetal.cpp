module;

#include <Metal/Metal.hpp>

module RHIMetal;

import Core;
import RHI;
import WindowSystem;
import std;

namespace SoulEngine {

/// @brief Keep metal-cpp ownership private and release the queue before its device.
struct MetalRenderDevice::NativeState {
    NS::SharedPtr<MTL::Device>       Device;
    NS::SharedPtr<MTL::CommandQueue> Queue;
};

MetalRenderDevice::MetalRenderDevice()  = default;
MetalRenderDevice::~MetalRenderDevice() = default;

auto MetalRenderDevice::Initialize(IWindowSystem*) -> std::expected<void, ErrorMessage> {
    if (m_State)
        return std::unexpected(ErrorMessage("Metal device is already initialized"));

    // Publish both objects together so a failed attempt leaves the device ready to retry.
    auto Pool   = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto Device = NS::TransferPtr(MTL::CreateSystemDefaultDevice());
    if (!Device)
        return std::unexpected(ErrorMessage("Metal could not acquire the default device"));
    auto Queue = NS::TransferPtr(Device->newCommandQueue());
    if (!Queue)
        return std::unexpected(ErrorMessage("Metal could not create a command queue"));

    m_State = std::make_unique<NativeState>(NativeState{.Device = std::move(Device), .Queue = std::move(Queue)});
    return {};
}

auto MetalRenderDevice::GetBackendType() const -> RHIBackendType {
    return RHIBackendType::Metal;
}

auto MetalRenderDevice::GetCommandQueue() const -> MTL::CommandQueue* {
    return m_State ? m_State->Queue.get() : nullptr;
}

auto MetalRenderDevice::WaitIdle() -> std::expected<void, ErrorMessage> {
    if (!m_State)
        return std::unexpected(ErrorMessage("Metal device is inactive"));

    // An empty command buffer completes after previously submitted work on this queue.
    auto  Pool    = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto* Command = m_State->Queue->commandBuffer();
    if (!Command)
        return std::unexpected(ErrorMessage("Metal could not allocate a command buffer for WaitIdle"));
    Command->commit();
    Command->waitUntilCompleted();
    if (Command->status() != MTL::CommandBufferStatusCompleted)
        return std::unexpected(ErrorMessage("Metal failed to complete the WaitIdle command buffer"));
    return {};
}

auto MetalRenderDevice::Shutdown() -> std::expected<void, ErrorMessage> {
    if (!m_State)
        return {};

    auto Result = WaitIdle();
    m_State.reset();
    return Result;
}

} // namespace SoulEngine
