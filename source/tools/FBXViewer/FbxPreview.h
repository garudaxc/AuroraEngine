#pragma once

#include "FbxScene.h"

namespace FbxViewer
{

// An empty output path opens the interactive window.
int RunPreview(const Scene& scene, bool wireframe, const std::filesystem::path& output);

} // namespace FbxViewer
