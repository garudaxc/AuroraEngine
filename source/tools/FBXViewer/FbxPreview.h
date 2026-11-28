#pragma once

#include "FbxScene.h"

namespace FbxViewer
{

int RunPreview(const std::filesystem::path& input, std::optional<Scene> scene = {});
int RenderPreview(const std::filesystem::path& input, Scene scene, bool wireframe, const std::filesystem::path& output);

} // namespace FbxViewer
