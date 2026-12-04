#include "FbxPreview.h"
#include "FbxPreviewSession.h"
#include "NamedPipe.h"

#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "Core/Log.h"
#include "DX11/DirectionalShadowDX11.h"
#include "DX11/FrameReadbackDX11.h"
#include "DX11/GuiDX11.h"
#include "DX11/HdrSceneDX11.h"
#include "DX11/SkinningPassDX11.h"
#include "DX11/StudioEnvironmentDX11.h"
#include "Render/Gui.h"
#include "PlatformWin.h"
#include "Scene/Camera.h"
#include "Scene/Input.h"
#include "DX11/ShaderProgramDX11.h"
#include "ImGuizmo.h"
#include "imgui/imgui_internal.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <iostream>
#include <limits>
#include <memory>
#include <set>
#include <string_view>
#include <tuple>

namespace FbxViewer
{
namespace
{

using namespace Aurora;
using Microsoft::WRL::ComPtr;
using nlohmann::json;

constexpr RasterizerDesc SolidRasterizer{true, CullMode::Back, FillMode::Solid};
constexpr RasterizerDesc WireRasterizer{true, CullMode::Back, FillMode::WireFrame};
// Wire pixels can sample up to one pixel away from the filled surface's depth sample.
// The DX11 renderer stores the slope bias in thousandths.
constexpr RasterizerDesc WireOverlayRasterizer{true, CullMode::Back, FillMode::WireFrame, -16, -1000};
constexpr SamplerDesc BaseColorSampler{};
constexpr const char* MaterialPresetNames[] = {"Unlit", "Lit", "PBR"};
constexpr const char* MaterialPresetShaders[] = {"preview-unlit", "preview-lit", "forward-pbr"};
constexpr std::string_view WireframeModes[] = {"off", "overlay", "only"};

using ShaderScope = ShaderScopeDX11;

std::filesystem::path AdjacentShaderPack()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;)
    {
        const auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!size)
            return {};
        if (size < path.size())
        {
            path.resize(size);
            return std::filesystem::path(path).parent_path() / L"fbxviewer.shaderpack";
        }
        path.resize(path.size() * 2);
    }
}

struct PreviewDrawView
{
    Matrix4f world;
    AABB bounds;
    Matrix4f viewProjection;
    Vector3f eye;
};

struct PreviewProgram
{
    ShaderProgramDX11 program;
    ShaderProgramDX11::Parameters view;
    ShaderProgramDX11::Parameters material;
    ShaderProgramDX11::Parameters object;
    Vector4f defaultColor{0.32f, 0.32f, 0.32f, 1.0f};
    float defaultMetallic = 0.0f;
    float defaultRoughness = 0.5f;
    ShaderProgramDX11::Parameter projection, direction, intensity, lightColor, baseColor, pattern, texture;
    ShaderProgramDX11::Parameter cameraPosition, metallic, roughness, pbrMaps, pbrChannels;
    ShaderProgramDX11::Parameter normalMap, metallicMap, roughnessMap;
    ShaderProgramDX11::Parameter world, normalTransform;
    DirectionalShadowReceiverDX11 shadow;
    bool linearHdr = false;

    bool Create(const std::shared_ptr<const ShaderAssetDX11>& asset, const char* pass,
        const CVertexFactory& factory, const StudioEnvironmentDX11& environment, std::string& error)
    {
        linearHdr = asset->pass == HdrForwardPassDX11;
        if (asset->pass != pass && !(linearHdr && std::string_view(pass) == "Forward"))
        {
            error = asset->id + ": expected " + pass + " pass";
            return false;
        }
        if (!program.Create(asset, error))
            return false;
        if (!program.Prepare(factory))
        {
            error = asset->id + ": incompatible DX11 vertex input layout";
            return false;
        }
        view = program.MakeParameters(ShaderScope::View);
        material = program.MakeParameters(ShaderScope::Material);
        object = program.MakeParameters(ShaderScope::Draw);
        if (!environment.BindLighting(program, view, material, error))
        {
            error = asset->id + ": " + error;
            return false;
        }
        projection = program.Find(ShaderScope::View, "ViewProjection");
        direction = program.Find(ShaderScope::View, "LightDirection");
        intensity = program.Find(ShaderScope::View, "LightIntensity");
        lightColor = program.Find(ShaderScope::View, "LightColor");
        cameraPosition = program.Find(ShaderScope::View, "CameraPosition");
        world = program.Find(ShaderScope::Draw, "World");
        normalTransform = program.Find(ShaderScope::Draw, "NormalTransform");
        baseColor = program.Find(ShaderScope::Material, "BaseColor");
        pattern = program.Find(ShaderScope::Material, "DisplayPattern");
        texture = program.FindResource(ShaderValueType::Texture2D, "BaseTexture");
        metallic = program.Find(ShaderScope::Material, "Metallic");
        roughness = program.Find(ShaderScope::Material, "Roughness");
        pbrMaps = program.Find(ShaderScope::Material, "PbrMaps");
        pbrChannels = program.Find(ShaderScope::Material, "PbrChannels");
        normalMap = program.FindResource(ShaderValueType::Texture2D, "NormalMap");
        metallicMap = program.FindResource(ShaderValueType::Texture2D, "MetallicMap");
        roughnessMap = program.FindResource(ShaderValueType::Texture2D, "RoughnessMap");
        if (const auto sampler = program.FindResource(ShaderValueType::Sampler, "BaseSampler"))
            material.SetSampler(sampler, &BaseColorSampler);

        const auto color = asset->materialDefaults.find("BaseColor");
        if (color != asset->materialDefaults.end() && color->second.size() == 4)
            defaultColor.Set(color->second.data());
        const auto loadFactor = [&](const char* name, float fallback) {
            const auto value = asset->materialDefaults.find(name);
            return value != asset->materialDefaults.end() && value->second.size() == 1 ? value->second[0] : fallback;
        };
        defaultMetallic = loadFactor("Metallic", defaultMetallic);
        defaultRoughness = loadFactor("Roughness", defaultRoughness);
        const PreviewShaders defaults;
        shadow.Find(program);
        if (!shadow.Apply(view, material, {}) ||
            !Assign(view, projection, Matrix4f::IDENTITY) ||
            !Assign(view, direction, Vector3f(defaults.lightDirection.data())) ||
            !Assign(view, intensity, 1.0f) ||
            !Assign(view, lightColor, Vector3f(defaults.lightColor.data())) ||
            !Assign(view, cameraPosition, Vector3f::ZERO) ||
            !Assign(object, world, Matrix4f::IDENTITY) ||
            !Assign(object, normalTransform, Matrix4f::IDENTITY) ||
            !Assign(material, baseColor, defaultColor) ||
            !Assign(material, pattern, 0.0f) || !Assign(material, metallic, defaultMetallic) ||
            !Assign(material, roughness, defaultRoughness) || !Assign(material, pbrMaps, Vector4f::ZERO) ||
            !Assign(material, pbrChannels, Vector3f::ZERO))
        {
            error = asset->id + ": incompatible parameter type for FBXViewer";
            return false;
        }
        return true;
    }

    void SetView(const PreviewDrawView& frame, const PreviewShaders& settings)
    {
        view.Set(projection, world ? frame.viewProjection : Matrix4f(frame.world) * frame.viewProjection);
        view.Set(direction, Vector3f(settings.lightDirection.data()));
        view.Set(intensity, settings.lightIntensity.value_or(1.0f));
        view.Set(lightColor, Vector3f(settings.lightColor.data()));
        view.Set(cameraPosition, frame.eye);
        object.Set(world, frame.world);
        object.Set(normalTransform, frame.world);
    }

    bool SupportsNormalMaps() const { return pbrMaps && normalMap; }

    void SetPbrMaps(const PreviewModel& model, const DrawRange& range, const Material* source, Texture* baseImage,
        bool normalMapsEnabled)
    {
        if (!pbrMaps)
            return;
        auto* normalImage = source && normalMapsEnabled && SupportsNormalMaps() ?
            model.DataTexture(source->normalMap, range.normalUv) : nullptr;
        auto* metallicImage = source ? model.DataTexture(source->metallic.texture, range.metallicUv) : nullptr;
        auto* roughnessImage = source ? model.DataTexture(source->roughness.texture, range.roughnessUv) : nullptr;
        material.SetTexture(normalMap, normalImage);
        material.SetTexture(metallicMap, metallicImage);
        material.SetTexture(roughnessMap, roughnessImage);
        material.Set(pbrMaps, Vector4f(baseImage ? 1.0f : 0.0f, normalImage ? 1.0f : 0.0f,
            metallicImage ? 1.0f : 0.0f, roughnessImage ? 1.0f : 0.0f));
        material.Set(pbrChannels, source ? Vector3f(static_cast<float>(source->metallic.texture.channel),
            static_cast<float>(source->roughness.texture.channel), source->roughness.invertTexture ? 1.0f : 0.0f)
            : Vector3f::ZERO);
        material.Set(metallic, source ? source->metallic.factor.value_or(metallicImage ? 1.0f : defaultMetallic)
            : defaultMetallic);
        material.Set(roughness, source ? source->roughness.factor.value_or(roughnessImage ? 1.0f : defaultRoughness)
            : defaultRoughness);
    }

    void SetSurface(const Vector4f& color, float displayPattern, Texture* image)
    {
        material.Set(baseColor, color);
        material.Set(pattern, displayPattern);
        material.SetTexture(texture, image);
    }

private:
    template<class T>
    static bool Assign(ShaderProgramDX11::Parameters& params, const ShaderProgramDX11::Parameter& parameter,
        const T& value)
    {
        return !parameter || params.Set(parameter, value);
    }
};

