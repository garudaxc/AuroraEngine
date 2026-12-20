#include "DigitalHumanModel.h"
#include "DigitalHumanRenderer.h"
#include "DigitalHumanSession.h"
#include "DigitalHumanUi.h"
#include "PortraitCamera.h"

#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "PlatformWin.h"
#include "Render/FrameReadback.h"
#include "Render/Gui.h"
#include "Render/Renderer.h"
#include "Shader/ShaderAsset.h"
#include "System/Platform.h"
#include "imgui.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

namespace
{
using namespace Aurora;
using namespace DigitalHuman;
namespace fs = std::filesystem;

struct Options
{
    RendererType renderer = RendererType::Vulkan;
    bool smoke = false;
    unsigned width = 1280;
    unsigned height = 720;
    fs::path assetPath;
    fs::path renderPath;
    CameraPreset cameraPreset = CameraPreset::Bust;
    PortraitLightPreset lightPreset = PortraitLightPreset::Rembrandt;
    DebugViewMode debugView = DebugViewMode::Lit;

    bool Offscreen() const { return smoke || !renderPath.empty(); }
};

fs::path ResolveFirstExisting(std::initializer_list<fs::path> candidates)
{
    std::error_code ec;
    for (const auto& c : candidates)
    {
        if (!c.empty() && fs::exists(c, ec))
            return c;
    }
    return {};
}

class DigitalHumanApp final : public Application
{
public:
    explicit DigitalHumanApp(const Options& options)
        : Application("DigitalHumanSample"), options_(options)
    {
    }

    void OnConfigureStartup() override
    {
        if (std::getenv("GA_TEST_VK_VALIDATION"))
            GetCommandSystem().SetCVarText("r.Vulkan.ValidationLayer", "true", CVarSource::Code);
    }

    bool OnInitApp() override
    {
        try
        {
            const fs::path exeDir = GetExecutableDirectory();
            std::string error;

            const fs::path packPath = ResolveFirstExisting({
                exeDir / "fbxviewer.vulkan.shaderpack",
                exeDir.parent_path() / "fbxviewer.vulkan.shaderpack",
            });
            const fs::path shaderRoot = packPath.empty()
                ? ResolveFirstExisting({
                    exeDir / "fbxviewer.vulkan",
                    fs::current_path() / "dev/data/shader/dx11",
                    exeDir / "../../dev/data/shader/dx11",
                })
                : fs::path{};

            std::shared_ptr<IShaderAssetLibrary> assets = OpenShaderAssets(shaderRoot, packPath, error);
            if (!assets)
                return Fail(error.empty() ? "Could not open shader assets." : error);

            const fs::path profilePath = !options_.assetPath.empty()
                ? options_.assetPath
                : ResolveFirstExisting({
                    exeDir / "assets/digitalhuman/digital_human_profile.json",
                    fs::current_path() / "dev/data/sample/digitalhuman/digital_human_profile.json",
                    exeDir / "../../dev/data/sample/digitalhuman/digital_human_profile.json",
                });
            if (profilePath.empty())
                return Fail("Could not locate digital_human_profile.json.");

            if (!model_.Load(profilePath, error))
                return Fail(error);

            if (!renderer_.Initialize(assets, model_.EnvironmentHdrPath(), error))
                return Fail(error);

            settings_.cameraPreset = options_.cameraPreset;
            settings_.lightPreset = options_.lightPreset;
            settings_.debugView = options_.debugView;

            camera_.SetFocalLengthMm(settings_.focalLengthMm);
            camera_.ConfigureFromBounds(model_.Bounds());
            camera_.ApplyPreset(settings_.cameraPreset, true);

            return true;
        }
        catch (const std::exception& e)
        {
            return Fail(e.what());
        }
    }

    void OnUpdate(float dt) override
    {
        if (options_.Offscreen())
            return;

        if (dt > 0.0f)
        {
            const float instFps = 1.0f / (std::max)(dt, 1e-4f);
            fpsSmoothed_ = fpsSmoothed_ <= 0.0f ? instFps : (fpsSmoothed_ * 0.9f + instFps * 0.1f);
            frameMsSmoothed_ = 1000.0f / (std::max)(fpsSmoothed_, 1.0f);
        }

        if (ImGui::GetCurrentContext())
        {
            const ImGuiIO& io = ImGui::GetIO();
            if (!io.WantCaptureMouse)
            {
                if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                    camera_.Orbit(io.MouseDelta.x * 0.008f, io.MouseDelta.y * 0.006f);
                if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
                    camera_.Pan(io.MouseDelta.x, io.MouseDelta.y);
                if (io.MouseWheel != 0.0f)
                    camera_.Zoom(io.MouseWheel);
            }
        }
        camera_.Update(dt);
    }

    void OnRender() override
    {
        if (options_.Offscreen())
            return;
        std::string error;
        uint w = 0, h = 0;
        GRenderDevice->GetFrameBufferSize(w, h);
        if (!renderer_.RenderFrame(w, h, model_, camera_, settings_, error) && !error.empty() && GLog)
            GLog->Error("DigitalHuman render error: %s", error.c_str());

        if (ImGui::GetCurrentContext())
            DrawDigitalHumanUi(settings_, camera_, model_, fpsSmoothed_, frameMsSmoothed_);
    }

    void OnShutdownApp() override
    {
        renderer_.Reset();
        model_.Reset();
    }

