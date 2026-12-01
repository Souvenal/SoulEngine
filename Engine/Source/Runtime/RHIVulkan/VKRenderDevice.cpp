module;

// For VMA loading procedure, see:
// https://gpuopen-librariesandsdks.github.io/VulkanMemoryAllocator/html/quick_start.html Because we use
// `DynamicLoader` from vulkan headers, we define: dynamically fetching pointers using `vkGetInstanceProcAddr`
// and `vkGetDeviceProcAddr`
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>
#include <imgui_threaded_rendering.h>
#include <vk_mem_alloc.h>

// magic_enum::enum_flags_test is not exported by the v0.9.8 module.
#include <magic_enum/magic_enum_flags.hpp>

module RHIVulkan.RenderDevice;

import RHI; // RHIPassGraph and RHI command types.
import TaskGraph;
import vulkan;
import std;

import RHIVulkan.Swapchain;
import RHIVulkan.SurfaceProvider;
import RHIVulkan.Command;
import RHIVulkan.Types;
import RHIVulkan.Semaphore;
import RHIVulkan.Buffer;
import RHIVulkan.Readback;
import RHIVulkan.Staging;
import RHIVulkan.FrameContext;
import RHIVulkan.Capability;
import RHIVulkan.Descriptor;
import RHIVulkan.Pipeline;
import RHIVulkan.AccelerationStructure;
import RHIVulkan.Sampler;
import RHIVulkan.Texture;
import RHIVulkan.Context;
import RHIVulkan.Debug;
import RHIVulkan.Profiling;
import Core;
import magic_enum;
import WindowSystem;
import WindowSystem.Glfw;

