#include "DigitalHumanComponents.h"
#include "DigitalHumanModel.h"
#include "DigitalHumanRenderer.h"
#include "DigitalHumanUi.h"
#include "PortraitStudio.h"
#include <fstream>

#include "Core/AgentServer.h"
#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "PlatformWin.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/RHI/Gui.h"
#include "Render/RHI/Renderer.h"
#include "Render/Diagnostics/SceneDiagnostics.h"
#include "Render/PostProcess/SurfaceFocus.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Scene/Scene.h"
#include "Scene/Agent/SceneAgentBridge.h"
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
    int shot = 0;
    bool cleanView = false;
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

fs::path DefaultStudioProfile()
{
    // Run from Binaries/<config>, the Ninja output, or another working directory.
    const fs::path profile = "dev/data/sample/digitalhuman/girl/girl.json";
    for (auto dir = GetExecutableDirectory(); !dir.empty() && dir != dir.root_path(); dir = dir.parent_path())
    {
        std::error_code ec;
        if (fs::is_regular_file(dir / profile, ec)) return dir / profile;
        if (fs::exists(dir / ".git", ec)) break;
    }
    return fs::current_path() / profile;
}

class CaptureReport final : public SceneFrameObserver
{
public:
    void Publish(const ExtractedRenderScene& frame, const SceneFrameInfo& info, const ScopedSceneCounters&) override
    {
        const auto& lights = frame.lighting;
        data = info.pipeline;
        auto& missing = data["unavailable_models"] = nlohmann::json::array();
        for (const auto& draw : frame.dynamicModels)
            if (draw.model && draw.model->source_ == ModelSource::GltfStatic && !draw.meshReady)
                missing.push_back(draw.nodeId);
        data["portrait_lighting"] = {
            {"active", lights.active}, {"candidates", lights.candidates.size()},
            {"local", lights.localCount}, {"directional", lights.directionalCount}, {"fallback", lights.fallback}
        };
    }
    nlohmann::json data;
};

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

            const auto& profilePath = options_.assetPath;
            if (!model_.Load(profilePath, error))
                return Fail(error);

            if (!studio_.Load(model_.StudioPath(), error)) return Fail(error);
            if (options_.shot > studio_.Count()) return Fail("--shot is outside the loaded studio's shot list.");
            if (!model_.BuildFocus(studio_.CostumePath(), error)) return Fail(error);
            BuildDefaultScene();
            if (!renderer_.Initialize(assets, scene_, error))
                return Fail(error);
            if (!options_.Offscreen() && !EnableGui(CPlatform::MainScreen))
                return Fail("Failed to initialize GUI.");
            if (!options_.Offscreen()) ui_.Initialize(static_cast<float>(options_.width));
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

        renderer_.Renderer().Update(scene_, dt);
        frameDelta_ = dt;
        if (dt > 0.0f)
        {
            const float fps = 1.0f / (std::max)(dt, 1e-4f);
            fpsSmoothed_ = fpsSmoothed_ <= 0.0f ? fps : fpsSmoothed_ * 0.9f + fps * 0.1f;
        }
        if (auto* cam = scene_.FindPrimaryCamera()) cam->StepRig(dt);
    }

    void OnRender() override
    {
        if (options_.Offscreen()) return;
        uint w = 0, h = 0;
        GRenderDevice->GetFrameBufferSize(w, h);
        const bool gui = ImGui::GetCurrentContext() != nullptr;
        // Read wheel and capture flags inside the current ImGui frame.
        if (gui) GuiNewFrame();
        auto* mat = SubjectMat();
        auto* cam = scene_.FindPrimaryCamera();
        if (!mat || !cam || !w || !h) return;
        if (gui) HandleInput(*cam, *mat, w, h);

        SceneViewRequest view(w, h);
        // Synchronous cluster readback closes the command buffer before the timestamp pair ends.
        view.exactGpuStats = options_.headless && !Profiler::Get().IsEnabled();
        view.observer = agentBridge_ ? &agentBridge_->Diagnostics() : nullptr;
        view.image = studio_.Image(mat->studioShot_);
        UpdateLens(*cam, *mat, view);
        PostProcessComponent adjusted;
        if (mat->exposureOffset_ != 0.0f)
        {
            if (const auto* post = scene_.FindFirstComponent<PostProcessComponent>())
            {
                adjusted = *post;
                adjusted.exposureEv_ += mat->exposureOffset_;
                view.postOverride = &adjusted;
            }
        }
        std::string error;
        if (!renderer_.RenderFrame(scene_, view, model_, *mat, error) && !error.empty() && GLog)
            GLog->Error("DigitalHuman render error: %s", error.c_str());
        if (gui && !options_.cleanView)
            ui_.Draw(studio_, *mat, fpsSmoothed_, options_.cleanView);
        frameDelta_ = 0.0f;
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
        CaptureReport report;
        auto* mat = SubjectMat();
        if (!mat) return Fail("Missing studio subject.");
        view.observer = &report;
        view.image = studio_.Image(mat->studioShot_);
        if (!renderer_.RenderFrame(scene_, view, model_, *mat, error))
            return Fail(error.empty() ? "Offscreen render failed." : error);

        const bool complete = report.data.contains("unavailable_models") &&
            report.data.at("unavailable_models").empty();
        const bool lit = report.data.contains("portrait_lighting") &&
            report.data.at("portrait_lighting").at("active").get<bool>();
        if (!options_.renderPath.empty())
        {
            FramePixels frame;
            if (!ReadRenderFrame(frame))
                return Fail("Failed to read back rendered frame.");
            fs::create_directories(options_.renderPath.parent_path());
            const auto file = fs::path(options_.renderPath).concat(".report.json");
            report.data["shot"] = mat->studioShot_;
            report.data["portrait_triangles"] = model_.TotalTriangles();
            if (!(std::ofstream(file) << report.data.dump(2))) return Fail("Could not save shot diagnostics.");
            if (complete && lit && !SaveFramePixelsPng(frame, options_.renderPath, error))
                return Fail(error);
        }
        if (!complete) return Fail("Incomplete studio model set.");
        if (!lit) return Fail("Forward+ inactive.");
        return true;
    }

    void AttachAgent(AgentServer& server)
    {
        SceneAgentHooks hooks;
        hooks.onSceneRestored = [this](Scene&) {
            BindSubjectCallbacks();
            if (auto* mat = SubjectMat())
                if (auto* cam = scene_.FindPrimaryCamera())
                    focus_.Reset(*cam, studio_.Image(mat->studioShot_));
            if (auto* subject = scene_.FindByPath("/PortraitSubject"))
                if (auto* m = subject->GetComponent<ModelComponent>())
                    m->SetStats(model_.Bounds(), model_.TotalTriangles() * 3, model_.TotalTriangles(), 1, 1, false);
        };
        hooks.BindRenderer(renderer_.Renderer());
        agentBridge_ = std::make_unique<SceneAgentBridge>(scene_, std::move(hooks));
        agentBridge_->Attach(server);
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

        auto& mat = subject.AddComponent<DigitalHumanMaterialComponent>();
        mat.debugView_ = options_.debugView;
        studio_.Mount(scene_, mat);
        SelectShot(options_.shot ? options_.shot : studio_.DefaultShot());
        BindSubjectCallbacks();
    }

    void SelectShot(int number)
    {
        auto* mat = SubjectMat();
        auto* cam = scene_.FindPrimaryCamera();
        if (!mat || !cam) return;
        mat->studioShot_ = std::clamp(number, 1, studio_.Count());
        studio_.Select(scene_, mat->studioShot_, mat->lockLights_);
        focus_.Reset(*cam, studio_.Image(mat->studioShot_));
        mat->tracking_ = false;
        mat->focusDistance_ = focus_.Distance();
    }

    void HandleInput(CameraComponent& cam, DigitalHumanMaterialComponent& mat, unsigned w, unsigned h)
    {
        const auto& io = ImGui::GetIO();
        if (!io.WantCaptureKeyboard)
        {
            for (int i = 1; i <= studio_.Count() && i <= 9; ++i)
                if (ImGui::IsKeyPressed('0' + i, false)) SelectShot(i);
            if (ImGui::IsKeyPressed('R', false)) SelectShot(mat.studioShot_);
            if (ImGui::IsKeyPressed('H', false)) options_.cleanView = !options_.cleanView;
            if (ImGui::IsKeyPressed('F', false)) mat.autoFocus_ = !mat.autoFocus_;
        }
        if (io.WantCaptureMouse) return;
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
            cam.AddOrbitDelta(-io.MouseDelta.x * 0.008f, io.MouseDelta.y * 0.006f, true);
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
            cam.PanOrbit(io.MouseDelta.x, io.MouseDelta.y, static_cast<float>(w), static_cast<float>(h));
        if (io.MouseWheel != 0.0f)
        {
            cam.AddZoomDelta(io.MouseWheel, true);
            // Some long-lens shots start with the near plane 30 cm from the eye.
            cam.nearPlane_ = (std::min)(cam.nearPlane_, cam.orbitDistance_ * 0.25f);
        }
    }

    void UpdateLens(const CameraComponent& cam, DigitalHumanMaterialComponent& mat, SceneViewRequest& view)
    {
        if (mat.autoFocus_)
        {
            focus_.Apply(model_.Focus(), cam, mat.Owner()->WorldMatrix(),
                static_cast<float>(view.width) / view.height, view.image, frameDelta_, mat.focusOffset_);
            mat.focusDistance_ = focus_.Distance();
            mat.tracking_ = focus_.Tracking();
        }
        else
        {
            FocusTracker::SetDistance(view.image, mat.focusDistance_);
            mat.tracking_ = false;
        }
        view.image.blurRadius *= mat.blurScale_;
    }

    void BindSubjectCallbacks()
    {
        if (auto* mat = SubjectMat())
            mat->onShot = [this](int number) { SelectShot(number); };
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
    PortraitStudio studio_;
    DigitalHumanRenderer renderer_;
    DigitalHumanUi ui_;
    float fpsSmoothed_ = 0.0f;
    FocusTracker focus_;
    float frameDelta_ = 0.0f;
};

