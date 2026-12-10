# VertexInput direct draw sample

Run `xmake -y VertexInputDirect` from the repository root. With the Vulkan runtime configured, run one frame and check both triangles and the clear color through GPU readback.

```sh
xmake run VertexInputDirect --once
```

For an interactive run, omit `--once`. To capture under RenderDoc, launch `Engine/Binaries/VertexInputDirect` with `Applications/VertexInputDirect` as its working directory so it can load `Quad.slang`. Use the target Mac's MoltenVK loader and driver settings.

On replay, inspect the draw under `VertexInputDirect/Quad`. It should use one float2 position stream with four vertices, a 32-bit index buffer with six indices, and one indexed draw with one instance. The render target should show a green quad on a black background.