namespace SoulEngine {

CVar<Int32> CVarRenderFramesInFlight{"Render.FramesInFlight", 2, "Number of frames in flight"};
CVar<Int32> CVarRhiVulkanUniformBeltSize{"RHI.Vulkan.UniformBeltSize",
                                         64 * 1024,
                                         "Total transient uniform belt capacity (bytes); grows on demand, "
                                         "never shrinks. Read once at device init"};
CVar<Int32> CVarRhiVulkanShaderStorageBeltSize{"RHI.Vulkan.ShaderStorageBeltSize",
                                               64 * 1024 * 1024,
                                               "Total transient shader-storage belt capacity (bytes); grows on "
                                               "demand, never shrinks. Read once at device init"};
CVar<Int32> CVarRhiVulkanStagingRingBufferSize{"RHI.Vulkan.StagingRingBufferSize",
                                               16 * 1024 * 1024,
                                               "Initial staging ring capacity for GpuOnly buffer uploads (bytes); "
                                               "grows on demand, never shrinks. Read once at device init"};
CVar<Int32> CVarRhiVulkanASScratchRingSize{"RHI.Vulkan.ASScratchRingSize",
                                           4 * 1024 * 1024,
                                           "Initial acceleration-structure build scratch ring capacity (bytes); "
                                           "grows on demand, never shrinks. Read once at device init"};
CVar<Int32> CVarRhiVulkanASInstanceRingSize{"RHI.Vulkan.ASInstanceRingSize",
                                            64 * 1024,
                                            "Initial TLAS instance ring capacity (bytes); grows on demand, "
                                            "never shrinks. Read once at device init"};

auto VulkanRenderDevice::Initialize(IWindowSystem* WindowSys) -> std::expected<void, ErrorMessage> {
    // Read configuration from the CVars (TOML values were applied at launch)
    m_FramesInFlight = static_cast<uint32_t>(CVarRenderFramesInFlight.Get());

    const auto SetupResourceContext = [this, WindowSys]() -> std::expected<void, ErrorMessage> {
        // VulkanResourceContext owns shared Vulkan services and is borrowed by resource factories through
        // this RenderDevice-held pointer.
        return VulkanResourceContext::Create(WindowSys, m_FramesInFlight)
            .transform([this](UPtr<VulkanResourceContext>&& Context) { m_ResourceContext = std::move(Context); })
            .transform_error(
                [](const ErrorMessage& Error) { return Error.Append("VulkanResourceContext creation failed"); });
    };
    const auto SetupDescriptors = [this]() -> std::expected<void, ErrorMessage> {
        // Tracy GPU profiling

        // Global descriptor manager
        return VulkanDescriptorManager::Create(*m_ResourceContext)
            .transform([this](VulkanDescriptorManager&& Manager) { m_DescriptorManager = std::move(Manager); })
            .transform_error(
                [](const ErrorMessage& Error) { return Error.Append("VulkanDescriptorManager creation failed"); });
    };
    const auto SetupSwapchain = [this]() -> std::expected<void, ErrorMessage> {
        return VulkanSwapchain::Create(*m_ResourceContext)
            .transform([this](VulkanSwapchain&& Swapchain) { m_Swapchain = std::move(Swapchain); })
            .transform_error([](const ErrorMessage& Error) { return Error.Append("VulkanSwapchain creation failed"); });
    };
    const auto SetupBackBuffer = [this]() -> std::expected<void, ErrorMessage> {
        // The logical texture borrows the device member's address for its lifetime.
        return m_Swapchain.CreateBackBuffer();
    };
    // VulkanFrameContext

    const auto SetupFrameSlots = [this]() -> std::expected<void, ErrorMessage> {
        // Each frame slot gets its own Pool, PrimaryBuffer, and SubPool.
        m_FrameContext.clear();
        m_FrameContext.reserve(m_FramesInFlight);
        for (uint32_t i = 0; i < m_FramesInFlight; ++i) {
            auto Result =
                VulkanFrameContext::Create(*m_ResourceContext, i)
                    .transform([this](VulkanFrameContext&& Frame) { m_FrameContext.push_back(std::move(Frame)); })
                    .transform_error(
                        [](const ErrorMessage& Error) { return Error.Append("VulkanFrameContext creation failed"); });
            if (!Result)
                return Result;
        }
        return {};
    };
    const auto SetupStaging = [this]() -> std::expected<void, ErrorMessage> {
        // Staging belt: the shared frame-start upload staging, borrowed by both managers
        return VulkanStagingBelt::Create(*m_ResourceContext,
                                         static_cast<Uint64>(CVarRhiVulkanStagingRingBufferSize.Get()))
            .transform([this](VulkanStagingBelt&& Belt) { m_StagingBelt = std::move(Belt); })
            .transform_error(
                [](const ErrorMessage& Error) { return Error.Append("VulkanStagingBelt creation failed"); });
    };
    const auto SetupBuffers = [this]() -> std::expected<void, ErrorMessage> {
        // Buffer manager: transient belts, upload front-end, creation dispatch
        return VulkanBufferManager::Create(*m_ResourceContext,
                                           static_cast<Uint64>(CVarRhiVulkanUniformBeltSize.Get()),
                                           static_cast<Uint64>(CVarRhiVulkanShaderStorageBeltSize.Get()),
                                           m_StagingBelt)
            .transform([this](VulkanBufferManager&& Manager) { m_BufferManager = std::move(Manager); })
            .transform_error(
                [](const ErrorMessage& Error) { return Error.Append("VulkanBufferManager creation failed"); });
    };
    const auto SetupTextures = [this]() -> std::expected<void, ErrorMessage> {
        // Texture manager: creation dispatch and the upload front-end
        return VulkanTextureManager::Create(*m_ResourceContext, m_StagingBelt)
            .transform([this](VulkanTextureManager&& Manager) { m_TextureManager = std::move(Manager); })
            .transform_error(
                [](const ErrorMessage& Error) { return Error.Append("VulkanTextureManager creation failed"); });
    };
    const auto SetupAccelerationStructures = [this]() -> std::expected<void, ErrorMessage> {
        // AS manager: creation, the frame-start build batch, the AS rings
        return VulkanAccelerationStructureManager::Create(*m_ResourceContext,
                                                          static_cast<Uint64>(CVarRhiVulkanASScratchRingSize.Get()),
                                                          static_cast<Uint64>(CVarRhiVulkanASInstanceRingSize.Get()))
            .transform([this](VulkanAccelerationStructureManager&& Manager) {
                m_AccelerationStructureManager = std::move(Manager);
            })
            .transform_error([](const ErrorMessage& Error) {
                return Error.Append("VulkanAccelerationStructureManager creation failed");
            });
    };
    const auto SetupImGui = [this, WindowSys]() -> std::expected<void, ErrorMessage> {
        return InitializeImGui(WindowSys).transform_error(
            [](const ErrorMessage& Error) { return Error.Append("Vulkan Dear ImGui renderer initialization failed"); });
    };

    auto Setup = SetupResourceContext()
                     .and_then(SetupDescriptors)
                     .and_then(SetupSwapchain)
                     .and_then(SetupBackBuffer)
                     .and_then(SetupFrameSlots)
                     .and_then(SetupStaging)
                     .and_then(SetupBuffers)
                     .and_then(SetupTextures)
                     .and_then(SetupAccelerationStructures)
                     .and_then(SetupImGui);
    if (!Setup)
        return Setup;

    m_NeedsShutdown = true;
    return {};
}

auto VulkanRenderDevice::GetBackBuffer() const -> RHIRef<RHITexture> {
    return m_Swapchain.GetBackBuffer();
}

auto VulkanRenderDevice::BeginFrame() -> std::expected<void, ErrorMessage> {
    auto& Frame = m_FrameContext[m_CurrentFrame];

    // Publish the executing frame slot so frame-slotted payloads (TLAS) resolve their internal slot
    // during this frame's command recording.
    m_ResourceContext->SetCurrentFrameIndex(m_CurrentFrame);
    // CPU-GPU sync: wait for the timeline semaphore to reach the value from N frames ago (when this slot
    // was last signalled).
    uint64_t WaitValue = Frame.SubmissionCompleteTimelineValue;
    m_ResourceContext->GetTimeline().Wait(WaitValue);

    // GPU done with this frame slot — safe to free scratch secondaries.
    Frame.ScratchSecondaries.clear();

    if (auto R = m_Swapchain.AcquireNextImage(Frame); !R)
        return std::unexpected(R.error().Append("BeginFrame: swapchain image acquisition failed"));

    // Begin primary command buffer (AS phase, the frame's pass secondary, present)
    auto& Primary = Frame.PrimaryBuffer;
    Primary.reset({});
    vk::CommandBufferBeginInfo PrimaryBegin{
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    };
    if (auto R = Primary.begin(PrimaryBegin); R != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage(Format("BeginFrame: primary CB begin failed: {}", vk::to_string(R))));
    CollectGpu(*m_ResourceContext, Primary);

    // Transient slices recycle per frame; drop last frame's buffer access states so every range starts
    // untracked (the frame-slot fence already guarantees the previous occupant's GPU work has completed).
    //
    // TODO: might be a issue when we need barrier for a non-transient buffer.
    m_ResourceContext->GetBufferTracker().Reset();

    return {};
}

/// @brief Publish a newly created resource in the Ready state.
template <typename T>
[[nodiscard]] auto PublishReadyResource(UPtr<T> Payload) -> std::expected<RHIRef<T>, ErrorMessage> {
    auto Resource = RHIRef<T>::Create();
    if (auto Result = Resource.Publish(std::move(Payload), RHIRefState::Ready); !Result)
        return std::unexpected(std::move(Result.error()));
    return Resource;
}

auto VulkanRenderDevice::CreateReadback(StringView Name, Uint64 SizeBytes)
    -> std::expected<RHIRef<RHIReadback>, ErrorMessage> {
    return VulkanReadback::Create(*m_ResourceContext, Name, SizeBytes, m_FramesInFlight + 1)
        .and_then(PublishReadyResource<RHIReadback>);
}

auto VulkanRenderDevice::CreateSampler(StringView Name, const RHISamplerDesc& Desc)
    -> std::expected<RHIRef<RHISampler>, ErrorMessage> {
    return EnqueueResourceCreation<RHISampler>(
        [this, Name = String(Name), Desc](RHIRef<RHISampler>& Resource) -> std::expected<void, ErrorMessage> {
            auto Result = VulkanSampler::Create(*m_ResourceContext, Name, Desc);
            if (!Result) {
                Resource.MarkFailed(Result.error());
                return std::unexpected(Result.error());
            }
            UPtr<RHISampler> PayloadResource = std::move(*Result);
            return Resource.Publish(std::move(PayloadResource), RHIRefState::Ready);
        });
}

auto VulkanRenderDevice::CreateGraphicsPipeline(StringView Name, const RHIGraphicsPipelineDesc& Desc)
    -> std::expected<RHIRef<RHIGraphicsPipeline>, ErrorMessage> {
    return VulkanGraphicsPipeline::Create(*m_ResourceContext, m_DescriptorManager, Name, Desc)
        .and_then(PublishReadyResource<RHIGraphicsPipeline>);
}

auto VulkanRenderDevice::CreateComputePipeline(StringView Name, const RHIComputePipelineDesc& Desc)
    -> std::expected<RHIRef<RHIComputePipeline>, ErrorMessage> {
    return VulkanComputePipeline::Create(*m_ResourceContext, m_DescriptorManager, Name, Desc)
        .and_then(PublishReadyResource<RHIComputePipeline>);
}

auto VulkanRenderDevice::CreateRayTracingPipeline(StringView Name, const RHIRayTracingPipelineDesc& Desc)
    -> std::expected<RHIRef<RHIRayTracingPipeline>, ErrorMessage> {
    return VulkanRayTracingPipeline::Create(*m_ResourceContext, m_DescriptorManager, m_StagingBelt, Name, Desc)
        .and_then(PublishReadyResource<RHIRayTracingPipeline>);
}

auto VulkanRenderDevice::Tick() -> std::expected<void, ErrorMessage> {
    // Frame begin: reserve the frame-begin timeline value ahead of this frame's submissions; the buffer
    // chain retires what the device timeline has passed, then seals the previous frame's pending uploads
    // against it (the next real submission covers the reserved value).
    auto&        Timeline                = m_ResourceContext->GetTimeline();
    const Uint64 FrameBeginTimelineValue = Timeline.IncreaseHostValue();
    m_DescriptorManager.Tick();
    m_BufferManager.Tick(FrameBeginTimelineValue);
    m_StagingBelt.Tick(FrameBeginTimelineValue);
    m_AccelerationStructureManager.Tick(FrameBeginTimelineValue);
    m_ResourceContext->GetDeferredDeletionQueue().Tick();
    return {};
}

auto VulkanRenderDevice::WaitIdle() -> std::expected<void, ErrorMessage> {
    if (!m_ResourceContext || !*m_ResourceContext->GetDevice())
        return {};
    if (auto R = m_ResourceContext->GetDevice().waitIdle(); R != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage(Format("Vulkan device wait idle failed: {}", vk::to_string(R))));
    return {};
}

auto VulkanRenderDevice::Shutdown() -> std::expected<void, ErrorMessage> {
    std::optional<ErrorMessage> ShutdownError       = std::nullopt;
    const auto                  RecordShutdownError = [&ShutdownError](const ErrorMessage& Error) {
        if (!ShutdownError)
            ShutdownError = Error;
    };

    if (std::exchange(m_NeedsShutdown, false)) {
        if (auto R = WaitIdle(); !R)
            RecordShutdownError(R.error());
        ImGui_ImplVulkan_Shutdown();
        if (auto R = WaitIdle(); !R)
            RecordShutdownError(R.error());
        DrainRHIDeferredDeletions();
    }

    // The tail below requires a live resource context. It runs at most once: the destructor re-enters
    // Shutdown() after Destroy() already released m_ResourceContext, and the failed-Initialize() path can
    // reach the destructor without a context at all. m_NeedsShutdown is only set after m_ResourceContext,
    // so no recorded error is dropped by this early-out.
    if (!m_ResourceContext)
        return {};

    // Destroy VMA-backed buffers before vmaDestroyAllocator.
    m_Swapchain.Cleanup();
    m_BufferManager.Shutdown();
    m_TextureManager.Shutdown();
    m_AccelerationStructureManager.Shutdown();
    m_StagingBelt = {};
    m_FrameContext.clear();

    // Descriptor sets and their pool must be released while VkDevice is alive.
    m_DescriptorManager.Shutdown();
    // Managers released RHIRef owners above; their Vulkan resource payloads are now pending in the
    // process-wide RHI deferred queue. Drain after releasing those owners so their VkImage/VkBuffer
    // allocations enter the backend queue before the final unconditional flush.
    DrainRHIDeferredDeletions();
    m_ResourceContext->GetDeferredDeletionQueue().Flush();
    // Tracy context must die while VkDevice is still alive.
    m_ResourceContext->DestroyTracyCtx();
    m_ResourceContext.reset();

    if (ShutdownError)
        return std::unexpected(std::move(*ShutdownError));
    return {};
}

auto VulkanRenderDevice::InitializeImGui(IWindowSystem* WindowSys) -> std::expected<void, ErrorMessage> {
    switch (WindowSys->GetType()) {
    case WindowSystemType::Glfw: {
        const auto& GlfwWindow = static_cast<const GlfwWindowSystem&>(*WindowSys);
        if (!ImGui_ImplGlfw_InitForVulkan(GlfwWindow.GetNativeHandle(), true))
            return std::unexpected(ErrorMessage("ImGui GLFW platform backend initialization failed"));
        break;
    }
    case WindowSystemType::Unknown:
        return std::unexpected(ErrorMessage("Vulkan Dear ImGui renderer cannot use an unknown window system"));
    default:
        return std::unexpected(ErrorMessage("Vulkan Dear ImGui renderer does not support this window system"));
    }

    // Dear ImGui exposes a C Vulkan API. These raw values are confined to this third-party adapter boundary.
    const VkFormat                ColorAttachmentFormat = static_cast<VkFormat>(m_Swapchain.GetFormat().format);
    VkPipelineRenderingCreateInfo PipelineRenderingCI{
        .sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount    = 1,
        .pColorAttachmentFormats = &ColorAttachmentFormat,
    };
    ImGui_ImplVulkan_InitInfo InitInfo{};
    InitInfo.ApiVersion          = VK_API_VERSION_1_4;
    InitInfo.Instance            = static_cast<VkInstance>(*m_ResourceContext->GetInstance());
    InitInfo.PhysicalDevice      = static_cast<VkPhysicalDevice>(*m_ResourceContext->GetPhysicalDevice());
    InitInfo.Device              = static_cast<VkDevice>(*m_ResourceContext->GetDevice());
    InitInfo.QueueFamily         = m_ResourceContext->GetGraphicsFamily();
    InitInfo.Queue               = static_cast<VkQueue>(*m_ResourceContext->GetGraphicsQueue());
    InitInfo.DescriptorPool      = static_cast<VkDescriptorPool>(m_DescriptorManager.GetDescriptorPool());
    InitInfo.MinImageCount       = m_Swapchain.GetImageCount();
    InitInfo.ImageCount          = m_Swapchain.GetImageCount();
    InitInfo.UseDynamicRendering = true;
    InitInfo.PipelineInfoMain.PipelineRenderingCreateInfo = PipelineRenderingCI;

    if (!ImGui_ImplVulkan_LoadFunctions(
            VK_API_VERSION_1_4,
            [](const char* FunctionName, void* UserData) -> PFN_vkVoidFunction {
                auto*            Instance    = static_cast<vk::raii::Instance*>(UserData);
                const VkInstance RawInstance = static_cast<VkInstance>(**Instance);
                return Instance->getDispatcher()->vkGetInstanceProcAddr(RawInstance, FunctionName);
            },
            &m_ResourceContext->GetInstance()))
        return std::unexpected(ErrorMessage("ImGui_ImplVulkan_LoadFunctions failed"));
    if (!ImGui_ImplVulkan_Init(&InitInfo))
        return std::unexpected(ErrorMessage("ImGui_ImplVulkan_Init failed"));

    return {};
}

auto VulkanRenderDevice::RecordImGuiPresentationOverlay(vk::raii::CommandBuffer&           Buf,
                                                        const RHIImGuiPresentationOverlay& Overlay)
    -> std::expected<void, ErrorMessage> {
    const LabelScope OverlayLabel{*m_ResourceContext, Buf, "ImGuiOverlay"};
    if (!Overlay.Snapshot || !Overlay.TextureQueue || !Overlay.TextureMutex)
        return std::unexpected(ErrorMessage("ImGui presentation overlay has incomplete state"));
    {
        std::lock_guard Lock(*Overlay.TextureMutex);
        Overlay.TextureQueue->ProcessRequests(&Overlay.Snapshot->DrawData);
    }

    const auto DstImage = m_Swapchain.GetCurrentImage();
    // The overlay follows the blit and alpha-blends over the scene, so it must load and preserve the
    // existing swapchain color.
    m_ResourceContext->GetImageTracker().Transition(
        Buf,
        DstImage,
        vk::ImageSubresourceRange{.aspectMask     = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel   = 0,
                                  .levelCount     = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount     = 1},
        VulkanImageState{
            .stage   = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .access  = vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite,
            .layout  = vk::ImageLayout::eColorAttachmentOptimal,
            .isWrite = true,
        });

    const auto                  Extent = m_Swapchain.GetExtent();
    vk::RenderingAttachmentInfo ColorAttachment{
        .imageView   = m_Swapchain.GetCurrentImageView(),
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp      = vk::AttachmentLoadOp::eLoad,
        .storeOp     = vk::AttachmentStoreOp::eStore,
    };
    vk::RenderingInfo RenderingInfo{
        .renderArea           = vk::Rect2D{{0, 0}, Extent},
        .layerCount           = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments    = &ColorAttachment,
    };
    Buf.beginRendering(RenderingInfo);
    ImGui_ImplVulkan_RenderDrawData(&Overlay.Snapshot->DrawData, static_cast<VkCommandBuffer>(*Buf));
    Buf.endRendering();

    return {};
}

auto VulkanRenderDevice::EmitPassPrologue(vk::raii::CommandBuffer& Primary, const RHIBarrierList& Prologue)
    -> std::expected<void, ErrorMessage> {
    for (const auto& Transition : Prologue.Buffers) {
        const auto* Buffer = Transition.View.Buffer.TryGet();
        if (!Buffer)
            return std::unexpected(ErrorMessage("Execute: prologue references an invalid buffer"));
        // A pending import can publish its creation usage after RenderGraph compiles the pass.
        if (!magic_enum::enum_flags_test(Buffer->GetUsage(), Transition.View.Usage))
            return std::unexpected(ErrorMessage("Execute: prologue buffer usage exceeds its creation usage"));
        const auto&  VulkanBuf = static_cast<const VulkanBuffer&>(*Buffer);
        // Belt slices track at their allocation offset; persistent (imported) buffers track at offset 0.
        const auto   Prop      = VulkanBuf.GetProp<TransientBufferProp>();
        const Uint64 Offset    = Prop ? Prop->get().Allocation.Offset : 0;
        m_ResourceContext->GetBufferTracker().Transition(
            Primary,
            VulkanBuf.GetVkBuffer(),
            Offset,
            VulkanBuf.GetSize(),
            VulkanBufferState{
                .stage   = ToVkPipelineStages(Transition.Stage),
                .access  = ToVkBufferAccess(Transition.View.Usage, Transition.View.Access),
                .isWrite = magic_enum::enum_flags_test(Transition.View.Access, RHIAccess::Write),
            });
    }
    for (const auto& Transition : Prologue.Textures) {
        const auto* Target = Transition.View.Texture.TryGet();
        if (!Target)
            return std::unexpected(ErrorMessage("Execute: prologue references an invalid texture"));
        if (!magic_enum::enum_flags_test(Target->GetUsage(), Transition.View.Usage))
            return std::unexpected(ErrorMessage("Execute: prologue texture usage exceeds its creation usage"));
        const auto& VulkanTarget = static_cast<const VulkanTexture&>(*Target);
        if (!VulkanTarget.GetVkImage())
            return std::unexpected(ErrorMessage("Execute: prologue texture has no active image"));
        const auto  Aspect    = ToVkImageAspect(VulkanTarget.GetFormat());
        // Expand the declared remaining-mips range before handing it to the state tracker.
        const auto& ViewRange = Transition.View.Range;
        if (ViewRange.BaseMipLevel >= VulkanTarget.GetMipLevelCount() || ViewRange.MipLevelCount == 0 ||
            (ViewRange.MipLevelCount != kRHIRemainingSubresources &&
             ViewRange.MipLevelCount > VulkanTarget.GetMipLevelCount() - ViewRange.BaseMipLevel))
            return std::unexpected(ErrorMessage("Execute: prologue texture mip range is invalid"));
        const auto Range = vk::ImageSubresourceRange{
            .aspectMask     = Aspect,
            .baseMipLevel   = ViewRange.BaseMipLevel,
            .levelCount     = ViewRange.MipLevelCount == kRHIRemainingSubresources
                                  ? VulkanTarget.GetMipLevelCount() - ViewRange.BaseMipLevel
                                  : ViewRange.MipLevelCount,
            .baseArrayLayer = 0,
            .layerCount     = 1,
        };
        m_ResourceContext->GetImageTracker().Transition(
            Primary,
            VulkanTarget.GetVkImage(),
            Range,
            VulkanImageState{
                .stage   = ToVkPipelineStages(Transition.Stage),
                .access  = ToVkTextureAccess(Transition.View.Usage, Transition.View.Access),
                .layout  = ToVkImageLayout(Transition.View.Usage, Transition.View.Access),
                .isWrite = magic_enum::enum_flags_test(Transition.View.Access, RHIAccess::Write),
            });
    }
    return {};
}

auto VulkanRenderDevice::RecordUploadWork(vk::raii::CommandBuffer& Primary) -> std::expected<void, ErrorMessage> {
    auto&                         FC = m_FrameContext[m_CurrentFrame];
    vk::CommandBufferAllocateInfo Alloc{
        .commandPool        = *FC.SubPool,
        .level              = vk::CommandBufferLevel::eSecondary,
        .commandBufferCount = 1,
    };
    auto AllocResult = m_ResourceContext->GetDevice().allocateCommandBuffers(Alloc);
    if (AllocResult.result != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage("Execute: failed to allocate upload secondary CB"));
    m_ResourceContext->GetDebugUtils().SetObjectName(
        *AllocResult.value[0], Format("Internal/CommandBuffer/Secondary/Frame{}/UploadBatch", m_CurrentFrame));
    auto& SecBuf = FC.ScratchSecondaries.emplace_back(std::move(AllocResult.value[0]));

    vk::CommandBufferInheritanceInfo Inheritance{};
    vk::CommandBufferBeginInfo       BeginCI{
        .flags            = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
        .pInheritanceInfo = &Inheritance,
    };
    if (auto R = SecBuf.begin(BeginCI); R != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage(Format("Execute: upload secondary CB begin failed: {}", vk::to_string(R))));

    m_StagingBelt.RecordUploadBatch(SecBuf);

    if (auto R = SecBuf.end(); R != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage(Format("Execute: upload secondary CB end failed: {}", vk::to_string(R))));
    Primary.executeCommands({static_cast<vk::CommandBuffer>(*SecBuf)});
    return {};
}

auto VulkanRenderDevice::Execute(RenderResult& Result) -> std::expected<void, ErrorMessage> {
    auto& FC      = m_FrameContext[m_CurrentFrame];
    auto& Primary = FC.PrimaryBuffer;

    // Frame-start phase: the buffer upload batch first, then the BLAS batch, then each TLAS build, so the
    // pass list consumes uploads and builds in submission order. Each phase records into its own
    // secondary — the primary stays a pure skeleton. The upload batch records unconditionally; an empty
    // batch costs one empty secondary. The AS phase drains the manager's pending lists (filled by the
    // frame-affined BuildBlas/BuildTlas tasks) and early-outs when empty.
    if (auto R = RecordUploadWork(Primary); !R)
        return std::unexpected(R.error().Append("Execute: upload batch failed"));
    if (auto R = m_AccelerationStructureManager.RecordBuildBatch(FC, m_CurrentFrame, Primary); !R)
        return std::unexpected(R.error().Append("Execute: AS build work failed"));

    const auto Graphs = std::span<const RHIPassGraph>{Result.PassGraphs};
    auto       Nodes  = Graphs | std::views::transform(&RHIPassGraph::Nodes) | std::views::join;

    // All passes record into ONE frame secondary: the pass producer's writes, each pass's prologue
    // barrier, and the pass's reads stay in a single command-buffer context so synchronization validation
    // resolves hazards at record time (syncval does not resolve cross-secondary boundary hazards against
    // barriers).
    vk::raii::CommandBuffer* SecBuf = nullptr;
    if (!Nodes.empty()) {
        vk::CommandBufferAllocateInfo Alloc{
            .commandPool        = *m_FrameContext[m_CurrentFrame].SubPool,
            .level              = vk::CommandBufferLevel::eSecondary,
            .commandBufferCount = 1,
        };
        auto AllocResult = m_ResourceContext->GetDevice().allocateCommandBuffers(Alloc);
        if (AllocResult.result != vk::Result::eSuccess)
            return std::unexpected(ErrorMessage("Execute: failed to allocate secondary CB"));
        m_ResourceContext->GetDebugUtils().SetObjectName(
            *AllocResult.value[0], Format("Internal/CommandBuffer/Secondary/Frame{}/Passes", m_CurrentFrame));
        SecBuf = &m_FrameContext[m_CurrentFrame].ScratchSecondaries.emplace_back(std::move(AllocResult.value[0]));

        vk::CommandBufferInheritanceInfo Inheritance{
            .renderPass           = nullptr,
            .subpass              = 0,
            .framebuffer          = nullptr,
            .occlusionQueryEnable = vk::False,
        };
        vk::CommandBufferBeginInfo BeginCI{
            .flags            = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
            .pInheritanceInfo = &Inheritance,
        };
        if (auto R = SecBuf->begin(BeginCI); R != vk::Result::eSuccess)
            return std::unexpected(ErrorMessage(Format("Execute: secondary CB begin failed: {}", vk::to_string(R))));
    }

    for (const auto& Node : Nodes) {
        // The graph-declared prologue is materialized ahead of the pass's commands inside the shared
        // frame secondary.
        if (auto R = EmitPassPrologue(*SecBuf, Node.Prologue); !R)
            return std::unexpected(R.error().Append(Format("Execute: pass {} prologue failed", Node.Name)));

        const LabelScope PassLabel{*m_ResourceContext, *SecBuf, Node.Name};
        const auto       Recorded = std::visit(
            [&](const auto& Payload) -> std::expected<void, ErrorMessage> {
                using PayloadType         = std::remove_cvref_t<decltype(Payload)>;
                const auto RecordCommands = [&](auto&& Visitor) -> std::expected<void, ErrorMessage> {
                    for (const auto& Command : Payload.Commands.GetCommands()) {
                        // Each visitor handles a subset of the shared command variant.
                        const bool IsSupported = std::visit(
                            [&](const auto& Cmd) {
                                if constexpr (requires { Visitor(Cmd); }) {
                                    Visitor(Cmd);
                                    return true;
                                }
                                return false;
                            },
                            Command);
                        if (!IsSupported)
                            return std::unexpected(
                                ErrorMessage("Command is not supported by this Vulkan pass visitor"));
                        if constexpr (requires { Visitor.GetError(); }) {
                            if (const auto& Error = Visitor.GetError(); Error)
                                return std::unexpected(*Error);
                        }
                    }
                    return {};
                };

                if constexpr (std::is_same_v<PayloadType, RHITransferPassPayload>) {
                    VulkanTransferCmdVisitor Visitor{*SecBuf};
                    return RecordCommands(Visitor);
                } else {
                    auto* Pipeline = Payload.Pipeline.TryGet();
                    if (!Pipeline)
                        return std::unexpected(ErrorMessage("Pass pipeline is not ready"));

                    if constexpr (std::is_same_v<PayloadType, RHIGraphicsPassPayload>) {
                        return VulkanGraphicsCmdVisitor::Create(static_cast<VulkanGraphicsPipeline&>(*Pipeline),
                                                                Payload.Bindings,
                                                                Payload.Attachments,
                                                                *SecBuf)
                            .and_then(RecordCommands);
                    } else if constexpr (std::is_same_v<PayloadType, RHIComputePassPayload>) {
                        return VulkanComputeCmdVisitor::Create(
                                   static_cast<VulkanComputePipeline&>(*Pipeline), Payload.Bindings, *SecBuf)
                            .and_then(RecordCommands);
                    } else {
                        return VulkanRayTracingCmdVisitor::Create(
                                   static_cast<VulkanRayTracingPipeline&>(*Pipeline), Payload.Bindings, *SecBuf)
                            .and_then(RecordCommands);
                    }
                }
            },
            Node.Payload);
        if (!Recorded)
            return std::unexpected(Recorded.error().Append(Format("Execute: pass {} recording failed", Node.Name)));
    }

    if (SecBuf) {
        if (auto R = SecBuf->end(); R != vk::Result::eSuccess)
            return std::unexpected(ErrorMessage(Format("Execute: secondary CB end failed: {}", vk::to_string(R))));

        Primary.executeCommands({static_cast<vk::CommandBuffer>(**SecBuf)});
    }

    const auto                      Image = m_Swapchain.GetCurrentImage();
    const vk::ImageSubresourceRange Range{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1,
    };
    auto& Tracker = m_ResourceContext->GetImageTracker();
    if (Result.ImGuiPresentationOverlay) {
        if (auto R = RecordImGuiPresentationOverlay(Primary, *Result.ImGuiPresentationOverlay); !R)
            return std::unexpected(R.error());
    }
    Tracker.Transition(Primary,
                       Image,
                       Range,
                       VulkanImageState{
                           .stage  = vk::PipelineStageFlagBits2::eTransfer,
                           .layout = vk::ImageLayout::ePresentSrcKHR,
                       });
    return {};
}

auto VulkanRenderDevice::EndFrame() -> std::expected<RHIFrameCompletion, ErrorMessage> {
    auto& FC      = m_FrameContext[m_CurrentFrame];
    auto& Primary = FC.PrimaryBuffer;
    // End primary

    if (auto R = Primary.end(); R != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage(Format("EndFrame: primary CB end failed: {}", vk::to_string(R))));

    vk::CommandBufferSubmitInfo PrimarySubmitInfo{.commandBuffer = *Primary};

    vk::SemaphoreSubmitInfo ReadyForRenderSema{
        .semaphore = *FC.ReadyForRender,
        .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
    };
    vk::SemaphoreSubmitInfo ReadyForPresentSema{
        .semaphore = m_Swapchain.GetCurrentReadyForPresentSemaphore(),
        .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
    };

    // Signal past the reservations from frame begin and recording, including descriptor borrows and readback.
    auto TimelineSignalSema =
        m_ResourceContext->GetTimeline().GetSignalSubmitInfo(vk::PipelineStageFlagBits2::eAllCommands);

    vk::SemaphoreSubmitInfo SignalSemas[] = {
        ReadyForPresentSema,
        TimelineSignalSema,
    };

    vk::SubmitInfo2 SubmitInfo2{
        .waitSemaphoreInfoCount   = 1,
        .pWaitSemaphoreInfos      = &ReadyForRenderSema,
        .commandBufferInfoCount   = 1,
        .pCommandBufferInfos      = &PrimarySubmitInfo,
        .signalSemaphoreInfoCount = 2,
        .pSignalSemaphoreInfos    = SignalSemas,
    };
    if (auto R = m_ResourceContext->GetGraphicsQueue().submit2({SubmitInfo2}); R != vk::Result::eSuccess)
        return std::unexpected(ErrorMessage(Format("Queue submit failed: {}", vk::to_string(R))));

    m_FrameContext[m_CurrentFrame].SubmissionCompleteTimelineValue = TimelineSignalSema.value;

    if (auto Presented = m_Swapchain.Present(m_ResourceContext->GetGraphicsQueue()); !Presented)
        return std::unexpected(Presented.error().Append("EndFrame: swapchain present failed"));

    m_CurrentFrame = (m_CurrentFrame + 1) % m_FramesInFlight;
    return RHIFrameCompletion{.Value = TimelineSignalSema.value};
}

auto VulkanRenderDevice::WaitFinish(const RHIFrameCompletion& Completion) -> std::expected<void, ErrorMessage> {
    // This is a read-only host wait on an immutable timeline value. It does not touch command buffers or
    // frame ownership, so RenderThread may call it while RHIThread performs normal submission work.
    if (Completion.Value == 0)
        return {};
    m_ResourceContext->GetTimeline().Wait(Completion.Value);
    return {};
}

} // namespace SoulEngine
