#pragma once

#include "Shader/ShaderSystem/AuroraShaderDiagnostics.h"
#include "Shader/ShaderSystem/AuroraShaderDocument.h"
#include "Render/RHI/Renderer.h"

namespace Aurora
{

class CShaderParameterContainer;

struct AuroraLoadedShaderStages
{
    String vertexSource;
    String pixelSource;
    AuroraShaderDocument document;
};

/// Read and parse `.aurashader` (or text buffer), run preprocessor, select API blocks for `renderer`.
AuroraShaderError AuroraLoadShaderAssetFromFile(const String& path, RendererType renderer, AuroraLoadedShaderStages& out);

/// Apply parsed `Properties` defaults to parameters that exist on the container (names match GLSL uniforms).
void AuroraApplyPropertyDefaults(CShaderParameterContainer& container, const vector<AuroraShaderProperty>& properties);

}  // namespace Aurora