HRESULT PickFbxFile(HWND window, std::filesystem::path& path)
{
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE)
        return apartment;
    struct Cleanup
    {
        HRESULT result;
        ~Cleanup() { if (SUCCEEDED(result)) CoUninitialize(); }
    } cleanup{apartment};

    ComPtr<IFileOpenDialog> dialog;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(dialog.GetAddressOf()));
    if (FAILED(hr))
        return hr;
    FILEOPENDIALOGOPTIONS flags{};
    hr = dialog->GetOptions(&flags);
    if (FAILED(hr))
        return hr;
    hr = dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    if (FAILED(hr))
        return hr;
    const COMDLG_FILTERSPEC filter{L"FBX files", L"*.fbx"};
    hr = dialog->SetFileTypes(1, &filter);
    if (FAILED(hr))
        return hr;
    hr = dialog->Show(window);
    if (FAILED(hr))
        return hr;
    ComPtr<IShellItem> item;
    hr = dialog->GetResult(item.GetAddressOf());
    if (FAILED(hr))
        return hr;
    PWSTR filename = nullptr;
    hr = item->GetDisplayName(SIGDN_FILESYSPATH, &filename);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(filename, &CoTaskMemFree);
    if (SUCCEEDED(hr))
        path = owned.get();
    return hr;
}

const FloatCVar& InspectorFontSize()
{
    static auto& variable = GCommandSystem->RegisterFloatCVar("fbxviewer.FontSize", 18.0f, 12.0f, 32.0f);
    return variable;
}

const FloatCVar& InspectorFontCoverage()
{
    static auto& variable = GCommandSystem->RegisterFloatCVar("fbxviewer.FontRasterizerMultiply", 1.10f, 0.5f, 2.0f);
    return variable;
}

void LoadInspectorFont(float pixelSize, float coverage)
{
    auto& io = ImGui::GetIO();
    io.FontDefault = nullptr;
    io.Fonts->Clear();
    ImFontConfig config;
    config.SizePixels = pixelSize;
    config.RasterizerMultiply = coverage;
    const auto count = GetWindowsDirectoryW(nullptr, 0);
    if (count)
    {
        std::wstring windows(count, L'\0');
        const auto written = GetWindowsDirectoryW(windows.data(), count);
        if (written && written < count)
        {
            windows.resize(written);
            const auto fonts = std::filesystem::path(windows) / L"Fonts";
            for (const auto* name : {L"msyh.ttc", L"simsun.ttc"})
            {
                const auto path = fonts / name;
                std::error_code error;
                if (std::filesystem::is_regular_file(path, error) &&
                    io.Fonts->AddFontFromFileTTF(path.u8string().c_str(), pixelSize, &config,
                        io.Fonts->GetGlyphRangesChineseSimplifiedCommon()))
                    return;
            }
        }
    }
    config.OversampleH = config.OversampleV = 1;
    config.PixelSnapH = true;
    io.Fonts->AddFontDefault(&config);
}

const char* NodeName(const SceneNode& node)
{
    return node.name.empty() ? "(unnamed)" : node.name.c_str();
}

void DrawBoundsSize(const std::array<double, 3>& min, const std::array<double, 3>& max)
{
    const auto size = BoundsSize(min, max);
    ImGui::TextWrapped("Bounds (m): X %.5g / Y %.5g / Z %.5g", size[0], size[1], size[2]);
}

void DrawDirectionAvailability(const char* label, const CornerDirections& directions, std::size_t cornerCount)
{
    if (directions.validCount == 0)
        ImGui::TextWrapped("%s: missing", label);
    else if (directions.validCount < cornerCount)
        ImGui::TextWrapped("%s: missing on %zu of %zu corners", label, cornerCount - directions.validCount, cornerCount);
}

void DrawLightDirection(ImDrawList& draw, ImVec2 topLeft, float width, float height, float dpiScale,
    const Matrix4f& view, const Vector3f& direction)
{
    const ImVec2 bottomRight(topLeft.x + width, topLeft.y + height);
    draw.AddRectFilled(topLeft, bottomRight, IM_COL32(14, 19, 25, 224), 5.0f * dpiScale);
    const bool showLabel = ImGui::CalcTextSize("Light").x + 24.0f * dpiScale < width * 0.74f;
    if (showLabel)
        draw.AddText(ImVec2(topLeft.x + 8.0f * dpiScale, topLeft.y + (height - ImGui::GetFontSize()) * 0.5f),
            IM_COL32(240, 218, 172, 255), "Light");

    constexpr auto color = IM_COL32(255, 200, 108, 255);
    const ImVec2 center(topLeft.x + width * (showLabel ? 0.74f : 0.5f), topLeft.y + height * 0.5f);
    const float lineWidth = 1.7f * dpiScale;
    const double length = std::hypot(double(direction.x), double(direction.y), double(direction.z));
    if (length == 0 || !std::isfinite(length))
    {
        draw.AddCircle(center, 6.0f * dpiScale, color, 0, lineWidth);
        return;
    }

    // Lighting stores the vector toward the light. The arrow shows the light rays.
    Vector3f cameraRay;
    Vector3Rotate(cameraRay, Vector3f(float(-direction.x / length), float(-direction.y / length),
        float(-direction.z / length)), view);
    const float screenLength = std::hypot(cameraRay.x, cameraRay.y);
    if (screenLength < 0.12f)
    {
        draw.AddCircle(center, 6.0f * dpiScale, color, 0, lineWidth);
        if (cameraRay.z > 0)
            draw.AddCircleFilled(center, 2.0f * dpiScale, color);
        else
        {
            const float d = 2.5f * dpiScale;
            draw.AddLine({center.x - d, center.y - d}, {center.x + d, center.y + d}, color, lineWidth);
            draw.AddLine({center.x + d, center.y - d}, {center.x - d, center.y + d}, color, lineWidth);
        }
        return;
    }

    const float x = cameraRay.x / screenLength;
    const float y = -cameraRay.y / screenLength;
    const float radius = 12.0f * dpiScale;
    const ImVec2 tip(center.x + x * radius, center.y + y * radius);
    const ImVec2 tail(center.x - x * radius, center.y - y * radius);
    const float headLength = 6.0f * dpiScale;
    const float headWidth = 4.0f * dpiScale;
    const ImVec2 base(tip.x - x * headLength, tip.y - y * headLength);
    draw.AddLine(tail, base, color, lineWidth);
    draw.AddTriangleFilled(tip, {base.x - y * headWidth, base.y + x * headWidth},
        {base.x + y * headWidth, base.y - x * headWidth}, color);
}

void DrawReferenceAxes(int sidebar, uint width, uint height, Matrix4f view, float dpiScale,
    const Vector3f& lightDirection)
{
    const float margin = 12.0f * dpiScale;
    const float size = (std::min)({92.0f * dpiScale, width - static_cast<float>(sidebar) - 2 * margin,
                                  height - 2 * margin});
    if (size < 36.0f * dpiScale)
        return;

    const ImVec2 topLeft(width - size - margin, margin);
    const ImVec2 center(topLeft.x + size * 0.5f, topLeft.y + size * 0.5f);
    view._41 = view._42 = 0.0f;
    view._43 = -3.0f;
    const auto projection = Matrix4f::PerspectiveFovRH(0.95f, 1.0f, 0.1f, 8.0f);
    const auto cube = Matrix4f::Scale(Vector3f(0.28f, 0.28f, 0.28f));
    constexpr ImU32 colors[] = {IM_COL32(255, 102, 102, 255), IM_COL32(116, 222, 129, 255),
                               IM_COL32(108, 164, 255, 255)};
    constexpr const char* labels[] = {"X", "Y", "Z"};
    const Vector3f axes[] = {{0.86f, 0.0f, 0.0f}, {0.0f, 0.86f, 0.0f}, {0.0f, 0.0f, 0.86f}};
    ImVec2 ends[3];
    auto* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(topLeft, ImVec2(topLeft.x + size, topLeft.y + size), IM_COL32(14, 19, 25, 224), 5.0f * dpiScale);
    for (std::size_t axis = 0; axis < 3; ++axis)
    {
        const auto tip = axes[axis] * view;
        const float scale = size * 0.5f * projection._11 / -tip.z;
        ends[axis] = ImVec2(center.x + tip.x * scale, center.y - tip.y * scale);
        draw->AddLine(center, ends[axis], colors[axis], 2.0f * dpiScale);
    }
    ImGuizmo::SetDrawlist(draw);
    ImGuizmo::SetRect(topLeft.x, topLeft.y, size, size);
    ImGuizmo::DrawCubes(view.Ptr(), projection.Ptr(), cube.Ptr(), 1);
    for (std::size_t axis = 0; axis < 3; ++axis)
    {
        draw->AddCircleFilled(ends[axis], 2.6f * dpiScale, colors[axis]);
        draw->AddText(ImVec2(ends[axis].x + 4.0f * dpiScale, ends[axis].y - 8.0f * dpiScale), colors[axis], labels[axis]);
    }

    const float lightTop = topLeft.y + size + 6.0f * dpiScale;
    const float lightHeight = 36.0f * dpiScale;
    if (lightTop + lightHeight <= height - margin)
        DrawLightDirection(*draw, {topLeft.x, lightTop}, size, lightHeight, dpiScale, view, lightDirection);
}

struct DirectionVertex
{
    std::array<float, 3> position;
    VertexColor color;
};

static_assert(sizeof(DirectionVertex) == 7 * sizeof(float));

void DrawNode(const PreviewModel& model, std::size_t index, std::optional<std::uint32_t>& selection)
{
    const auto& node = model.scene.nodes[index];
    const auto& children = model.children[index];
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (selection == node.id)
        flags |= ImGuiTreeNodeFlags_Selected;
    if (children.empty())
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;

    ImGui::PushID(static_cast<int>(node.id));
    const bool expanded = ImGui::TreeNodeEx("node", flags, "%s", NodeName(node));
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
        selection = node.id;
    if (expanded && !children.empty())
    {
        for (const auto child : children)
            DrawNode(model, child, selection);
        ImGui::TreePop();
    }
    ImGui::PopID();
}

class PreviewApp : public Application, public KeyEventListener
{
public:
    PreviewApp(std::filesystem::path input, bool interactive, PreviewStyle style, PreviewShaders shaders,
        std::optional<Scene> initialScene)
        : Application("FBXViewer"), pendingPath_(std::move(input)), initialScene_(std::move(initialScene)),
          interactive_(interactive), style_(style), settings_(std::move(shaders)),
          shadowsEnabled_(settings_.ShadowsEnabled(interactive_))
    {
    }

    bool ShaderDrawFailed() const { return shaderDrawFailed_; }

