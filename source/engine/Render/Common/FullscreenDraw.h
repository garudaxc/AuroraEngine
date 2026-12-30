#pragma once

#include "Render/RHI/Renderer.h"
#include "Shader/ShaderProgram.h"

namespace Aurora
{

struct FullscreenTriangle
{
    CVertexFactory factory;
    std::unique_ptr<CGPUGeometryBuffer> geometry;

    bool Create(std::string& error);
};

struct FullscreenProgram
{
    ShaderProgram program;
    ShaderProgram::Parameters view, material, object;

    bool Create(IShaderAssetLibrary& assets, const char* id, const FullscreenTriangle& triangle, std::string& error);
    bool Draw(FullscreenTriangle& triangle);
};

} // namespace Aurora
