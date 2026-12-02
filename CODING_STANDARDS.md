# Coding Standards

## Reading steps

1. Before the first edit, identify the languages, subsystems, and behavior the change will touch. For review, start from the files and behavior in the diff.
2. Read every matching reference below, including the applicable references linked from the C++ index. A change can match several references.
3. Repeat the check before editing newly affected files or behavior when the scope expands.

## Standards files

- [Comments](docs/standards/comments.md) for any code comment added, edited, or moved.
- [C++ index](docs/standards/cpp/index.md) for every C++ change, including tests.
- [Slang](docs/standards/slang.md) for Slang source, shader module layout, or resource bindings declared in shaders.
- [RenderGraph passes](docs/standards/rendergraph.md) for passes, pass parameters, resource declarations, or synchronization stages in the render graph.
- [Vulkan](docs/standards/vulkan.md) for Vulkan backend code or Vulkan API usage.
- [xmake](docs/standards/xmake.md) for xmake scripts, module targets, test registration, or final-binary wiring.

## Project-wide standards

### Test fixtures are self-contained

ShaderCompiler tests must only compile self-contained fixtures under `Engine/Source/Runtime/ShaderCompiler/Tests/` — never runtime engine or application shaders (`Engine/Shaders/`, `Applications/`). Runtime shaders move, split into modules, and change with renderer work, which breaks tests for unrelated reasons. Each fixture models one compiler capability at a time and must not mirror the resource surface or entry-point set of a runtime program. Fixture paths reach the tests through the environment variables xmake sets for the test target; tests must not construct paths into the engine or application trees.