    bool OnInitApp() override
    {
        const auto adjacent = AdjacentShaderPack();
        const auto pack = !settings_.pack.empty() ? settings_.pack :
            (settings_.sourceRoot.empty() && std::filesystem::exists(adjacent) ? adjacent : std::filesystem::path{});
        const auto root = settings_.sourceRoot.empty() ? std::filesystem::path(GA_FBX_SHADER_ROOT) : settings_.sourceRoot;
        const auto shadersReady = pack.empty() ? assets_.OpenSources(root, error_) : assets_.OpenPack(pack, error_);
        if (!shadersReady)
        {
            std::cerr << "error: " << error_ << '\n';
            return false;
        }
        // A legacy Shader root or pack may predate both fullscreen passes.
        if (assets_.Contains(HdrSceneDX11::SkyShaderId) || assets_.Contains(HdrSceneDX11::TonemapShaderId))
        {
            if (!environment_.Create(error_) || !hdrScene_.Create(assets_, *environment_.Radiance(), error_))
            {
                std::cerr << "error: " << error_ << '\n';
                return false;
            }
            if (!settings_.lightIntensity)
                settings_.lightIntensity = 2.5f;
        }
        skinningShader_ = assets_.Load(SkinningPassDX11::ShaderId, error_);
        if (!skinningShader_)
        {
            std::cerr << "error: " << error_ << '\n';
            return false;
        }
        auto& mesh = session_.VertexFactory();
        solid_ = LoadProgram("preview-solid", "Forward", mesh);
        if (!solid_ || !GRenderDevice->SetRasterizerState(WireRasterizer) ||
            !GRenderDevice->SetRasterizerState(SolidRasterizer))
            return false;

        if (interactive_ || style_.surface == SurfaceMode::VertexColor)
        {
            vertexColor_ = LoadProgram("preview-vertex-color", "Forward", mesh);
            if (!vertexColor_)
                return false;
        }
        if (interactive_ || style_.wireframe == WireframeMode::Overlay)
        {
            wireOverlay_ = LoadProgram("preview-wire-overlay", "Overlay", mesh);
            if (!wireOverlay_ || !GRenderDevice->SetRasterizerState(WireOverlayRasterizer))
                return false;
        }
        if (interactive_ || style_.surface == SurfaceMode::Material || style_.surface == SurfaceMode::Checker)
        {
            currentMaterial_ = LoadProgram(settings_.materialShader.empty() ? MaterialPresetShaders[materialPreset_] : settings_.materialShader,
                "Forward", mesh);
            if (!currentMaterial_)
                return false;
        }
        if (interactive_ || style_.surface == SurfaceMode::Checker)
        {
            checkerMaterial_ = LoadProgram("preview-lit", "Forward", mesh);
            if (!checkerMaterial_)
                return false;
        }

        if (initialScene_)
        {
            if (!session_.ReplaceModel(pendingPath_, std::move(*initialScene_), error_))
            {
                std::cerr << "error: " << error_ << '\n';
                return false;
            }
            initialScene_.reset();
            pendingPath_.clear();
        }
        if (!interactive_)
            return true;

        window_ = GetHWNDFromScreen(CPlatform::MainScreen);
        if (!EnableDx11Gui(CPlatform::MainScreen))
            return false;
        ImGui::GetIO().IniFilename = nullptr;
        directionFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_POSITION, 0});
        directionFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT4, Aurora::Vertex::USAGE_COLOR, 0});
        directionFactory_.mStride = sizeof(DirectionVertex);
        directions_ = LoadProgram("preview-directions", "Overlay", directionFactory_);
        if (!directions_)
            return false;
        DragAcceptFiles(window_, TRUE);
        GEventDisPatcher->AddKeyEventListener(this);
        return true;
    }

    bool HandleWindowMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message)
        {
        case WM_KEYDOWN:
            if (wParam == 'O' && (GetKeyState(VK_CONTROL) & 0x8000))
            {
                if (!(lParam & (1L << 30)))
                    openDialog_ = true;
                return true;
            }
            break;
        case WM_DROPFILES:
        {
            struct Drop
            {
                HDROP handle;
                ~Drop() { DragFinish(handle); }
            } drop{reinterpret_cast<HDROP>(wParam)};
            if (DragQueryFileW(drop.handle, 0xffffffff, nullptr, 0) != 1)
            {
                error_ = "Drop one file at a time.";
                return true;
            }
            const auto length = DragQueryFileW(drop.handle, 0, nullptr, 0);
            std::wstring file(static_cast<std::size_t>(length) + 1, L'\0');
            const auto copied = DragQueryFileW(drop.handle, 0, file.data(), length + 1);
            if (!copied)
            {
                error_ = "Could not read the dropped path.";
                return true;
            }
            file.resize(copied);
            std::filesystem::path path(std::move(file));
            const auto extension = LowerExtension(path);
            if (extension == ".fbx")
            {
                pendingPath_ = std::move(path);
                return true;
            }
            POINT point{};
            const bool inClient = DragQueryPoint(drop.handle, &point) != FALSE;
            const auto target = std::find_if(textureTargets_.begin(), textureTargets_.end(), [&](const auto& item)
            {
                return inClient && point.x >= item.min.x && point.x < item.max.x &&
                    point.y >= item.min.y && point.y < item.max.y;
            });
            if (target != textureTargets_.end())
                pendingTexture_ = TextureDrop{target->node, target->slot, target->map, std::move(path)};
            else if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".tga")
                error_ = "Drop the texture onto a target under Material slots.";
            else
                pendingPath_ = std::move(path);
            return true;
        }
        case WM_CAPTURECHANGED:
        case WM_CANCELMODE:
        case WM_KILLFOCUS:
            EndDrag();
            break;
        }
        return HandleViewportInput(window, message, wParam, lParam);
    }

    void OnUpdate(float seconds) override
    {
        if (std::exchange(openDialog_, false))
        {
            std::filesystem::path selected;
            const auto result = PickFbxFile(window_, selected);
            if (SUCCEEDED(result))
                pendingPath_ = std::move(selected);
            else if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
                error_ = "Could not open the Windows file dialog.";
        }

        if (!pendingPath_.empty())
            OpenModel(std::exchange(pendingPath_, {}));
        if (pendingTexture_)
        {
            const auto drop = std::exchange(pendingTexture_, std::nullopt);
            textureErrorNode_ = drop->node;
            textureErrorSlot_ = drop->slot;
            if (session_.SetMaterialTexture(drop->node, drop->slot, drop->map, drop->path, textureError_))
                error_.clear();
            else
                textureError_ = drop->path.filename().u8string() + ": " + textureError_;
        }
        session_.UpdateAnimation(scrubbingAnimation_ ? 0.0 : seconds);
    }

    void OnRender() override
    {
        uint width = 0, height = 0;
        GRenderDevice->GetFrameBufferSize(width, height);
        const int sidebar = interactive_ ? SidebarWidth() : 0;
        uint viewHeight = height;
        scrubbingAnimation_ = false;
        if (interactive_)
        {
            UpdateDisplayScale();
            GuiNewFrame();
            DrawInspector(sidebar, height);
            if (animationTab_ && width > static_cast<uint>(sidebar) && height > 0)
            {
                const auto toolbarHeight = static_cast<uint>(std::ceil(2.0f * ImGui::GetFrameHeightWithSpacing() +
                    2.0f * ImGui::GetStyle().WindowPadding.y));
                viewHeight -= (std::min)(viewHeight, toolbarHeight);
                DrawPlaybackControls(sidebar, width, viewHeight, height - viewHeight);
            }
            if (uvView_ && width > static_cast<uint>(sidebar) && height > 0)
                DrawUvView(sidebar, width, height);
        }
        viewport_ = {sidebar, 0, static_cast<LONG>(width), static_cast<LONG>(viewHeight)};
        GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
                            Color(0.07f, 0.09f, 0.12f, 1.0f));
        const auto* model = session_.Model();
        if (uvView_ || IsRectEmpty(&viewport_))
        {
            EndDrag();
            return;
        }

        if (model && style_.surface == SurfaceMode::Checker && style_.wireframe != WireframeMode::Only)
        {
            const auto node = SelectedNodeIndex(*model);
            const auto set = node ? ChosenUv(model->scene.nodes[*node]) : 0;
            if (!session_.SetCheckerUv(node, set, checkerError_))
                style_.surface = SurfaceMode::Solid;
        }
        if (model && model->NeedsSkinning())
            ExecuteSkinning(*model);

        GRenderDevice->SetViewport(sidebar, 0, width - sidebar, viewHeight);
        const float aspect = static_cast<float>(width - sidebar) / viewHeight;
        const auto& orbit = session_.orbit;
        const float fov = camera_.GetFov();
        const float distance = orbit.Distance(fov, aspect);
        const auto eye = orbit.Eye(distance);
        const bool useOrbitUp = orbit.axis || std::abs(orbit.elevation) > Mathf::HALF_PI - 0.01f;
        const auto up = useOrbitUp ? orbit.Axes().up : Vector3f::UNIT_Z;
        camera_.SetLookAt(eye, orbit.target, up);
        auto view = orbit.axis ? Matrix4f::LookAtRH(eye, orbit.target, up) : camera_.GetViewMatrix();
        const auto world = PreviewModelMatrix(session_.modelRotation);
        const auto bounds = model ? TransformPreviewBounds(model->displayBounds, world) : AABB{};
        const auto clip = model ? PreviewClipPlanes(bounds, view, distance) : Vector2f{0.1f, 100.0f};
        const auto projection = Matrix4f::PerspectiveFovRH(fov, aspect, clip.x, clip.y);
        const PreviewDrawView frame{world, bounds, view * projection, eye};
        auto* surface = model ? &SurfaceProgram() : nullptr;
        const bool hdrSurface = surface && surface->linearHdr;
        const bool showSky = hdrScene_ && settings_.showSky;
        if (showSky || hdrSurface)
        {
            // Reconstruct the world ray using the camera basis and perspective scale.
            const Matrix4f clipToSky(
                view._11 / projection._11, view._21 / projection._11, view._31 / projection._11, 0.0f,
                view._12 / projection._22, view._22 / projection._22, view._32 / projection._22, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f,
                -view._13, -view._23, -view._33, 1.0f);
            std::function<void()> opaque;
            if (hdrSurface)
                opaque = [&] { DrawModel(*model, frame, *surface); };
            std::string error;
            if (!hdrScene_.Draw(width, height, showSky ? &clipToSky : nullptr, settings_.exposureEv, opaque, error))
                ReportDrawFailure(error);
        }
        if (surface && !hdrSurface)
            DrawModel(*model, frame, *surface);
        if (model && style_.wireframe == WireframeMode::Overlay)
        {
            GRenderDevice->SetRasterizerState(WireOverlayRasterizer);
            wireOverlay_->SetView(frame, settings_);
            DrawTriangles(*wireOverlay_, *model, 0, model->scene.indices.size());
        }
        if (interactive_ && model)
        {
            DrawDirections(*model, frame);
            DrawReferenceAxes(sidebar, width, viewHeight, view, DpiScale(),
                Vector3f(settings_.lightDirection.data()));
        }
    }

    bool HandleViewportInput(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        POINT position{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        switch (message)
        {
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        {
            if (drag_)
                return true;
            viewportFocused_ = PtInRect(&viewport_, position) != FALSE;
            if (!viewportFocused_ || !CanStartViewportInput())
                return false;
            const auto mode = message == WM_RBUTTONDOWN ? PreviewDrag::Camera :
                message == WM_MBUTTONDOWN ? PreviewDrag::Pan :
                wParam & MK_CONTROL ? PreviewDrag::Light : PreviewDrag::Model;
            const WPARAM button = message == WM_RBUTTONDOWN ? MK_RBUTTON :
                message == WM_MBUTTONDOWN ? MK_MBUTTON : MK_LBUTTON;
            SetCapture(window);
            if (GetCapture() != window)
                return false;
            drag_ = ViewportDrag{mode, button, position};
            return true;
        }
        case WM_MOUSEMOVE:
            if (!drag_)
                return false;
            if (!(wParam & drag_->button))
            {
                EndDrag();
                return true;
            }
            ApplyPreviewDrag(drag_->mode, float(position.x - drag_->last.x), float(position.y - drag_->last.y),
                dpi_ ? DpiScale() : 1.0f, camera_.GetFov(), float(viewport_.right - viewport_.left),
                float(viewport_.bottom - viewport_.top), session_.orbit, session_.modelRotation, settings_.lightDirection);
            drag_->last = position;
            return true;
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP:
            if (!drag_)
                return false;
            if ((message == WM_LBUTTONUP && drag_->button == MK_LBUTTON) ||
                (message == WM_RBUTTONUP && drag_->button == MK_RBUTTON) ||
                (message == WM_MBUTTONUP && drag_->button == MK_MBUTTON))
                EndDrag();
            return true;
        case WM_MOUSEWHEEL:
            if (drag_)
                return true;
            if (!CanStartViewportInput() || !ScreenToClient(window, &position) || !PtInRect(&viewport_, position))
                return false;
            session_.orbit.ZoomBy(float(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA);
            return true;
        }
        return false;
    }

    void OnKeyEvent(const KeyEvent& event) override
    {
        if (event.Type != KeyEvent::KeyUp || !viewportFocused_ || !session_.Model())
            return;
        if (uvView_)
        {
            if (event.Code == KeyEvent::KEYCODE_F)
                fitUv_ = true;
            return;
        }
        if ((GetKeyState(VK_CONTROL) | GetKeyState(VK_MENU)) & 0x8000)
            return;
        if (event.Code == KeyEvent::KEYCODE_TAB)
        {
            SetWireframe(style_.wireframe == WireframeMode::Only ? previousWireframe_ : WireframeMode::Only);
            return;
        }
        constexpr std::pair<unsigned, PreviewAxis> axes[] = {
            {'F', PreviewAxis::Front}, {'B', PreviewAxis::Back}, {'T', PreviewAxis::Top},
            {'D', PreviewAxis::Bottom}, {'L', PreviewAxis::Left}, {'R', PreviewAxis::Right}
        };
        for (const auto& [key, axis] : axes)
        {
            if (event.Code == key)
            {
                EndDrag();
                session_.AlignView(axis);
                return;
            }
        }
        if (event.Code == KeyEvent::KEYCODE_HOME)
        {
            EndDrag();
            session_.orbit.Fit();
        }
    }

    void OnShutdownApp() override
    {
        EndDrag();
        if (window_)
            DragAcceptFiles(window_, FALSE);
        GEventDisPatcher->RemoveKeyEventListener(this);
        ClearDirections();
        skinningPass_.Reset();
        shadowPass_.Reset();
        session_.Clear();
        programs_.clear();
        hdrScene_.Reset();
        environment_.Reset();
    }

    NamedPipeResponse HandlePipeRequest(std::string_view command, const json& params)
    {
        if (command == "open_model")
        {
            const auto path = params.find("path");
            if (path == params.end() || !path->is_string())
                return NamedPipeError{"invalid_path", "Expected a model path string."};

            const auto& utf8 = path->get_ref<const std::string&>();
            if (utf8.empty() || utf8.find('\0') != std::string::npos)
                return NamedPipeError{"invalid_path", "Expected a nonempty model path."};

            std::error_code pathError;
            const auto absolute = std::filesystem::absolute(std::filesystem::u8path(utf8), pathError);
            if (pathError)
                return NamedPipeError{"invalid_path", pathError.message()};
            if (!OpenModel(absolute))
                return NamedPipeError{"model_load_failed", error_};
        }
        else if (command == "set_wireframe")
        {
            const auto mode = params.find("mode");
            if (mode == params.end() || !mode->is_string())
                return NamedPipeError{"invalid_mode", "Expected mode off, overlay or only."};

            const auto& requested = mode->get_ref<const std::string&>();
            const auto found = std::find(std::begin(WireframeModes), std::end(WireframeModes), requested);
            if (found == std::end(WireframeModes))
                return NamedPipeError{"invalid_mode", "Expected mode off, overlay or only."};
            SetWireframe(static_cast<WireframeMode>(found - std::begin(WireframeModes)));
        }
        else if (command != "get_state")
        {
            return NamedPipeError{"unknown_command", "Expected get_state, open_model or set_wireframe."};
        }

        const auto* model = session_.Model();
        return json{
            {"model_path", model ? json(model->path.u8string()) : json(nullptr)},
            {"wireframe", WireframeModes[static_cast<std::size_t>(style_.wireframe)]},
        };
    }

private:
    struct TextureDrop
    {
        std::size_t node;
        std::size_t slot;
        MaterialMap map;
        std::filesystem::path path;
    };

    struct TextureTarget
    {
        std::size_t node;
        std::size_t slot;
        MaterialMap map;
        ImVec2 min;
        ImVec2 max;
    };

    bool OpenModel(const std::filesystem::path& path)
    {
        pendingTexture_.reset();
        if (!session_.OpenModel(path, error_))
        {
            error_ = path.filename().u8string() + ": " + error_;
            return false;
        }

        EndDrag();
        viewportFocused_ = true;
        resetTreeScroll_ = true;
        style_ = {};
        previousWireframe_ = WireframeMode::Off;
        uvView_ = false;
        uvChoices_.clear();
        fitUv_ = true;
        checkerError_.clear();
        textureError_.clear();
        skinningError_.clear();
        ClearDirections();
        return true;
    }

    bool CanStartViewportInput() const
    {
        const auto* gui = ImGui::GetCurrentContext();
        return !uvView_ && session_.Model() && gui && !ImGui::IsAnyItemActive() && gui->OpenPopupStack.empty();
    }

    void EndDrag()
    {
        if (!drag_)
            return;
        drag_.reset();
        if (GetCapture() == window_)
            ReleaseCapture();
    }

    void SetWireframe(WireframeMode mode)
    {
        if (mode != WireframeMode::Only)
            previousWireframe_ = mode;
        style_.wireframe = mode;
    }

    PreviewProgram* LoadProgram(const std::string& id, const char* pass, const CVertexFactory& factory)
    {
        const auto cached = programs_.find(id);
        if (cached != programs_.end())
            return cached->second.get();
        auto asset = assets_.Load(id, error_);
        auto program = std::make_unique<PreviewProgram>();
        if (asset && asset->pass == HdrForwardPassDX11 && !hdrScene_)
        {
            std::cerr << "error: " << id << " requires the studio-sky and tonemap Shader assets.\n";
            return nullptr;
        }
        if (!asset || !program->Create(asset, pass, factory, environment_, error_))
        {
            std::cerr << "error: " << error_ << '\n';
            return nullptr;
        }
        auto* result = program.get();
        programs_.emplace(id, std::move(program));
        return result;
    }

    void ReportDrawFailure(const std::string& error)
    {
        if (!shaderDrawFailed_)
        {
            shaderDrawFailed_ = true;
            error_ = error;
            std::cerr << "error: " << error_ << '\n';
        }
    }

    void DrawWith(PreviewProgram& shader, const RenderOperator& op)
    {
        if (!shader.program.Draw(op, shader.view, shader.material, shader.object))
            ReportDrawFailure("Could not submit a DX11 Shader draw.");
    }

    void DrawTriangles(PreviewProgram& shader, const PreviewModel& model, std::size_t first, std::size_t count)
    {
        DrawWith(shader, ModelTriangles(model, first, count));
    }

    RenderOperator ModelTriangles(const PreviewModel& model, std::size_t first, std::size_t count)
    {
        return RenderOperator(model.Geometry(), RenderOperator::PT_TRIANGLELIST,
            0, static_cast<uint>(first), static_cast<int32>(count), &session_.VertexFactory());
    }

    void ExecuteSkinning(const PreviewModel& model)
    {
        auto* skinned = session_.MutableSkinnedGeometry();
        if (!skinned)
            return;
        std::string error;
        if (skinningPass_.Execute(skinningShader_, *skinned, model.pose.gpuBones,
            static_cast<float>(1.0 / model.radius), error))
        {
            session_.MarkSkinned();
            skinningError_.clear();
            return;
        }
        if (!error.empty() && error != skinningError_)
            GLog->Warning("Skinning pass failed: %s", error.c_str());
        skinningError_ = std::move(error);
        if (!interactive_)
            ReportDrawFailure(skinningError_);
    }

    DirectionalShadowFrameDX11 RenderShadows(const PreviewModel& model, const PreviewDrawView& view)
    {
        if (!shadowAssetLoadAttempted_)
        {
            shadowAssetLoadAttempted_ = true;
            shadowCaster_ = assets_.Load(DirectionalShadowPassDX11::CasterShaderId, shadowAssetLoadError_);
        }

        DirectionalShadowFrameDX11 frame;
        std::string error;
        if (shadowCaster_)
        {
            const ShadowCasterDraw caster{ModelTriangles(model, 0, model.scene.indices.size()), view.world};
            frame = shadowPass_.Render(shadowCaster_, view.bounds,
                Vector3f(settings_.lightDirection.data()), &caster, 1, error);
        }
        else
            error = shadowAssetLoadError_;

        if (!error.empty() && error != shadowError_)
            GLog->Warning("Shadows unavailable: %s", error.c_str());
        shadowError_ = std::move(error);
        return frame;
    }

    PreviewProgram& SurfaceProgram() const
    {
        if (style_.wireframe == WireframeMode::Only)
            return *solid_;
        if (style_.surface == SurfaceMode::Solid)
            return *solid_;
        if (style_.surface == SurfaceMode::VertexColor)
            return *vertexColor_;
        const bool checker = style_.surface == SurfaceMode::Checker;
        return *(checker && (interactive_ || currentMaterial_->pbrMaps) ? checkerMaterial_ : currentMaterial_);
    }

    void DrawModel(const PreviewModel& model, const PreviewDrawView& view, PreviewProgram& shader)
    {
        const bool wireOnly = style_.wireframe == WireframeMode::Only;
        GRenderDevice->SetRasterizerState(wireOnly ? WireRasterizer : SolidRasterizer);
        if (wireOnly || style_.surface == SurfaceMode::Solid || style_.surface == SurfaceMode::VertexColor)
        {
            shader.SetView(view, settings_);
            DrawTriangles(shader, model, 0, model.scene.indices.size());
            return;
        }

        const bool checker = style_.surface == SurfaceMode::Checker;
        const auto shadow = shadowsEnabled_ && shader.shadow ? RenderShadows(model, view) : DirectionalShadowFrameDX11{};
        shader.SetView(view, settings_);
        shader.shadow.Apply(shader.view, shader.material, shadow);
        for (const auto& range : model.scene.ranges)
        {
            Texture* texture = nullptr;
            float pattern = 0.0f;
            auto color = shader.defaultColor;
            const auto* material = checker ? nullptr : model.MaterialFor(range);
            if (checker)
            {
                const auto* set = model.CheckerUv(range.node);
                if (set && set->validCount == set->corners.size())
                    pattern = 2.0f;
            }
            else if (material)
            {
                std::copy(material->color.begin(), material->color.end(), color.Ptr());
                if (range.materialUv && material->texture.image)
                {
                    texture = model.textures[*material->texture.image].get();
                    pattern = texture ? 1.0f : 0.0f;
                }
            }
            shader.SetSurface(color, pattern, texture);
            shader.SetPbrMaps(model, range, material, texture, normalMapsEnabled_);
            DrawTriangles(shader, model, range.firstIndex, range.indexCount);
        }
    }

    std::optional<std::size_t> SelectedNodeIndex(const PreviewModel& model) const
    {
        if (session_.selectedNode)
            return model.nodeIndices.at(*session_.selectedNode);
        return {};
    }

    std::size_t ChosenUv(const SceneNode& node) const
    {
        const auto choice = uvChoices_.find(node.id);
        return choice == uvChoices_.end() ? 0 : choice->second;
    }

    void ClearDirections()
    {
        directionSelection_.reset();
        directionGeometry_.reset();
        directionCount_ = 0;
        directionError_.clear();
    }

    void UploadDirections(const PreviewModel& model, std::size_t nodeIndex, const UvSet* set)
    {
        const auto& node = model.scene.nodes[nodeIndex];
        constexpr VertexColor normalColor{0.33f, 0.65f, 1.0f, 1.0f};
        constexpr VertexColor tangentColor{1.0f, 0.28f, 0.28f, 1.0f};
        constexpr VertexColor bitangentColor{0.31f, 0.95f, 0.40f, 1.0f};
        constexpr float lineLength = 0.045f;
        constexpr auto maxVertices = (std::numeric_limits<std::int32_t>::max)() / sizeof(DirectionVertex);
        const auto cornerCount = node.triangleCount * 3;
        const auto verticesPerCorner = set ? 6u : 2u;
        if (cornerCount > maxVertices / verticesPerCorner)
        {
            directionError_ = "Selected mesh exceeds the supported direction-line buffer size.";
            return;
        }

        std::vector<DirectionVertex> vertices;
        vertices.reserve(cornerCount * verticesPerCorner);
        const auto append = [&](const auto& start, const Direction& direction, const VertexColor& color)
        {
            if (direction == Direction{})
                return;
            auto end = start;
            for (std::size_t axis = 0; axis < end.size(); ++axis)
                end[axis] += direction[axis] * lineLength;
            vertices.push_back({start, color});
            vertices.push_back({end, color});
        };
        for (std::size_t corner = 0; corner < cornerCount; ++corner)
        {
            const auto vertex = model.DisplayCorner(node.firstIndex + corner);
            const auto& start = vertex.position;
            append(start, vertex.normal, normalColor);
            if (set && !set->tangents.corners.empty())
                append(start, model.DisplayDirection(nodeIndex, corner, set->tangents.corners[corner]), tangentColor);
            if (set && !set->bitangents.corners.empty())
                append(start, model.DisplayDirection(nodeIndex, corner, set->bitangents.corners[corner]), bitangentColor);
        }
        if (vertices.empty())
            return;

        // CGeometry sizes its index stream in triples. Draw only the line-list indices.
        const auto indexTriples = (vertices.size() + 2) / 3;
        CGeometry geometry(static_cast<uint>(vertices.size()), static_cast<uint>(indexTriples));
        auto* positions = geometry.AddStream(Aurora::Vertex::USAGE_POSITION, Aurora::Vertex::TYPE_FLOAT3);
        auto* colors = geometry.AddStream(Aurora::Vertex::USAGE_COLOR, Aurora::Vertex::TYPE_FLOAT4);
        auto* indices = geometry.AddStream(Aurora::Vertex::USAGE_INDEX, Aurora::Vertex::TYPE_UINT);
        for (std::size_t i = 0; i < vertices.size(); ++i)
        {
            const auto& vertex = vertices[i];
            const auto index = static_cast<std::uint32_t>(i);
            std::memcpy(positions + i * sizeof(vertex.position), vertex.position.data(), sizeof(vertex.position));
            std::memcpy(colors + i * sizeof(vertex.color), vertex.color.data(), sizeof(vertex.color));
            std::memcpy(indices + i * sizeof(index), &index, sizeof(index));
        }
        std::memset(indices + vertices.size() * sizeof(std::uint32_t), 0,
                    (indexTriples * 3 - vertices.size()) * sizeof(std::uint32_t));
        directionGeometry_ = GRenderDevice->CreateGeometryBuffer(&geometry, &directionFactory_,
            GeometryBufferDesc{true, false});
        if (directionGeometry_)
            directionCount_ = static_cast<int32>(vertices.size());
        else
            directionError_ = "Could not upload the direction lines to DX11.";
    }

    void DrawDirections(const PreviewModel& model, const PreviewDrawView& view)
    {
        const auto index = SelectedNodeIndex(model);
        if ((!showNormals_ && !showTangentSpace_) || !index || !model.scene.nodes[*index].triangleCount)
        {
            if (directionSelection_)
                ClearDirections();
            return;
        }

        const auto& node = model.scene.nodes[*index];
        const auto uv = showTangentSpace_ && !node.uvSets.empty()
            ? std::optional<std::size_t>(ChosenUv(node)) : std::nullopt;
        const auto selection = std::make_tuple(*index, uv, model.poseRevision);
        if (directionSelection_ != selection)
        {
            ClearDirections();
            directionSelection_ = selection;
            try
            {
                UploadDirections(model, *index, uv ? &node.uvSets[*uv] : nullptr);
            }
            catch (const std::exception& error)
            {
                directionError_ = error.what();
            }
        }
        if (!directionGeometry_)
            return;

        GRenderDevice->SetRasterizerState(SolidRasterizer);
        directions_->SetView(view, settings_);
        DrawWith(*directions_, RenderOperator(directionGeometry_.get(), RenderOperator::PT_LINELIST,
            0, 0, directionCount_, &directionFactory_));
    }

    float DpiScale() const { return static_cast<float>(dpi_) / USER_DEFAULT_SCREEN_DPI; }

    void UpdateDisplayScale()
    {
        const UINT dpi = GetWindowDpi(window_);
        const float pixels = std::round(InspectorFontSize().Get() * dpi / USER_DEFAULT_SCREEN_DPI);
        const float coverage = InspectorFontCoverage().Get();
        if (dpi == dpi_ && pixels == fontPixels_ && coverage == fontCoverage_)
            return;
        if (dpi != dpi_)
        {
            dpi_ = dpi;
            auto& style = ImGui::GetStyle();
            style = ImGuiStyle{};
            style.ScaleAllSizes(DpiScale());
        }
        InvalidateDx11GuiDeviceObjects();
        LoadInspectorFont(pixels, coverage);
        fontPixels_ = pixels;
        fontCoverage_ = coverage;
    }

    int SidebarWidth() const
    {
        RECT client{};
        GetClientRect(window_, &client);
        const long preferredWidth = MulDiv(320, GetWindowDpi(window_), USER_DEFAULT_SCREEN_DPI);
        return (std::min)(preferredWidth, (client.right - client.left) * 2 / 5);
    }

    void DrawInspector(int width, uint height)
    {
        textureTargets_.clear();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width), static_cast<float>(height)));
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
        if (ImGui::Begin("FBX inspector", nullptr, flags))
        {
            if (ImGui::Button("Open FBX..."))
                openDialog_ = true;
            if (!animationTab_)
            {
                ImGui::SameLine();
                if (ImGui::Checkbox("UV Space", &uvView_))
                {
                    EndDrag();
                    fitUv_ = true;
                }
            }
            const char* surfaces[] = {"Material", "Solid", "UV Checker", "Vertex Color"};
            int surface = static_cast<int>(style_.surface);
            if (ImGui::Combo("Surface", &surface, surfaces, IM_ARRAYSIZE(surfaces)))
            {
                style_.surface = static_cast<SurfaceMode>(surface);
                checkerError_.clear();
            }
            if (!uvView_)
            {
                if (style_.surface == SurfaceMode::Material && settings_.materialShader.empty())
                {
                    int preset = materialPreset_;
                    if (ImGui::Combo("Material preset", &preset, MaterialPresetNames, IM_ARRAYSIZE(MaterialPresetNames)))
                    {
                        if (auto* shader = LoadProgram(MaterialPresetShaders[preset], "Forward", session_.VertexFactory()))
                        {
                            currentMaterial_ = shader;
                            materialPreset_ = preset;
                        }
                    }
                }
                if (style_.surface == SurfaceMode::Material && currentMaterial_->SupportsNormalMaps())
                    ImGui::Checkbox("Normal maps", &normalMapsEnabled_);
                if (hdrScene_ && ImGui::CollapsingHeader("Environment"))
                {
                    ImGui::Checkbox("Studio sky", &settings_.showSky);
                    ImGui::SliderFloat("Exposure", &settings_.exposureEv, -8.0f, 8.0f, "%.1f EV");
                    settings_.exposureEv = std::clamp(settings_.exposureEv, -8.0f, 8.0f);
                }
                if (ImGui::CollapsingHeader("Directional light"))
                {
                    ImGui::DragFloat3("Direction", settings_.lightDirection.data(), 0.02f, -1.0f, 1.0f);
                    ImGui::ColorEdit3("Light color", settings_.lightColor.data(), ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
                    for (auto& channel : settings_.lightColor)
                        channel = (std::max)(0.0f, channel);
                    auto intensity = settings_.lightIntensity.value_or(1.0f);
                    if (ImGui::DragFloat("Intensity", &intensity, 0.02f, 0.0f, 64.0f, "%.2f") && std::isfinite(intensity))
                        settings_.lightIntensity = (std::max)(0.0f, intensity);
                    ImGui::Checkbox("Shadows", &shadowsEnabled_);
                    if (shadowsEnabled_ && !shadowError_.empty())
                        ImGui::TextWrapped("Shadows unavailable. See GaEngine.log.");
                }
            }
            const char* wireframes[] = {"Off", "Overlay", "Only"};
            int wireframe = static_cast<int>(style_.wireframe);
            if (ImGui::Combo("Wireframe", &wireframe, wireframes, IM_ARRAYSIZE(wireframes)))
                SetWireframe(static_cast<WireframeMode>(wireframe));
            if (!uvView_ && session_.Model())
            {
                ImGui::Checkbox("Vertex normals", &showNormals_);
                ImGui::Checkbox("Tangent space", &showTangentSpace_);
                if (showTangentSpace_)
                    ImGui::TextWrapped("N blue / T red / B green");
            }
            if (!error_.empty())
            {
                ImGui::PushTextWrapPos();
                ImGui::TextColored(ImVec4(1.0f, 0.51f, 0.42f, 1.0f), "%s", error_.c_str());
                ImGui::PopTextWrapPos();
            }
            if (!checkerError_.empty())
                ImGui::TextWrapped("Checker UV update failed: %s", checkerError_.c_str());
            if (!uvView_ && (showNormals_ || showTangentSpace_) && !directionError_.empty())
                ImGui::TextWrapped("%s", directionError_.c_str());
            const auto* model = session_.Model();
            animationTab_ = false;
            if (ImGui::BeginTabBar("FBX inspector pages"))
            {
                if (ImGui::BeginTabItem("Model"))
                {
                    if (model)
                        DrawModelInspector(*model);
                    else
                        ImGui::TextWrapped("Open an FBX file or drop it onto this window.");
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Animations"))
                {
                    animationTab_ = true;
                    uvView_ = false;
                    DrawAnimationInspector(model);
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
        }
        ImGui::End();
    }

    void DrawAnimationInspector(const PreviewModel* model)
    {
        if (!model)
        {
            ImGui::TextWrapped("Open an FBX model to find compatible clips beside it and in animations/.");
            return;
        }
        if (!model->scene.rig)
        {
            ImGui::TextWrapped("This model has no supported skin binding.");
            for (const auto& warning : model->scene.warnings)
                ImGui::TextWrapped("%s", warning.c_str());
            return;
        }
        const auto& catalog = session_.Animations();
        if (!catalog.error.empty())
            ImGui::TextWrapped("%s", catalog.error.c_str());
        if (session_.ScanningAnimations())
            ImGui::TextUnformatted("Scanning for FBX animations...");
        else if (catalog.clips.empty())
            ImGui::TextWrapped("No compatible FBX animation clips found.");
        if (catalog.clips.empty())
            return;

        const float listHeight = (std::max)(65.0f * DpiScale(), ImGui::GetContentRegionAvail().y * 0.52f);
        if (ImGui::BeginChild("Animation list", ImVec2(0, listHeight), true))
        {
            for (std::size_t i = 0; i < catalog.clips.size(); ++i)
            {
                const auto& clip = catalog.clips[i];
                const auto label = (clip.name.empty() ? "(unnamed)" : clip.name) + " - " +
                    clip.file.filename().u8string();
                const bool selected = session_.SelectedAnimation() == i;
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick))
                {
                    session_.SelectAnimation(i);
                    if (selected && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                        session_.TogglePlayback();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s (stack %zu)", clip.file.u8string().c_str(), clip.stack + 1);
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        if (const auto selected = session_.SelectedAnimation())
        {
            const auto& clip = catalog.clips[*selected];
            ImGui::Separator();
            ImGui::TextWrapped("%s", clip.name.empty() ? "(unnamed)" : clip.name.c_str());
            ImGui::TextWrapped("Source: %s", clip.file.filename().u8string().c_str());
            ImGui::Text("Stack: %zu", clip.stack + 1);
            const auto duration = session_.AnimationReady() ? session_.AnimationDuration() : clip.duration;
            ImGui::Text("Duration: %.3f s", duration);
            ImGui::Text("Time: %.3f s", session_.AnimationTime());
            if (session_.LoadingAnimation())
                ImGui::TextUnformatted("Loading animation...");
            if (!session_.AnimationError().empty())
                ImGui::TextWrapped("%s", session_.AnimationError().c_str());
            if (!skinningError_.empty())
                ImGui::TextWrapped("%s", skinningError_.c_str());
        }
    }

    void DrawPlaybackControls(int sidebar, uint width, uint top, uint height)
    {
        ImGui::SetNextWindowPos(ImVec2(static_cast<float>(sidebar), static_cast<float>(top)));
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width - sidebar), static_cast<float>(height)));
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
        if (ImGui::Begin("Animation playback", nullptr, flags))
        {
            const bool ready = session_.AnimationReady();
            ImGui::PushItemFlag(ImGuiItemFlags_Disabled, !ready);
            if (!ready)
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
            if (ImGui::Button(session_.AnimationPlaying() ? "Pause" : "Play") && ready)
                session_.TogglePlayback();
            ImGui::SameLine();
            if (ImGui::Button("Play from start") && ready)
                session_.RestartAnimation();
            ImGui::SameLine();
            auto loop = session_.AnimationLoop();
            if (ImGui::Checkbox("Loop", &loop) && ready)
                session_.SetAnimationLoop(loop);
            if (!ready)
                ImGui::PopStyleVar();
            ImGui::PopItemFlag();

            auto time = session_.AnimationTime();
            const auto duration = session_.AnimationDuration();
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            if (ready)
                ImGui::Text("%.2f / %.2f s", time, duration);
            else
                ImGui::TextDisabled("%s", session_.LoadingAnimation() ? "Loading animation..." : "Select an animation");

            constexpr double start = 0.0;
            const bool seekable = ready && duration > start;
            ImGui::PushItemFlag(ImGuiItemFlags_Disabled, !seekable);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderScalar("##Animation time", ImGuiDataType_Double, &time, &start, &duration, "") && seekable)
                session_.SeekAnimation(time);
            scrubbingAnimation_ = seekable && ImGui::IsItemActive();
            ImGui::PopItemFlag();
        }
        ImGui::End();
    }

    void DrawModelInspector(const PreviewModel& model)
    {
        const auto filename = model.path.filename().u8string();
        ImGui::TextWrapped("%s", filename.c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", model.path.u8string().c_str());
        ImGui::Text("Meshes: %zu   Instances: %zu", model.scene.meshCount, model.scene.meshInstanceCount);
        ImGui::Text("Triangles: %zu", model.scene.indices.size() / 3);
        ImGui::Text("Source vertices: %zu   UV sets: %zu", model.scene.sourceVertexCount, model.scene.uvSetCount);
        DrawBoundsSize(model.scene.boundsMin, model.scene.boundsMax);
        ImGui::Separator();
        const auto previousNode = session_.selectedNode;
        ImGui::TextUnformatted("Nodes");
        if (session_.selectedNode)
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear selection"))
                session_.selectedNode.reset();
        }
        ImGui::PushID(&model);
        const float treeHeight = (std::max)(50.0f * DpiScale(), ImGui::GetContentRegionAvail().y * 0.4f);
        if (ImGui::BeginChild("nodes", ImVec2(0, treeHeight), true))
        {
            if (std::exchange(resetTreeScroll_, false))
                ImGui::SetScrollY(0);
            for (const auto root : model.roots)
                DrawNode(model, root, session_.selectedNode);
        }
        ImGui::EndChild();
        ImGui::PopID();
        if (previousNode != session_.selectedNode)
            fitUv_ = true;

        if (const auto index = SelectedNodeIndex(model))
        {
            const auto& node = model.scene.nodes[*index];
            ImGui::TextWrapped("Node: %s", NodeName(node));
            const char* parentName = node.parent
                ? NodeName(model.scene.nodes[model.nodeIndices.at(*node.parent)]) : "(root)";
            ImGui::TextWrapped("Parent: %s", parentName);
            const char* mesh = !node.meshId ? "(none)" : node.meshName.empty() ? "(unnamed)" : node.meshName.c_str();
            ImGui::TextWrapped("Mesh: %s", mesh);
            ImGui::Text("Triangles: %zu", node.triangleCount);
            if (node.meshId)
            {
                ImGui::Text("Source vertices: %zu   UV sets: %zu", node.sourceVertexCount, node.uvSets.size());
                if (node.triangleCount)
                    DrawBoundsSize(node.boundsMin, node.boundsMax);
                else
                    ImGui::TextUnformatted("Bounds: no triangles");
            }
            DrawNodeUv(node);
            if (style_.surface == SurfaceMode::VertexColor && style_.wireframe != WireframeMode::Only && node.triangleCount)
                ImGui::Text("Vertex colors: %zu / %zu corners", node.validColorCount, node.triangleCount * 3);
            DrawNodeMaterials(model, *index);
        }
        else
            ImGui::TextUnformatted("Select a node to view its properties.");
    }

    void DrawNodeUv(const SceneNode& node)
    {
        if (node.uvSets.empty())
        {
            if (node.meshId)
            {
                ImGui::TextUnformatted("No UV sets.");
                if (!uvView_ && showTangentSpace_ && node.triangleCount)
                    ImGui::TextUnformatted("Tangent and bitangent: missing");
            }
            return;
        }
        const auto choice = ChosenUv(node);
        const auto label = [](const UvSet& set) { return set.name.empty() ? "(unnamed)" : set.name.c_str(); };
        if (ImGui::BeginCombo("UV set", label(node.uvSets[choice])))
        {
            for (std::size_t i = 0; i < node.uvSets.size(); ++i)
            {
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Selectable(label(node.uvSets[i]), i == choice))
                {
                    uvChoices_[node.id] = i;
                    fitUv_ = true;
                }
                if (i == choice)
                    ImGui::SetItemDefaultFocus();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        const auto& set = node.uvSets[ChosenUv(node)];
        if (set.validCount != set.corners.size())
            ImGui::TextWrapped("UV corners: %zu / %zu valid", set.validCount, set.corners.size());
        if (set.validCount)
            ImGui::TextWrapped("U %.4g to %.4g, V %.4g to %.4g", set.min[0], set.max[0], set.min[1], set.max[1]);
        if (!uvView_ && showTangentSpace_ && node.triangleCount)
        {
            DrawDirectionAvailability("Tangent", set.tangents, set.corners.size());
            DrawDirectionAvailability("Bitangent", set.bitangents, set.corners.size());
        }
    }

    void DrawTextureTarget(std::size_t node, std::size_t slot, MaterialMap map, const char* label,
                           const TextureReference& texture)
    {
        ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight()));
        if (ImGui::IsItemVisible())
        {
            auto* draw = ImGui::GetWindowDrawList();
            const auto min = ImGui::GetItemRectMin();
            const auto max = ImGui::GetItemRectMax();
            const auto clipMin = draw->GetClipRectMin();
            const auto clipMax = draw->GetClipRectMax();
            textureTargets_.push_back({node, slot, map,
                {(std::max)(min.x, clipMin.x), (std::max)(min.y, clipMin.y)},
                {(std::min)(max.x, clipMax.x), (std::min)(max.y, clipMax.y)}});
            const auto& style = ImGui::GetStyle();
            draw->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_FrameBg), style.FrameRounding);
            draw->AddRect(min, max, ImGui::GetColorU32(ImGuiCol_Border), style.FrameRounding);
            draw->AddText(ImVec2(min.x + style.FramePadding.x, min.y + style.FramePadding.y),
                ImGui::GetColorU32(ImGuiCol_Text), label);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("PNG, JPEG or TGA");
        }
        if (map != MaterialMap::BaseColor && !texture.original.empty())
            ImGui::TextWrapped("%s (%s)", texture.original.c_str(), texture.status);
    }

    void DrawNodeMaterials(const PreviewModel& model, std::size_t index)
    {
        const auto& node = model.scene.nodes[index];
        if (node.materialSlots.empty())
            return;
        ImGui::Separator();
        ImGui::Text("Material slots (%zu)", node.materialSlots.size());
        ImGui::PushID(static_cast<int>(node.id));
        for (std::size_t slot = 0; slot < node.materialSlots.size(); ++slot)
        {
            if (!node.materialSlots[slot])
                continue;
            const auto& material = model.scene.materials[*node.materialSlots[slot]];
            ImGui::PushID(static_cast<int>(slot));
            if (ImGui::TreeNode("slot", "%zu  %s", slot, material.name.empty() ? "(unnamed)" : material.name.c_str()))
            {
                const auto& texture = material.texture;
                const auto& normalMap = material.normalMap;
                std::set<std::string_view> baseUvIssues, normalUvIssues;
                std::optional<std::size_t> normalUv;
                bool baseFallback = false;
                bool assigned = false;
                const auto& ranges = model.scene.ranges;
                const auto first = std::lower_bound(ranges.begin(), ranges.end(), index,
                    [](const DrawRange& range, std::size_t node) { return range.node < node; });
                for (auto range = first; range != ranges.end() && range->node == index; ++range)
                {
                    if (range->materialSlot != slot)
                        continue;
                    assigned = true;
                    baseFallback |= !range->materialUv || !texture.image;
                    if (range->uvIssue)
                        baseUvIssues.emplace(range->uvIssue);
                    if (range->normalUv.issue)
                        normalUvIssues.emplace(range->normalUv.issue);
                    if (model.DataTexture(normalMap, range->normalUv))
                        normalUv = range->normalUv.index;
                }
                ImGui::Text("Base color %.3f  %.3f  %.3f", material.color[0], material.color[1], material.color[2]);
                DrawTextureTarget(index, slot, MaterialMap::BaseColor, "Drop base-color map", texture);
                DrawTextureTarget(index, slot, MaterialMap::Normal, "Drop normal map", normalMap);
                if (std::string_view(normalMap.status) != "none")
                {
                    if (!normalMap.image && normalMap.original.empty())
                        ImGui::TextWrapped("Normal map unavailable (%s).", normalMap.status);
                    else if (normalMap.image)
                    {
                        if (uvView_ || style_.surface != SurfaceMode::Material)
                            ImGui::TextWrapped("Open the 3D material view to preview the normal map.");
                        else if (style_.wireframe == WireframeMode::Only)
                            ImGui::TextWrapped("Set Wireframe to Off or Overlay to preview the normal map.");
                        else if (!currentMaterial_->SupportsNormalMaps())
                            ImGui::TextWrapped("Use a PBR shader to preview the normal map.");
                        else if (!normalMapsEnabled_)
                            ImGui::TextWrapped("Normal maps are turned off.");
                        else if (normalUv)
                        {
                            const auto& name = node.uvSets[*normalUv].name;
                            ImGui::TextWrapped("Normal map UV %zu (%s).", *normalUv + 1, name.empty() ? "unnamed" : name.c_str());
                        }
                        for (const auto issue : normalUvIssues)
                            ImGui::TextWrapped("Normal map UV issue (%s).", issue.data());
                    }
                }
                DrawTextureTarget(index, slot, MaterialMap::Metallic, "Drop metallic map", material.metallic.texture);
                DrawTextureTarget(index, slot, MaterialMap::Roughness, "Drop roughness map", material.roughness.texture);
                if (!currentMaterial_->pbrMaps)
                    ImGui::TextWrapped("Normal, metallic and roughness maps use PBR.");
                if (!textureError_.empty() && textureErrorNode_ == index && textureErrorSlot_ == slot)
                {
                    ImGui::PushTextWrapPos();
                    ImGui::TextColored(ImVec4(1.0f, 0.51f, 0.42f, 1.0f), "%s", textureError_.c_str());
                    ImGui::PopTextWrapPos();
                }
                if (std::string_view(texture.status) == "none")
                    ImGui::TextUnformatted("No base-color texture.");
                else
                {
                    ImGui::TextWrapped("Texture: %s (%s)", texture.original.c_str(), texture.status);
                    ImGui::TextWrapped("Texture UV: %s", texture.uvSet.empty() ? "(first set)" : texture.uvSet.c_str());
                    if (!texture.resolved.empty())
                        ImGui::TextWrapped("Found: %s", texture.resolved.u8string().c_str());
                    for (const auto& path : texture.attempted)
                        ImGui::TextWrapped("Tried: %s", path.u8string().c_str());
                    for (const auto issue : baseUvIssues)
                        ImGui::TextWrapped("UV issue: %s", issue.data());
                    if (assigned && baseFallback)
                        ImGui::TextWrapped("Affected faces use the base color.");
                }
                if (!assigned)
                    ImGui::TextUnformatted("No triangles use this slot.");
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        ImGui::PopID();
    }

    void DrawUvView(int sidebar, uint width, uint height)
    {
        ImGui::SetNextWindowPos(ImVec2(static_cast<float>(sidebar), 0));
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width - sidebar), static_cast<float>(height)));
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
            ImGuiWindowFlags_NoScrollWithMouse;
        if (ImGui::Begin("UV Space", nullptr, flags))
        {
            const auto* model = session_.Model();
            const auto index = model ? SelectedNodeIndex(*model) : std::nullopt;
            if (!index)
                ImGui::TextUnformatted("Select a mesh node with UVs.");
            else
            {
                const auto& node = model->scene.nodes[*index];
                if (node.uvSets.empty())
                    ImGui::TextWrapped("%s has no UV sets.", NodeName(node));
                else
                {
                    const auto& set = node.uvSets[ChosenUv(node)];
                    if (ImGui::Button("Fit UV"))
                        fitUv_ = true;
                    ImGui::SameLine();
                    ImGui::TextWrapped("%s / %s", NodeName(node), set.name.empty() ? "(unnamed)" : set.name.c_str());
                    if (set.validCount)
                        DrawUvCanvas(set);
                    else
                        ImGui::TextUnformatted("This UV set has no valid coordinates.");
                }
            }
        }
        ImGui::End();
    }

    void DrawUvCanvas(const UvSet& set)
    {
        const auto size = ImGui::GetContentRegionAvail();
        const float dpiScale = DpiScale();
        if (size.x < 8.0f * dpiScale || size.y < 8.0f * dpiScale)
            return;
        const auto origin = ImGui::GetCursorScreenPos();
        const ImVec2 end(origin.x + size.x, origin.y + size.y);
        const ImVec2 midpoint(origin.x + size.x * 0.5f, origin.y + size.y * 0.5f);
        ImGui::InvisibleButton("UV canvas", size);
        if (fitUv_ || size.x != uvCanvasSize_.x || size.y != uvCanvasSize_.y)
        {
            const double left = (std::min)(static_cast<double>(set.min[0]), 0.0);
            const double bottom = (std::min)(static_cast<double>(set.min[1]), 0.0);
            const double right = (std::max)(static_cast<double>(set.max[0]), 1.0);
            const double top = (std::max)(static_cast<double>(set.max[1]), 1.0);
            uvCenter_ = {(left + right) * 0.5, (bottom + top) * 0.5};
            uvScale_ = uvFitScale_ = 0.85 * (std::min)(size.x / (right - left), size.y / (top - bottom));
            uvCanvasSize_ = size;
            fitUv_ = false;
        }
        const auto& mouse = ImGui::GetIO();
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0))
        {
            uvCenter_[0] -= mouse.MouseDelta.x / uvScale_;
            uvCenter_[1] += mouse.MouseDelta.y / uvScale_;
        }
        if (ImGui::IsItemHovered() && mouse.MouseWheel != 0.0f)
        {
            const double old = uvScale_;
            uvScale_ = std::clamp(old * std::pow(1.22, mouse.MouseWheel), uvFitScale_ * 0.05, uvFitScale_ * 256.0);
            const double shift = 1.0 / old - 1.0 / uvScale_;
            uvCenter_[0] += (mouse.MousePos.x - midpoint.x) * shift;
            uvCenter_[1] -= (mouse.MousePos.y - midpoint.y) * shift;
        }
        const auto point = [&](const Uv& uv)
        {
            return ImVec2(static_cast<float>(midpoint.x + (uv[0] - uvCenter_[0]) * uvScale_),
                          static_cast<float>(midpoint.y - (uv[1] - uvCenter_[1]) * uvScale_));
        };
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(origin, end, IM_COL32(17, 22, 31, 255));
        draw->PushClipRect(origin, end, true);
        const auto zero = point({0.0f, 0.0f});
        const auto one = point({1.0f, 1.0f});
        draw->AddLine(ImVec2(origin.x, zero.y), ImVec2(end.x, zero.y), IM_COL32(163, 94, 94, 255), dpiScale);
        draw->AddLine(ImVec2(zero.x, origin.y), ImVec2(zero.x, end.y), IM_COL32(87, 149, 110, 255), dpiScale);
        draw->AddRect(ImVec2(zero.x, one.y), ImVec2(one.x, zero.y), IM_COL32(148, 153, 165, 255), 0.0f, 0, dpiScale);
        const ImVec2 labelOffset(5.0f * dpiScale, 2.0f * dpiScale);
        draw->AddText(ImVec2(zero.x + labelOffset.x, zero.y + labelOffset.y), IM_COL32(193, 198, 210, 255), "(0, 0)");
        draw->AddText(ImVec2(one.x + labelOffset.x, one.y + labelOffset.y), IM_COL32(193, 198, 210, 255), "(1, 1)");
        draw->AddText(ImVec2(end.x - 19.0f * dpiScale, zero.y + labelOffset.y), IM_COL32(213, 141, 141, 255), "U");
        draw->AddText(ImVec2(zero.x + labelOffset.x, origin.y + labelOffset.y), IM_COL32(135, 199, 150, 255), "V");

        for (std::size_t i = 0; i + 2 < set.corners.size(); i += 3)
        {
            if (!set.corners[i] || !set.corners[i + 1] || !set.corners[i + 2])
                continue;
            const auto a = point(*set.corners[i]);
            const auto b = point(*set.corners[i + 1]);
            const auto c = point(*set.corners[i + 2]);
            if ((std::max)({a.x, b.x, c.x}) < origin.x || (std::min)({a.x, b.x, c.x}) > end.x ||
                (std::max)({a.y, b.y, c.y}) < origin.y || (std::min)({a.y, b.y, c.y}) > end.y)
                continue;
            constexpr auto color = IM_COL32(94, 211, 249, 230);
            draw->AddLine(a, b, color, 1.5f * dpiScale);
            draw->AddLine(b, c, color, 1.5f * dpiScale);
            draw->AddLine(c, a, color, 1.5f * dpiScale);
        }
        draw->PopClipRect();
    }

    struct ViewportDrag
    {
        PreviewDrag mode;
        WPARAM button;
        POINT last;
    };

    std::filesystem::path pendingPath_;
    std::optional<Scene> initialScene_;
    const bool interactive_;
    PreviewStyle style_;
    WireframeMode previousWireframe_ = WireframeMode::Off;
    bool normalMapsEnabled_ = true;
    bool showNormals_ = false;
    bool showTangentSpace_ = false;
    bool uvView_ = false;
    bool animationTab_ = false;
    bool scrubbingAnimation_ = false;
    RECT viewport_{};
    bool fitUv_ = true;
    std::array<double, 2> uvCenter_{};
    double uvScale_ = 1.0;
    double uvFitScale_ = 1.0;
    ImVec2 uvCanvasSize_{};
    std::unordered_map<std::uint32_t, std::size_t> uvChoices_;
    bool openDialog_ = false;
    std::optional<ViewportDrag> drag_;
    bool viewportFocused_ = true;
    bool resetTreeScroll_ = false;
    std::string error_;
    std::string checkerError_;
    std::string directionError_;
    std::string textureError_;
    std::size_t textureErrorNode_ = 0;
    std::size_t textureErrorSlot_ = 0;
    std::vector<TextureTarget> textureTargets_;
    std::optional<TextureDrop> pendingTexture_;
    HWND window_ = nullptr;
    UINT dpi_ = 0;
    float fontPixels_ = 0.0f;
    float fontCoverage_ = 0.0f;
    PreviewSession session_;
    Camera camera_;
    ShaderAssetsDX11 assets_;
    StudioEnvironmentDX11 environment_;
    HdrSceneDX11 hdrScene_;
    SkinningPassDX11 skinningPass_;
    std::shared_ptr<const ShaderAssetDX11> skinningShader_;
    std::string skinningError_;
    DirectionalShadowPassDX11 shadowPass_;
    std::shared_ptr<const ShaderAssetDX11> shadowCaster_;
    bool shadowAssetLoadAttempted_ = false;
    std::string shadowAssetLoadError_;
    std::string shadowError_;
    std::unordered_map<std::string, std::unique_ptr<PreviewProgram>> programs_;
    PreviewProgram* solid_ = nullptr;
    PreviewProgram* vertexColor_ = nullptr;
    PreviewProgram* wireOverlay_ = nullptr;
    PreviewProgram* currentMaterial_ = nullptr;
    PreviewProgram* checkerMaterial_ = nullptr;
    PreviewProgram* directions_ = nullptr;
    PreviewShaders settings_;
    bool shadowsEnabled_;
    bool shaderDrawFailed_ = false;
    int materialPreset_ = 2;
    CVertexFactory directionFactory_;
    std::unique_ptr<CGPUGeometryBuffer> directionGeometry_;
    std::optional<std::tuple<std::size_t, std::optional<std::size_t>, std::uint64_t>> directionSelection_;
    int32 directionCount_ = 0;
};

