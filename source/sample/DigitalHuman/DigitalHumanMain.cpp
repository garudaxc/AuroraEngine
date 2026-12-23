#include "DigitalHumanModel.h"
#include "DigitalHumanRenderer.h"
#include "DigitalHumanSession.h"
#include "DigitalHumanUi.h"
#include "PortraitCamera.h"

#include "Core/AgentServer.h"
#include "Core/Application.h"
#include "Core/CheckpointRegistry.h"
#include "Core/CmdSystem.h"
#include "Core/EngineCVars.h"
#include "Core/InspectHub.h"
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
    std::wstring agentPipe;
    bool headless = false;
    bool agentReadOnly = false;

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

    struct AgentBindingGuard
    {
        ScopedInspectNode inspect;
        ScopedCheckpointProvider checkpoint;
    };

    AgentBindingGuard RegisterAgentSupport(AgentServer& server)
    {
        using nlohmann::json;
        auto cameraName = [](CameraPreset p) -> const char* {
            switch (p)
            {
            case CameraPreset::FrontFace: return "front";
            case CameraPreset::EarTranslucency: return "ear";
            case CameraPreset::EyeCloseUp: return "eye";
            case CameraPreset::HairCloseUp: return "hair";
            default: return "bust";
            }
        };
        auto lightName = [](PortraitLightPreset p) -> const char* {
            switch (p)
            {
            case PortraitLightPreset::SoftBeauty: return "beauty";
            case PortraitLightPreset::DramaticRim: return "rim";
            case PortraitLightPreset::OutdoorDaylight: return "outdoor";
            default: return "rembrandt";
            }
        };
        auto debugName = [](DebugViewMode m) -> const char* {
            switch (m)
            {
            case DebugViewMode::Albedo: return "albedo";
            case DebugViewMode::Normal: return "normal";
            case DebugViewMode::Roughness: return "roughness";
            case DebugViewMode::AoCavity: return "ao";
            case DebugViewMode::Thickness: return "thickness";
            case DebugViewMode::DiffuseSss: return "sss";
            case DebugViewMode::Specular: return "specular";
            case DebugViewMode::Shadow: return "shadow";
            default: return "lit";
            }
        };

        auto buildStateJson = [this, cameraName, lightName, debugName]() -> json {
            return json{
                {"camera_preset", cameraName(settings_.cameraPreset)},
                {"light_preset", lightName(settings_.lightPreset)},
                {"debug_view", debugName(settings_.debugView)},
                {"focal_length_mm", settings_.focalLengthMm},
                {"exposure_ev", settings_.exposureEv},
                {"shadows_enabled", settings_.shadowsEnabled},
                {"bloom_enabled", settings_.bloomEnabled},
                {"fxaa_enabled", settings_.fxaaEnabled},
            };
        };

        server.RegisterCommand(
            AgentCommandSpec{
                "digitalhuman.set_debug_view",
                "app",
                "Switch DigitalHuman debug view (lit|albedo|normal|roughness|ao|thickness|sss|specular|shadow).",
                json{{"type", "object"}, {"required", json::array({"mode"})}, {"properties", json{
                    {"mode", json{{"type", "string"}}},
                }}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json& params, const AgentRequestContext&) -> AgentResponse {
                const auto it = params.find("mode");
                if (it == params.end() || !it->is_string())
                    return AgentResponse::Fail("invalid_params", "Expected mode string.");
                const auto& m = it->get_ref<const std::string&>();
                if (m == "lit") settings_.debugView = DebugViewMode::Lit;
                else if (m == "albedo") settings_.debugView = DebugViewMode::Albedo;
                else if (m == "normal") settings_.debugView = DebugViewMode::Normal;
                else if (m == "roughness") settings_.debugView = DebugViewMode::Roughness;
                else if (m == "ao") settings_.debugView = DebugViewMode::AoCavity;
                else if (m == "thickness") settings_.debugView = DebugViewMode::Thickness;
                else if (m == "sss") settings_.debugView = DebugViewMode::DiffuseSss;
                else if (m == "specular") settings_.debugView = DebugViewMode::Specular;
                else if (m == "shadow") settings_.debugView = DebugViewMode::Shadow;
                else return AgentResponse::Fail("invalid_mode", "Unknown debug view: " + m);
                server.BumpRevision("digitalhuman.set_debug_view");
                return AgentResponse::Ok(buildStateJson());
            });

        server.RegisterCommand(
            AgentCommandSpec{
                "digitalhuman.set_camera_preset",
                "app",
                "Switch portrait camera preset (bust|front|ear|eye|hair).",
                json{{"type", "object"}, {"required", json::array({"preset"})}, {"properties", json{
                    {"preset", json{{"type", "string"}}},
                }}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json& params, const AgentRequestContext&) -> AgentResponse {
                const auto it = params.find("preset");
                if (it == params.end() || !it->is_string())
                    return AgentResponse::Fail("invalid_params", "Expected preset string.");
                const auto& p = it->get_ref<const std::string&>();
                if (p == "bust") settings_.cameraPreset = CameraPreset::Bust;
                else if (p == "front") settings_.cameraPreset = CameraPreset::FrontFace;
                else if (p == "ear") settings_.cameraPreset = CameraPreset::EarTranslucency;
                else if (p == "eye") settings_.cameraPreset = CameraPreset::EyeCloseUp;
                else if (p == "hair") settings_.cameraPreset = CameraPreset::HairCloseUp;
                else return AgentResponse::Fail("invalid_preset", "Unknown camera preset: " + p);
                camera_.ApplyPreset(settings_.cameraPreset, true);
                server.BumpRevision("digitalhuman.set_camera_preset");
                return AgentResponse::Ok(buildStateJson());
            });

        server.RegisterCommand(
            AgentCommandSpec{
                "digitalhuman.set_light_preset",
                "app",
                "Switch portrait lighting preset (rembrandt|beauty|rim|outdoor).",
                json{{"type", "object"}, {"required", json::array({"preset"})}, {"properties", json{
                    {"preset", json{{"type", "string"}}},
                }}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json& params, const AgentRequestContext&) -> AgentResponse {
                const auto it = params.find("preset");
                if (it == params.end() || !it->is_string())
                    return AgentResponse::Fail("invalid_params", "Expected preset string.");
                const auto& p = it->get_ref<const std::string&>();
                if (p == "rembrandt") settings_.lightPreset = PortraitLightPreset::Rembrandt;
                else if (p == "beauty") settings_.lightPreset = PortraitLightPreset::SoftBeauty;
                else if (p == "rim") settings_.lightPreset = PortraitLightPreset::DramaticRim;
                else if (p == "outdoor") settings_.lightPreset = PortraitLightPreset::OutdoorDaylight;
                else return AgentResponse::Fail("invalid_preset", "Unknown light preset: " + p);
                server.BumpRevision("digitalhuman.set_light_preset");
                return AgentResponse::Ok(buildStateJson());
            });

        AgentBindingGuard guard;
        guard.inspect = ScopedInspectNode(InspectHub::Get(), "digitalhuman",
            "DigitalHuman portrait settings, camera, light, and debug view.",
            [buildStateJson](AgentDetailLevel) -> json { return buildStateJson(); });
        guard.checkpoint = ScopedCheckpointProvider(CheckpointRegistry::Get(), "digitalhuman",
            CheckpointProvider{
                [this]() -> json {
                    return json{
                        {"camera_preset", static_cast<int>(settings_.cameraPreset)},
                        {"light_preset", static_cast<int>(settings_.lightPreset)},
                        {"debug_view", static_cast<int>(settings_.debugView)},
                        {"exposure_ev", settings_.exposureEv},
                        {"shadows_enabled", settings_.shadowsEnabled},
                        {"bloom_enabled", settings_.bloomEnabled},
                        {"fxaa_enabled", settings_.fxaaEnabled},
                    };
                },
                [this](const json& data, std::string& error) -> bool {
                    if (!data.is_object())
                    {
                        error = "Expected object for digitalhuman checkpoint.";
                        return false;
                    }
                    settings_.cameraPreset = static_cast<CameraPreset>(
                        data.value("camera_preset", static_cast<int>(settings_.cameraPreset)));
                    settings_.lightPreset = static_cast<PortraitLightPreset>(
                        data.value("light_preset", static_cast<int>(settings_.lightPreset)));
                    settings_.debugView = static_cast<DebugViewMode>(
                        data.value("debug_view", static_cast<int>(settings_.debugView)));
                    settings_.exposureEv = data.value("exposure_ev", settings_.exposureEv);
                    settings_.shadowsEnabled = data.value("shadows_enabled", settings_.shadowsEnabled);
                    settings_.bloomEnabled = data.value("bloom_enabled", settings_.bloomEnabled);
                    settings_.fxaaEnabled = data.value("fxaa_enabled", settings_.fxaaEnabled);
                    camera_.ApplyPreset(settings_.cameraPreset, true);
                    return true;
                },
            });
        return guard;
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
            else if (arg == L"--agent-pipe" || arg == L"--ipc-pipe")
                options.agentPipe = nextValue();
            else if (arg == L"--agent-mode")
            {
                const auto v = nextValue();
                if (v == L"readonly") options.agentReadOnly = true;
                else if (v == L"dev") options.agentReadOnly = false;
                else throw std::runtime_error("Expected --agent-mode readonly|dev.");
            }
            else if (arg == L"--headless")
                options.headless = true;
            else if (arg == L"--help")
            {
                std::cout << "DigitalHumanSample --renderer vulkan [--asset PROFILE.json|.glb]\n"
                             "  [--width W --height H] [--smoke] [--render FILE.png]\n"
                             "  [--camera bust|front|ear|eye|hair] [--preset rembrandt|beauty|rim|outdoor]\n"
                             "  [--debug-view lit|albedo|normal|roughness|ao|thickness|sss|specular|shadow]\n"
                             "  [--agent-pipe NAME] [--agent-mode readonly|dev] [--headless]\n";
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
        window.headless = options.headless;
        AgentServer agentServer;
        AgentPipeOptions agentPipe;
        DigitalHumanApp::AgentBindingGuard agentBinding;
        if (options.Offscreen())
        {
            window.captureFrame = [&] { return app.RunOffscreen(); };
        }
        else if (!options.agentPipe.empty())
        {
            agentServer.SetMode(options.agentReadOnly ? AgentMode::ReadOnly : AgentMode::Dev);
            agentBinding = app.RegisterAgentSupport(agentServer);
            agentPipe.name = options.agentPipe;
            agentPipe.server = &agentServer;
            window.agentPipe = &agentPipe;
        }
        return RunWindowsApplication("", window);
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return EXIT_FAILURE;
    }
}
