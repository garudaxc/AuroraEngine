#pragma once

#include "FbxScene.h"
#include "Render/PostProcess/BloomPass.h"
#include "Render/RHI/Renderer.h"

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Aurora
{
enum class AgentMode : std::uint8_t;
struct FramePixels;
}

namespace FbxViewer
{

enum class SurfaceMode { Material, Solid, Checker, VertexColor };
enum class WireframeMode { Off, Overlay, Only };

struct PreviewStyle
{
    SurfaceMode surface = SurfaceMode::Material;
    WireframeMode wireframe = WireframeMode::Off;
};

struct PreviewShaders
{
    std::filesystem::path sourceRoot;
    std::filesystem::path pack;
    std::string materialShader;
    std::vector<std::filesystem::path> texturePresets;
    std::array<float, 3> lightDirection{0.5f, -0.7f, 1.0f};
    std::array<float, 3> lightColor{1.0f, 1.0f, 1.0f};
    std::optional<float> lightIntensity;
    float exposureEv = 0.0f;
    bool showSky = true;
    bool fxaa = true;
    Aurora::BloomSettings bloom{};
    std::optional<bool> bloomOverride;
    std::optional<bool> shadows;

    bool ShadowsEnabled(bool interactive) const { return shadows.value_or(interactive); }
};

void RegisterPreviewCVars();

#if defined(_WIN32)
std::filesystem::path ExecutableDirectory();
bool SavePreviewPng(Aurora::FramePixels& image, const std::filesystem::path& output, std::string& error);
int RunPreview(const std::filesystem::path& input, PreviewShaders shaders, Aurora::RendererType renderer,
    std::optional<Scene> scene = {},
    std::wstring_view pipeName = {},
    bool headless = false,
    bool agentReadOnly = false,
    const std::filesystem::path& startupProfile = {},
    bool exitAfterFirstFrame = false);
int RenderPreview(const std::filesystem::path& input, Scene scene, PreviewStyle style,
    PreviewShaders shaders, Aurora::RendererType renderer, const std::filesystem::path& output,
    const std::filesystem::path& startupProfile = {});
#endif

} // namespace FbxViewer