HRESULT SavePng(Dx11Frame& image, const std::filesystem::path& output)
{
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE)
        return init;
    struct ComScope
    {
        HRESULT result;
        ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); }
    } com{init};

    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(factory.GetAddressOf()));
    if (FAILED(hr)) return hr;
    ComPtr<IWICStream> stream;
    hr = factory->CreateStream(stream.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = stream->InitializeFromFilename(output.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) return hr;

    ComPtr<IWICBitmapEncoder> encoder;
    hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmapFrameEncode> frame;
    hr = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
    if (FAILED(hr)) return hr;
    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) return hr;
    hr = frame->SetSize(image.width, image.height);
    if (FAILED(hr)) return hr;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&format);
    if (FAILED(hr)) return hr;
    if (format != GUID_WICPixelFormat32bppBGRA) return WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;

    for (std::size_t i = 0; i < image.rgba.size(); i += 4)
        std::swap(image.rgba[i], image.rgba[i + 2]);
    hr = frame->WritePixels(image.height, image.width * 4, static_cast<UINT>(image.rgba.size()), image.rgba.data());
    if (FAILED(hr)) return hr;
    hr = frame->Commit();
    if (FAILED(hr)) return hr;
    return encoder->Commit();
}

} // namespace

void RegisterPreviewCVars()
{
    InspectorFontSize();
    InspectorFontCoverage();
}

