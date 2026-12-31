# macOS graphics setup

Vulkan is the default backend. To use native Metal, configure the engine before launching it. The Vulkan driver instructions below apply only to Vulkan.

## Native Metal 4

The native backend requires macOS 26 or later and a GPU that reports [Metal 4 support](https://developer.apple.com/metal/). Initialization checks both conditions and reports an error on unsupported devices. The configuration key remains `Metal`.

Install Xcode's Metal Toolchain before building or running the Metal RHI. Slang emits Metal Library binaries through Apple's `metal` compiler. Install the component in Xcode Settings under Platforms, or use:

```sh
xcodebuild -downloadComponent MetalToolchain
```

Verify that both tools are available with `xcrun --find metal` and `xcrun --find metallib`.

Edit the existing sections in `Engine/Configs/SoulEngine.toml`. If the file is missing, copy `SoulEngine.example.toml` from the same directory first.

```toml
[Render]
RHI = "Metal"
DefaultRenderer = "Raster"
FramesInFlight = 2

[Render.Raster]
VertexInputDirect = false

[Application]
Name = "Sponza"
```

Run these commands from the repository root after the [initial build setup](../../README.md#build--run). The GPU tests create a window and require a graphical session.

```sh
xmake build -y SoulEngine
MTL_DEBUG_LAYER=1 xmake test --group=RHIMetal
MTL_DEBUG_LAYER=1 xmake run SoulEngine
```

With the Sponza assets installed, check that the courtyard, textured geometry and editor overlay appear. Resize the window and select a mesh. Restart with `VertexInputDirect = true` to compare direct indexed draws against the default vertex pulling path.

On macOS, xmake resolves [metal-cpp](https://developer.apple.com/metal/cpp/) from xrepo and builds the [ImGui Metal 4 backend](https://github.com/ocornut/imgui/blob/master/backends/imgui_impl_metal4.mm). Slang can emit Metal Library binaries through the Apple Metal Toolchain. Metal resource binding and reflection remain an engine-side contract, separate from the [Metal 4 command model](https://developer.apple.com/documentation/metal/understanding-the-metal-4-core-api).

Each of the one to three frame slots owns a command allocator, reusable command buffer, residency set and argument tables for vertex, fragment and compute stages. Commit feedback gates allocator reuse and CPU readback. Queue barriers conservatively order each encoder against previous graphics, dispatch and copy work. This trades some GPU overlap for predictable ordering across passes and frames.

The souvenal-repo ImGui package builds the official Metal 4 renderer with the core from the same revision. RHIMetal passes the current frame slot and scene command buffer to the renderer.

The experimental path has been tested on Apple M4. It supports raster and compute passes. The current ray-generation, miss and closest-hit shaders require a separate Metal implementation. Selecting `RayTracing` fails during renderer attachment. Pipeline specialization uses Metal function constants. Double-precision overrides are unsupported.

## Vulkan drivers

There are currently two available Vulkan ICDs (Installable Client Drivers) on the platform: **MoltenVK** and **KosmicKrisp**. Both map the Vulkan API down to Apple Metal, but they differ significantly in architecture, spec conformance, and future direction.

---

## Driver Comparison

| Feature | MoltenVK | KosmicKrisp |
|---------|----------|-------------|
| **Project Owner** | The Brenwill Workshop / Khronos Group | LunarG (funded by Google) |
| **Approach** | Vulkan Portability Extension translation layer | Native driver inside Mesa 3D |
| **Vulkan Version** | Subset via Portability Extension | **Vulkan 1.3 Conformant** (Khronos CTS passed) |
| **Apple Silicon** | Supported | **Supported (M1 / M2 / M3 / M4)** |
| **Intel Mac** | Supported | Not supported |
| **Status** | Mature and stable | Actively developed; the future direction |

### MoltenVK

MoltenVK is the long-standing Vulkan solution for macOS and iOS. It implements the **Vulkan Portability Extension** (`VK_KHR_portability_subset`) by translating Vulkan calls into Metal API calls. This means:

- Applications must explicitly request the Portability Subset; some Vulkan features are unavailable.
- It supports both Intel Macs and Apple Silicon.
- The ecosystem is mature and battle-tested across many projects.

### KosmicKrisp

KosmicKrisp is a next-generation driver introduced by LunarG in 2025, built directly on top of **Mesa 3D**. The key differences from MoltenVK are:

- **Native Vulkan 1.3 Conformance**: Passed the Khronos Conformance Test Suite (CTS) in late 2025. It is a full spec implementation, not a portability subset.
- **No Portability Extension Required**: Applications do not need to request `VK_KHR_portability_enumeration`, keeping logic simpler and cleaner.
- **Built on Metal 4**: Leverages the Apple Metal 4 foundation for better utilization of Apple Silicon GPU architecture.
- **Active Roadmap**: Planned 2026 deliverables include iOS support, Vulkan 1.4 conformance, and RenderDoc debugging support.

> See also: [LunarG Announcement](https://www.lunarg.com/lunarg-achieves-vulkan-1-3-conformance-with-kosmickrisp-on-apple-silicon/) | [Phoronix Coverage](https://www.phoronix.com/news/KosmicKrisp-Vulkan-1-3) | [Mesa Documentation](https://docs.mesa3d.org/drivers/kosmickrisp.html)

---

## Recommended Configuration

**Use KosmicKrisp as the preferred ICD.**

On Apple Silicon hardware, KosmicKrisp provides a cleaner native Vulkan path that avoids the functional limitations and extra enumeration overhead of the Portability Subset. It is the long-term direction for Vulkan on macOS.

If your application still needs to support Intel Macs, keep MoltenVK as a fallback. For Apple-Silicon-only deployments, switching entirely to KosmicKrisp is recommended.

### Switching Drivers in Vulkan Configurator

Open **Vulkan Configurator** (installed with the Vulkan SDK) and go to the **Vulkan Drivers** tab:

1. Check **Configure System Vulkan Devices**.
2. Set **Vulkan Devices override mode** to `Order Vulkan physical devices`.
3. Drag **KosmicKrisp** to the top of the list (First Physical Device) so it takes priority over MoltenVK.

The resulting configuration should look like this:

![Vulkan Configurator - macOS driver priority](macOS-vkconfig.png)

> The screenshot shows two ICDs enumerated on the system:
> - `KosmicKrisp Apple M4 (26.1.99)` — placed first
> - `MoltenVK Apple M4 (0.2.2209)` — placed second

### Force a Specific Driver from the Command Line

If you need to force KosmicKrisp in a terminal or CI environment:

```bash
export VK_DRIVER_FILES=$VULKAN_SDK/share/vulkan/icd.d/libkosmickrisp_icd.json
```

---

## Environment Requirements

- **macOS 15 (Sequoia)** or later (for the KosmicKrisp SDK-integrated build)
- **Apple Silicon** (M1 / M2 / M3 / M4)
- **Vulkan SDK 1.4.335+** (the first SDK release to bundle KosmicKrisp)

---

## Summary

| Scenario | Recommended Driver |
|----------|-------------------|
| Apple Silicon (M1/M2/M3/M4) development / runtime | **KosmicKrisp** |
| Intel Mac compatibility required | MoltenVK |
| Full Vulkan spec conformance and future extensibility | **KosmicKrisp** |
| Existing large codebase relying on Portability Subset | MoltenVK (migrate over time) |

Soul Engine targets **KosmicKrisp** by default on macOS. The RHI implementation will be built against native Vulkan 1.3 and will not introduce Portability Subset dependencies.
