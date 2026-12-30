#include "Render/RHI/Renderer.h"

namespace Aurora
{

IRenderDevice* GRenderDevice = nullptr;
RendererType GActiveRendererType = RendererType::Vulkan;

bool IRenderDevice::Initialized()
{
    return GRenderDevice != nullptr;
}

}  // namespace Aurora