int RunPreview(const std::filesystem::path& input, PreviewShaders shaders, std::optional<Scene> scene,
    std::wstring_view pipeName)
{
    PreviewApp app(input, true, {}, std::move(shaders), std::move(scene));
    WindowsApplicationOptions options;
    options.title = L"FBXViewer";
    options.perMonitorDpi = true;
    NamedPipeOptions pipe;
    if (!pipeName.empty())
    {
        pipe.name = pipeName;
        pipe.handleRequest = [&](std::string_view command, const json& params)
        {
            return app.HandlePipeRequest(command, params);
        };
        options.namedPipe = &pipe;
    }
    options.handleMessage = [&](HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        return app.HandleWindowMessage(window, message, wParam, lParam);
    };
    if (RunWindowsApplication("", options) == 0)
        return 0;
    std::cerr << "error: preview startup or rendering failed. See GaEngine.log for diagnostics.\n";
    return 4;
}

int RenderPreview(const std::filesystem::path& input, Scene scene, PreviewStyle style,
    PreviewShaders shaders, const std::filesystem::path& output)
{
    PreviewApp app(input, false, style, std::move(shaders), std::move(scene));
    WindowsApplicationOptions options;
    options.title = L"FBXViewer";
    constexpr int renderFailure = 4;
    constexpr int outputFailure = 5;
    int failure = renderFailure;
    options.width = 1280;
    options.height = 720;
    options.captureFrame = [&]()
    {
        if (app.ShaderDrawFailed())
            return false;
        Dx11Frame frame;
        if (!ReadDx11Frame(frame))
        {
            std::cerr << "error: DX11 back buffer readback failed\n";
            return false;
        }
        const HRESULT hr = SavePng(frame, output);
        if (FAILED(hr))
        {
            failure = outputFailure;
            std::cerr << "error: PNG output failed (0x" << std::hex << static_cast<unsigned long>(hr) << ")\n";
            return false;
        }
        return true;
    };

    if (RunWindowsApplication("", options) == 0)
        return 0;
    if (failure == renderFailure)
        std::cerr << "error: DX11 preview failed. See GaEngine.log for backend diagnostics.\n";
    return failure;
}

} // namespace FbxViewer
