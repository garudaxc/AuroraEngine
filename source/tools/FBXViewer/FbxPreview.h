#pragma once

#include "FbxScene.h"

namespace FbxViewer
{

enum class PreviewMode { Material, Solid, Wireframe, Checker };

int RunPreview(const std::filesystem::path& input, std::optional<Scene> scene = {});
int RenderPreview(const std::filesystem::path& input, Scene scene, PreviewMode mode, const std::filesystem::path& output);

} // namespace FbxViewer
