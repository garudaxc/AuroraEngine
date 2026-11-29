#pragma once

#include "FbxScene.h"

namespace FbxViewer
{

enum class SurfaceMode { Material, Solid, Checker, VertexColor };
enum class WireframeMode { Off, Overlay, Only };

struct PreviewStyle
{
    SurfaceMode surface = SurfaceMode::Material;
    WireframeMode wireframe = WireframeMode::Off;
};

int RunPreview(const std::filesystem::path& input, std::optional<Scene> scene = {});
int RenderPreview(const std::filesystem::path& input, Scene scene, PreviewStyle style, const std::filesystem::path& output);

} // namespace FbxViewer
