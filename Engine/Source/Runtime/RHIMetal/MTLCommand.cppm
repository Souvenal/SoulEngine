module;

#include <Metal/Metal.hpp>

export module RHIMetal.Command;

import Core;
import RHI;
import std;
import RHIMetal.FrameContext;
import RHIMetal.Binding;

namespace SoulEngine {

/// @brief Cache immutable pipelines per device on the RHI thread.
export using MetalBlitPipelines = std::unordered_map<MTL::PixelFormat, NS::SharedPtr<MTL::RenderPipelineState>>;

/// @brief Encode ordered RHI passes against the current frame and optional window target.
export [[nodiscard]] auto EncodeMetalCommands(MetalFrameContext&            Frame,
                                              std::span<const RHIPassGraph> Graphs,
                                              MetalTextureHeap&             Heap,
                                              MetalBlitPipelines&           BlitPipelines,
                                              const RHIRef<RHITexture>&     BackBuffer,
                                              MTL::Texture* Drawable) -> std::expected<void, ErrorMessage>;

} // namespace SoulEngine