unsigned ParseUnsigned(const std::wstring& value, unsigned low, unsigned high)
{
    size_t read = 0;
    const auto num = std::stoull(value, &read);
    if (read != value.size() || num < low || num > high)
        throw std::runtime_error("Invalid numeric argument.");
    return static_cast<unsigned>(num);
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
            else if (arg == L"--shot")
                options.shot = static_cast<int>(ParseUnsigned(nextValue(), 1, 64));
            else if (arg == L"--hide-ui")
                options.cleanView = true;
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
                std::cout << "DigitalHumanSample --renderer vulkan [--asset STUDIO_PROFILE.json]\n"
                             "  [--width W --height H] [--smoke] [--render FILE.png]\n"
                             "  [--shot N] [--hide-ui]\n"
                             "  [--debug-view lit|albedo|normal|roughness|ao|thickness|sss|specular|shadow]\n"
                             "  [--agent-pipe NAME] [--agent-mode readonly|dev] [--headless]\n";
                return EXIT_SUCCESS;
            }
            else
            {
                throw std::runtime_error("Unknown command line argument. Use --help.");
            }
        }

        if (options.assetPath.empty())
        {
            options.assetPath = DefaultStudioProfile();
            if (!fs::exists(options.assetPath))
            {
                std::cerr << "DigitalHuman needs the local dev/data/sample/digitalhuman/girl/girl.json "
                             "pack or --asset STUDIO_PROFILE.json.\n";
                return options.smoke ? 77 : EXIT_FAILURE;
            }
        }
        AgentServer agentServer;
        AgentPipeOptions agentPipe;
        DigitalHumanApp app(options);
        WindowsApplicationOptions window;
        window.title = L"AuroraEngine | Digital Human";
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
