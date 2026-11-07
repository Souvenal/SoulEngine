# RenderGraph Passes

## Declare resource use in `Parameter`

- Declare every graph resource the pass accesses as an `RGTextureView` or `RGBufferView`, including indirect arguments and buffers read through device addresses.
- Use an owned vector of views for runtime-sized resource sets. Populate it before `AddPass` so each element participates in graph planning and resolution.
- Use one `Usage` per view. If a resource serves multiple roles, use a separate view for each role. The resource's creation usage must include every role it serves.
- Use `Read` to consume existing contents, `Write` to produce contents, and `Read | Write` when an access does both. A color attachment that loads existing contents and blends into them declares `Read | Write`. An attachment that clears and writes declares `Write`.
- Declare usage, access, and any explicit stage on the `Parameter` field. Supply the resource handle at `AddPass` and select a texture mip range when needed. Within one graph, share the same imported handle across passes that access the same resource.

## Choose a synchronization stage

RenderGraph uses the first applicable source in this order.

1. The view's explicit `Stage` template argument.
2. The stage implied by the view's usage, listed below. The access direction determines the native access mask. In these cases it leaves the stage unchanged.
3. The pass category's `DefaultStage`. Graphics uses `AllGraphics`, Compute uses `ComputeShader`, Transfer uses `AllTransfer`, and RayTracing uses `RayTracingShader`.

| View usage | Inferred stage |
| --- | --- |
| Texture `RenderTarget` | `ColorAttachmentOutput` |
| Texture `DepthStencil` | `EarlyFragmentTests \| LateFragmentTests` |
| Texture `TransferSrc` or `TransferDst` | `AllTransfer` |
| Buffer `Indirect` | `DrawIndirect` |
| Buffer `Vertex` or `Index` | `VertexInput` |
| Buffer `TransferSrc` | `AllTransfer` |

Omit the stage when the inferred stage or pass default covers the access. `Sampled` and `Storage` describe the resource's role. In a graphics pass the shader and pipeline determine which stages actually access it. If the inferred or default stage fails to cover a use, explicitly declare a mask that covers it. You can also narrow a correct default when the shader or pipeline makes the scope clear. Review an explicit mask when changing the shader, pipeline, or variants.

Declare the union when several stages access a view. For example, a buffer read by both vertex and fragment shaders can use `VertexShader | FragmentShader` or the graphics default. Keep both fragment-test stages for a normal depth attachment. The stage mask describes synchronization coverage, while the pipeline determines the execution timing.

```cpp
struct Parameter {
    RGTextureView<RHITextureUsage::RenderTarget, RHIAccess::Read | RHIAccess::Write> SceneColor;
    RGTextureView<RHITextureUsage::Sampled, RHIAccess::Read, RHISyncStage::FragmentShader> Mask;
    RGBufferView<RHIBufferUsage::Indirect, RHIAccess::Read> IndirectArguments;
};
```

`SceneColor` and `IndirectArguments` use their inferred stages. `Mask` specifies `FragmentShader` because this example assumes fragment-only sampling.

```cpp
struct Parameter {
    RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read> Instances;
    RGBufferView<RHIBufferUsage::Storage, RHIAccess::Read | RHIAccess::Write> Counters;
};
```

In a Compute Pass, these views inherit `ComputeShader`. The counter declares both directions for an atomic read-modify-write.

## Build the pass payload

- Declare `Name` and `static constexpr RHIPassType Type`. Return the command list for that category from `Record()`. Pipeline-backed passes declare the matching request in `BuildPipelineRequest()` or `BuildPipelineRequest(const Parameter&)`. Use the parameter overload for per-instance pipeline variants. RenderGraph requests the pipeline after pruning and reuses cached entries for equal requests.
- Put shader entry points and source compilation options in the request's `Shader`. Put fixed-function settings in `State` and use `State.AddSpecializationConstant(Path, Value)` for specialization values. A specialization value applies to all stages of the linked program that use that constant.
- For a source variant, set `ShaderEntry::Defines` on the pipeline request. Entries in a linked Slang program share one value per define. Select the variant and its bindings from the same pass parameters, and declare graph accesses for the resources those variants can use.
- Use `BuildBindings()` to associate resolved resources and push-constant values with shader parameter paths. Use `SetBuffer`, `SetTexture`, `SetSampler`, or `SetTlas` for resource views. The array index defaults to zero, selecting the scalar slot or first array element. Setting the same resource type, path, and index again replaces its view. Binding a resource relies on the corresponding access already declared in `Parameter`.
- Use `BuildAttachments()` in a Graphics Pass to provide the resolved attachments and their load or clear behavior. Keep the attachment access direction consistent with that behavior.
- Use `Record()` to return the pass's draw, dispatch, transfer, or ray-tracing commands. Get RHI views through `ResolvedView()` during pass compilation.
- Use `NeverPrune` for an externally observable effect that graph writes cannot express, such as readback into a backend-managed target. Writing an imported graph resource already anchors the pass.
