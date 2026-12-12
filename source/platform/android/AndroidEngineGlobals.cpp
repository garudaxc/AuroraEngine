#include "Render/Renderer.h"

namespace Aurora
{

IRenderDevice* GRenderDevice = nullptr;
RendererType GActiveRendererType = RendererType::OpenGL;

bool IRenderDevice::Initialized()
{
    return GRenderDevice != nullptr;
}

}  // namespace Aurora
