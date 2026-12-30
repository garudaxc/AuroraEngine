#pragma once

#include "Render/RHI/Renderer.h"

#include <GLES3/gl31.h>

namespace Aurora
{

class GPUShaderObjectGLES final : public GPUShaderObject
{
public:
    GLuint program = 0;
};

}  // namespace Aurora
