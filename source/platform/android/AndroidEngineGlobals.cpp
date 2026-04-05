#include "Render/Renderer.h"
#include "Resource/FileSystem.h"

namespace Aurora
{

IRenderDevice* GRenderDevice = nullptr;
RendererType GActiveRendererType = RendererType::OpenGL;

// 完整引擎接入前由 FileSystem.cpp 提供；此处避免 OpenGLShaderLibrary 等在链接阶段引用未定义符号。
FileSystem* GFileSys = nullptr;

bool IRenderDevice::Initialized()
{
    return GRenderDevice != nullptr;
}

}  // namespace Aurora
