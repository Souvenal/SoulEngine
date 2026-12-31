export module RHIMetal;

import RHIMetal.RenderDevice;
import RHI;

namespace SoulEngine {

/// @brief Register Metal when the backend module loads.
RHIBackendFactory::AutoRegistrar<MetalRenderDevice> RegMetal{"Metal"};

} // namespace SoulEngine
