#pragma once

#include "Shader/ShaderSystem/AuroraShaderDiagnostics.h"
#include "Shader/ShaderSystem/AuroraShaderDocument.h"

namespace Aurora
{

/// Parses Aurora shader asset v1 (outer DSL only; stage bodies are raw text).
AuroraShaderError AuroraParseShaderAsset(const String& source, const String& pathForErrors, AuroraShaderDocument& outDoc);

}  // namespace Aurora
