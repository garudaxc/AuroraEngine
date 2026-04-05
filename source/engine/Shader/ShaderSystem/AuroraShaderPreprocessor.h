#pragma once

#include "Shader/ShaderSystem/AuroraShaderDiagnostics.h"
#include "Core/stdheader.h"

namespace Aurora
{

struct AuroraPreprocessorOptions
{
    /// Extra `#define` pairs applied before processing (e.g. platform / API selection).
    Array<pair<String, String>> defines;

    /// Directory of the file being processed first (used for relative `#include "..."`).
    String mainFileDirectory;

    /// Additional include roots (e.g. `GPlatform->GetShaderFilePath()`), tried after relative path.
    Array<String> includeRoots;
};

/// C-style preprocessor subset: `#define`, `#undef`, `#ifdef`/`#ifndef`/`#else`/`#endif`,
/// `#if defined(NAME)` (single predicate), `#include "file"`.
String AuroraPreprocessShaderSource(const String& source, const AuroraPreprocessorOptions& opts, AuroraShaderError& err);

}  // namespace Aurora
