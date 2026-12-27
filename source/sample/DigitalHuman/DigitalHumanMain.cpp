#include "DigitalHumanComponents.h"
#include "DigitalHumanModel.h"
#include "DigitalHumanRenderer.h"
#include "DigitalHumanUi.h"

#include "Core/AgentServer.h"
#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "PlatformWin.h"
#include "Render/FrameReadback.h"
#include "Render/Gui.h"
#include "Render/Renderer.h"
#include "Render/SceneDiagnostics.h"
#include "Scene/Scene.h"
#include "Scene/SceneAgentBridge.h"
#include "Scene/SceneComponents.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderPackPaths.h"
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
    PortraitCameraPreset cameraPreset = PortraitCameraPreset::Bust;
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
        RegisterSceneComponent<DigitalHumanMaterialComponent>();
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

            const auto packPath = FindShaderPack(exeDir, "fbxviewer", true);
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

            BuildDefaultScene();
            if (!renderer_.Initialize(assets, scene_, error))
                return Fail(error);
            if (!options_.Offscreen() && !EnableGui(CPlatform::MainScreen))
                return Fail("Failed to initialize GUI.");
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

        renderer_.Renderer().Update(dt);
        if (dt > 0.0f)
        {
            const float instFps = 1.0f / (std::max)(dt, 1e-4f);
            fpsSmoothed_ = fpsSmoothed_ <= 0.0f ? instFps : (fpsSmoothed_ * 0.9f + instFps * 0.1f);
            frameMsSmoothed_ = 1000.0f / (std::max)(fpsSmoothed_, 1.0f);
        }

        if (auto* cam = scene_.FindPrimaryCamera())
        {
            if (ImGui::GetCurrentContext())
            {
                const ImGuiIO& io = ImGui::GetIO();
                if (!io.WantCaptureMouse)
                {
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                        cam->AddOrbitDelta(-io.MouseDelta.x * 0.008f, io.MouseDelta.y * 0.006f, true);
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
                    {
                        uint w = 1, h = 1;
                        if (GRenderDevice)
                            GRenderDevice->GetFrameBufferSize(w, h);
                        cam->PanOrbit(io.MouseDelta.x, io.MouseDelta.y,
                            static_cast<float>(w), static_cast<float>(h));
                    }
                    if (io.MouseWheel != 0.0f)
                        cam->AddZoomDelta(io.MouseWheel, true);
                }
            }
            cam->StepRig(dt);
        }
    }

    void OnRender() override
    {
        if (options_.Offscreen())
            return;
        std::string error;
        uint w = 0, h = 0;
        GRenderDevice->GetFrameBufferSize(w, h);
        SceneViewRequest view(w, h);
        view.exactGpuStats = options_.headless || options_.Offscreen();
        view.observer = agentBridge_ ? &agentBridge_->Diagnostics() : nullptr;
        if (auto* mat = SubjectMat())
        {
            if (!renderer_.RenderFrame(scene_, view, model_, *mat, error) && !error.empty() && GLog)
                GLog->Error("DigitalHuman render error: %s", error.c_str());
        }
        if (ImGui::GetCurrentContext())
        {
            GuiNewFrame();
            ui_.Draw(scene_, agentBridge_.get(), model_, fpsSmoothed_, frameMsSmoothed_);
        }
    }

    void OnShutdownApp() override
    {
        agentBridge_.reset();
        renderer_.Reset();
        model_.Reset();
    }

    bool RunOffscreen()
    {
        std::string error;
        uint w = options_.width, h = options_.height;
        if (GRenderDevice)
            GRenderDevice->GetFrameBufferSize(w, h);
        SceneViewRequest view(w, h);
        view.exactGpuStats = options_.headless || options_.Offscreen();
        view.observer = agentBridge_ ? &agentBridge_->Diagnostics() : nullptr;
        auto* mat = SubjectMat();
        if (!mat || !renderer_.RenderFrame(scene_, view, model_, *mat, error))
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

    void AttachAgent(AgentServer& server)
    {
        SceneAgentHooks hooks;
        hooks.onSceneRestored = [this](Scene&) {
            BindSubjectCallbacks();
            if (auto* subject = scene_.FindByPath("/PortraitSubject"))
                if (auto* m = subject->GetComponent<ModelComponent>())
                    m->SetStats(model_.Bounds(), model_.TotalTriangles() * 3, model_.TotalTriangles(), 1, 1, false);
        };
        hooks.BindRenderer(renderer_.Renderer());
        agentBridge_ = std::make_unique<SceneAgentBridge>(scene_, std::move(hooks));
        agentBridge_->Attach(server);
        if (SceneNode* sub = scene_.FindByPath("/PortraitSubject"))
            ui_.Inspector().SelectNode(sub->Id());
    }

private:
    void BuildDefaultScene()
    {
        scene_.Clear(false);

        SceneNode& camNode = scene_.CreateNode("PortraitCamera", &scene_.Root(), SceneNodeFlags::Locked);
        auto& cam = camNode.AddComponent<CameraComponent>();
        cam.isPrimary_ = true;
        cam.SetFocalLengthMm(65.0f);
        cam.clearColor_ = Vector4f(0.03f, 0.03f, 0.04f, 1.0f);
        cam.smoothRate_ = 0.0f;
        ApplyPortraitCameraPreset(cam, model_.Bounds(), options_.cameraPreset, true);

        ApplyPortraitLightPreset(scene_, options_.lightPreset);

        SceneNode& envNode = scene_.CreateNode("Environment", &scene_.Root(), SceneNodeFlags::Locked);
        auto& env = envNode.AddComponent<EnvironmentComponent>();
        env.mode_ = model_.EnvironmentHdrPath().empty() ? SceneEnvironmentMode::Studio : SceneEnvironmentMode::Hdri;
        env.hdrPath_ = model_.EnvironmentHdrPath().u8string();
        env.showSky_ = true;
        env.MarkEnvironmentDirty();

        SceneNode& ppNode = scene_.CreateNode("PostProcess", &scene_.Root(), SceneNodeFlags::Locked);
        auto& pp = ppNode.AddComponent<PostProcessComponent>();
        pp.exposureEv_ = -0.35f;
        pp.fxaaEnabled_ = true;
        pp.bloom_.enabled = true;
        pp.shadowMode_ = SceneShadowMode::ShadowMap;

        SceneNode& subject = scene_.CreateNode("PortraitSubject", &scene_.Root(), SceneNodeFlags::Locked);
        auto& m = subject.AddComponent<ModelComponent>();
        m.source_ = ModelSource::External;
        m.externalKey_ = "digital_human";
        m.SetStats(model_.Bounds(), model_.TotalTriangles() * 3, model_.TotalTriangles(), 1, 1, false);
        ui_.Inspector().SelectNode(subject.Id());

        auto& mat = subject.AddComponent<DigitalHumanMaterialComponent>();
        mat.cameraPreset_ = options_.cameraPreset;
        mat.lightPreset_ = options_.lightPreset;
        mat.debugView_ = options_.debugView;
        BindSubjectCallbacks();
    }

    void BindSubjectCallbacks()
    {
        if (auto* mat = SubjectMat())
        {
            mat->onApplyCameraPreset = [this](PortraitCameraPreset preset) {
                if (auto* cam = scene_.FindPrimaryCamera())
                    ApplyPortraitCameraPreset(*cam, model_.Bounds(), preset, true);
            };
            mat->onApplyLightPreset = [this](PortraitLightPreset preset) {
                ApplyPortraitLightPreset(scene_, preset);
            };
        }
    }

    DigitalHumanMaterialComponent* SubjectMat()
    {
        if (SceneNode* sub = scene_.FindByPath("/PortraitSubject"))
            return sub->GetComponent<DigitalHumanMaterialComponent>();
        return scene_.FindFirstComponent<DigitalHumanMaterialComponent>(false);
    }

    bool Fail(const std::string& message)
    {
        if (GLog)
            GLog->Error("DigitalHumanSample: %s", message.c_str());
        std::cerr << "DigitalHumanSample: " << message << '\n';
        return false;
    }

    Options options_;
    Scene scene_;
    std::unique_ptr<SceneAgentBridge> agentBridge_;
    DigitalHumanModel model_;
    DigitalHumanRenderer renderer_;
    DigitalHumanUi ui_;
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

PortraitCameraPreset ParseCameraPreset(const std::wstring& v)
{
    if (v == L"bust") return PortraitCameraPreset::Bust;
    if (v == L"front") return PortraitCameraPreset::Front;
    if (v == L"ear" || v == L"backlit-ear") return PortraitCameraPreset::BacklitEar;
    if (v == L"eye" || v == L"eye-macro") return PortraitCameraPreset::EyeMacro;
    if (v == L"hair" || v == L"hair-highlight") return PortraitCameraPreset::HairHighlight;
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

        AgentServer agentServer;
        AgentPipeOptions agentPipe;
        DigitalHumanApp app(options);
        WindowsApplicationOptions window;
        window.title = L"AuroraEngine DigitalHumanSample";
        window.width = static_cast<int>(options.width);
        window.height = static_cast<int>(options.height);
        window.rendererOverride = options.renderer;
        window.headless = options.headless;
        if (options.Offscreen())
        {
            window.captureFrame = [&] { return app.RunOffscreen(); };
        }
        else if (!options.agentPipe.empty())
        {
            agentServer.SetMode(options.agentReadOnly ? AgentMode::ReadOnly : AgentMode::Dev);
            app.AttachAgent(agentServer);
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