    bool RunOffscreen()
    {
        std::string error;
        uint w = options_.width, h = options_.height;
        if (GRenderDevice)
            GRenderDevice->GetFrameBufferSize(w, h);
        if (!renderer_.RenderFrame(w, h, model_, camera_, settings_, error))
            return Fail(error.empty() ? "Offscreen render failed." : error);

        if (!options_.renderPath.empty())
        {
            FramePixels frame;
            if (!ReadRenderFrame(frame))
                return Fail("Failed to read back rendered frame.");
            fs::create_directories(options_.renderPath.parent_path());
            if (!SaveFramePixelsPng(frame, options_.renderPath, error))
                return Fail(error);
        }
        return true;
    }

private:
    bool Fail(const std::string& message)
    {
        if (GLog)
            GLog->Error("DigitalHumanSample: %s", message.c_str());
        std::cerr << "DigitalHumanSample: " << message << '\n';
        return false;
    }

    Options options_;
    DigitalHumanModel model_;
    DigitalHumanRenderer renderer_;
    PortraitCamera camera_;
    DigitalHumanSettings settings_;
    float fpsSmoothed_ = 0.0f;
    float frameMsSmoothed_ = 0.0f;
};

unsigned ParseUnsigned(const std::wstring& value, unsigned low, unsigned high)
{
    size_t read = 0;
    const auto num = std::stoull(value, &read);
    if (read != value.size() || num < low || num > high)
        throw std::runtime_error("Invalid numeric argument.");
    return static_cast<unsigned>(num);
}

CameraPreset ParseCameraPreset(const std::wstring& v)
{
    if (v == L"bust") return CameraPreset::Bust;
    if (v == L"front") return CameraPreset::Front;
    if (v == L"ear" || v == L"backlit-ear") return CameraPreset::BacklitEar;
    if (v == L"eye" || v == L"eye-macro") return CameraPreset::EyeMacro;
    if (v == L"hair" || v == L"hair-highlight") return CameraPreset::HairHighlight;
    throw std::runtime_error("Invalid --camera preset (bust|front|ear|eye|hair).");
}

PortraitLightPreset ParseLightPreset(const std::wstring& v)
{
    if (v == L"rembrandt") return PortraitLightPreset::Rembrandt;
    if (v == L"beauty") return PortraitLightPreset::SoftBeauty;
    if (v == L"rim") return PortraitLightPreset::DramaticRim;
    if (v == L"outdoor") return PortraitLightPreset::OutdoorDaylight;
    throw std::runtime_error("Invalid --preset (rembrandt|beauty|rim|outdoor).");
}

DebugViewMode ParseDebugView(const std::wstring& v)
{
    if (v == L"lit") return DebugViewMode::Lit;
    if (v == L"albedo") return DebugViewMode::Albedo;
    if (v == L"normal") return DebugViewMode::Normal;
    if (v == L"roughness") return DebugViewMode::Roughness;
    if (v == L"ao") return DebugViewMode::AoCavity;
    if (v == L"thickness") return DebugViewMode::Thickness;
    if (v == L"sss") return DebugViewMode::DiffuseSss;
    if (v == L"specular") return DebugViewMode::Specular;
    if (v == L"shadow") return DebugViewMode::Shadow;
    throw std::runtime_error("Invalid --debug-view mode.");
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    try
    {
        RegisterEngineCVars();
        Options options;
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring arg = argv[i];
            const auto nextValue = [&]() {
                if (++i >= argc)
                    throw std::runtime_error("Missing value for command line argument.");
                return std::wstring(argv[i]);
            };
            if (arg == L"--renderer")
            {
                const auto v = nextValue();
                if (v != L"vulkan")
                    throw std::runtime_error("DigitalHumanSample supports --renderer vulkan.");
                options.renderer = RendererType::Vulkan;
            }
            else if (arg == L"--asset")
                options.assetPath = fs::absolute(nextValue());
            else if (arg == L"--width")
                options.width = ParseUnsigned(nextValue(), 64, 4096);
            else if (arg == L"--height")
                options.height = ParseUnsigned(nextValue(), 64, 4096);
            else if (arg == L"--smoke")
                options.smoke = true;
            else if (arg == L"--render")
                options.renderPath = fs::absolute(nextValue());
            else if (arg == L"--camera")
                options.cameraPreset = ParseCameraPreset(nextValue());
            else if (arg == L"--preset")
                options.lightPreset = ParseLightPreset(nextValue());
            else if (arg == L"--debug-view")
                options.debugView = ParseDebugView(nextValue());
            else if (arg == L"--help")
            {
                std::cout << "DigitalHumanSample --renderer vulkan [--asset PROFILE.json|.glb]\n"
                             "  [--width W --height H] [--smoke] [--render FILE.png]\n"
                             "  [--camera bust|front|ear|eye|hair] [--preset rembrandt|beauty|rim|outdoor]\n"
                             "  [--debug-view lit|albedo|normal|roughness|ao|thickness|sss|specular|shadow]\n";
                return EXIT_SUCCESS;
            }
            else
            {
                throw std::runtime_error("Unknown command line argument. Use --help.");
            }
        }

        DigitalHumanApp app(options);
        WindowsApplicationOptions window;
        window.title = L"AuroraEngine DigitalHumanSample";
        window.width = static_cast<int>(options.width);
        window.height = static_cast<int>(options.height);
        window.rendererOverride = options.renderer;
        if (options.Offscreen())
            window.captureFrame = [&] { return app.RunOffscreen(); };
        return RunWindowsApplication("", window);
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return EXIT_FAILURE;
    }
}
