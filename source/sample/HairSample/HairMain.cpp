#include "ShoulderGroom.h"
#include "HairMotion.h"
#include "DigitalHumanModel.h"
#include "DigitalHumanRenderer.h"
#include "DigitalHumanUi.h"
#include "PortraitStudio.h"
#include "Core/AgentServer.h"
#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "PlatformWin.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/RHI/Gui.h"
#include "Render/Characters/HairPass.h"
#include "Render/Diagnostics/SceneDiagnostics.h"
#include "Scene/Agent/SceneAgentBridge.h"
#include "Shader/ShaderPackPaths.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>

namespace
{
using namespace Aurora;
using namespace DigitalHuman;
using json = nlohmann::json;
namespace fs = std::filesystem;

struct Shot
{
    const char* name;
    float yaw, pitch, height, distance;
};

// Radians around the Z axis. Keep the studio lights fixed when comparing views.
constexpr Shot Shots[] = {
    {"Portrait", -1.30f, 0.055f, 1.18f, 1.49f},
    {"Profile", -0.15f, 0.07f, 1.18f, 1.51f},
    {"Back", 1.60f, 0.09f, 1.17f, 1.56f},
    {"Close-up", -2.22f, 0.14f, 1.28f, 0.79f},
    {"Front", -1.5708f, 0.02f, 1.18f, 1.49f},
    {"High side", -0.025f, 0.91f, 1.31f, 1.04f},
    {"Crown", -1.49f, 1.49f, 1.31f, 0.94f},
};
constexpr unsigned ShotCount = static_cast<unsigned>(std::size(Shots));
constexpr const char* PassKeys[] = {
    "hair_prepare_gpu_ms", "hair_bin_gpu_ms", "hair_raster_gpu_ms", "hair_resolve_gpu_ms"
};
constexpr const char* OptionalPassKeys[] = {"hair_sim_gpu_ms", "hair_deform_gpu_ms", "hair_shadow_gpu_ms"};
constexpr unsigned ShadowSizes[] = {0, 256, 512, 1024};
constexpr unsigned ShadowSteps[] = {0, 1, 2, 4, 8};

constexpr const char* Motions[] = {"manual","turn","nod","tilt","whip","wind","combined","drag"};
constexpr int DragReplay = 7;

struct Options
{
    fs::path asset, render, report, sequence, shadowMaps;
    int motion = 0;
    bool simulation = true;
    float wind = 0.f;
    unsigned captureEvery = 1;
    std::wstring pipe;
    bool headless = false, smoke = false, checkGroom = false, readOnly = false;
    bool batch = false, hideUi = false, hair = true;
    unsigned width = 1920, height = 1080, shot = 1, strands = 24000, points = 40;
    unsigned frames = 1, warmup = 5, debugView = 0;
    float gloss = 0.42f, widthScale = 1.0f, brightness = 1.0f;
    bool castShadows = true, selfShadows = true, shadowOnly = false;
    unsigned shadowLightCount = 2, shadowSize = 0, shadowStep = 0;
    std::optional<float> shadowStrength, shadowDensity;
};

fs::path StudioProfile()
{
    const fs::path path = "dev/data/sample/digitalhuman/girl/girl.json";
    for (auto dir = GetExecutableDirectory(); !dir.empty() && dir != dir.root_path(); dir = dir.parent_path())
    {
        if (fs::is_regular_file(dir / path)) return dir / path;
        if (fs::exists(dir / ".git")) break;
    }
    return fs::current_path() / path;
}

bool Fail(const std::string& message)
{
    if (GLog) GLog->Error("HairSample: %s", message.c_str());
    std::cerr << "HairSample: " << message << '\n';
    return false;
}

struct Samples
{
    std::map<std::string, std::vector<double>> values;

    json Summarize()
    {
        json stats;
        for (auto& entry : values)
        {
            auto& v = entry.second;
            std::sort(v.begin(), v.end());
            const auto n = v.size();
            const double median = (v[(n - 1) / 2] + v[n / 2]) * 0.5;
            stats[entry.first] = {{"count", n}, {"median", median}, {"p95", v[(95 * n - 1) / 100]}};
        }
        return stats;
    }
};

class HairApplication final : public Application, public SceneFrameObserver
{
public:
    HairApplication(const Options& options, AgentServer& agent)
        : Application("HairSample"), options_(options), agent_(agent)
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
            std::string error;
            const auto pack = FindShaderPack(GetExecutableDirectory(), "fbxviewer", true);
            if (pack.empty()) return Fail("Missing fbxviewer.vulkan.shaderpack beside the executable.");
            std::shared_ptr<IShaderAssetLibrary> assets = OpenShaderAssets({}, pack, error);
            if (!assets || !model_.Load(options_.asset, error, false) ||
                !studio_.Load(model_.StudioPath(), error)) return Fail(error);
            MountStudio();
            if (!renderer_.Initialize(assets, scene_, error, true)) return Fail(error);
            if (options_.hair || !options_.batch)
            {
                const auto groom = HairSample::MakeShoulderGroom(options_.strands, options_.points);
                if (groom.size() != size_t(options_.strands) * options_.points)
                    return Fail("Invalid shoulder groom size.");
                const auto guides = HairSample::MakeGuides(options_.strands);
                if (!hair_.Create(*assets, groom.data(), options_.strands, options_.points, error) ||
                    !hair_.CreateSimulation(guides.rest.data(), guides.bindings.data(), guides.neighbours.data(),
                        static_cast<unsigned>(guides.neighbours.size()), error))
                    return Fail(error);
            }
            motion_.mode = options_.motion == DragReplay ? 0 : options_.motion;
            motion_.enabled = options_.simulation;
            motion_.wind = options_.wind;
            hair_.gloss = options_.gloss;
            hair_.widthScale = options_.widthScale;
            hair_.brightness = options_.brightness;
            hair_.debugView = options_.debugView;
            hair_.castShadows = options_.castShadows;
            hair_.selfShadows = options_.selfShadows;
            hair_.shadowOnly = options_.shadowOnly;
            hair_.shadowLightCount = options_.shadowLightCount;
            hair_.shadowSize = options_.shadowSize;
            hair_.shadowStep = options_.shadowStep;
            if (options_.shadowStrength) hair_.shadowStrength = *options_.shadowStrength;
            if (options_.shadowDensity) hair_.shadowDensity = *options_.shadowDensity;
            Profiler::Get().SetEnabled(true);
            if (!options_.pipe.empty())
            {
                SceneAgentHooks hooks;
                hooks.BindRenderer(renderer_.Renderer());
                bridge_ = std::make_unique<SceneAgentBridge>(scene_, std::move(hooks));
                bridge_->Attach(agent_);
            }
            if (!options_.batch && !options_.headless)
            {
                if (!EnableGui(CPlatform::MainScreen)) return Fail("Could not initialize ImGui.");
                DigitalHumanUi{}.Initialize(static_cast<float>(options_.width));
            }
            return true;
        }
        catch (const std::exception& e) { return Fail(e.what()); }
    }

    void OnShutdownApp() override
    {
        bridge_.reset();
        hair_.Reset();
        renderer_.Reset();
        model_.Reset();
    }

    void OnUpdate(float dt) override
    {
        if (!options_.batch) elapsed_ += dt;
        renderer_.Renderer().Update(scene_, dt);
        if (auto* cam = scene_.FindPrimaryCamera()) cam->StepRig(dt);
    }

    void OnRender() override
    {
        if (options_.batch) return; // RunBatch owns the measured loop and readback.
        const bool gui = !options_.headless && ImGui::GetCurrentContext();
        unsigned w = 0, h = 0;
        GRenderDevice->GetFrameBufferSize(w, h);
        if (gui)
        {
            GuiNewFrame();
            if (auto* cam = scene_.FindPrimaryCamera()) HandleInput(*cam, w, h);
            if (!options_.hideUi) DrawPanel();
        }
        if (w && h)
        {
            Animate(motion_.Advance(elapsed_));
            DrawScene(w, h);
        }
        elapsed_ = 0;
    }

    void Publish(const ExtractedRenderScene& scene, const SceneFrameInfo& info,
                 const ScopedSceneCounters& counters) override
    {
        if (bridge_) bridge_->Diagnostics().Publish(scene, info, counters);
        complete_ = info.hdr && scene.lighting.active &&
            std::none_of(scene.dynamicModels.begin(), scene.dynamicModels.end(), [](const auto& draw) {
                return draw.model && draw.model->source_ == ModelSource::GltfStatic && !draw.meshReady;
            });
        timing_ = info.pipeline.at("gpu_timing");
        if (options_.hair && timing_.is_object())
        {
            double sum = 0;
            for (const auto* key : PassKeys)
            {
                if (!timing_.contains(key))
                {
                    if (!hair_.shadowOnly) return;
                    timing_[key] = 0.0;
                }
                sum += timing_.at(key).get<double>();
            }
            for (const auto* key : OptionalPassKeys)
            {
                if (!timing_.contains(key)) timing_[key] = 0.0;
                sum += timing_.at(key).get<double>();
            }
            timing_["hair_gpu_ms"] = sum;
        }
    }

    bool RunBatch()
    {
        using Clock = std::chrono::steady_clock;
        unsigned w = 0, h = 0;
        GRenderDevice->GetFrameBufferSize(w, h);
        if (w != options_.width || h != options_.height)
            return Fail("Requested " + std::to_string(options_.width) + "x" + std::to_string(options_.height) +
                ", got a " + std::to_string(w) + "x" + std::to_string(h) + " framebuffer.");
        Samples samples;
        HairPass::ShadowStats shadow{};
        unsigned updates = 0, reuses = 0;
        const unsigned end = options_.warmup + options_.frames;
        std::uint64_t last = 0;
        if (!options_.sequence.empty()) fs::create_directories(options_.sequence);
        // ViewTimings publishes completed queries in the following view. Drain one
        // final view outside the measurement window without advancing the simulation.
        for (unsigned i = 0; i <= end; ++i)
        {
            const auto start = Clock::now();
            if (i < end) Animate(2); // deterministic 60 Hz replay, two 120 Hz substeps
            if (!DrawScene(w, h) || !GRenderDevice->FinishFrame()) return Fail("Frame submission failed.");
            const auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            if (!complete_) return Fail("Incomplete studio geometry, HDR or Forward+ lighting.");
            if (i >= options_.warmup && i < end)
            {
                samples.values["frame_ms"].push_back(elapsed);
                // CPU counters belong to this submission. GPU timings below lag one frame.
                if (options_.hair)
                {
                    shadow = hair_.GetShadowStats();
                    updates += shadow.updates;
                    reuses += shadow.reuses;
                }
            }
            if (!options_.sequence.empty() && i >= options_.warmup && i < end &&
                (i-options_.warmup)%options_.captureEvery == 0)
            {
                FramePixels pixels;
                std::string error;
                const auto path = options_.sequence / (std::to_string((i-options_.warmup)/options_.captureEvery) + ".png");
                if (!ReadRenderFrame(pixels) || !SaveFramePixelsPng(pixels,path,error))
                    return Fail("Could not record hair playback. " + error);
            }
            if (!timing_.is_object()) continue;
            const auto id = timing_.at("request_id").get<std::uint64_t>();
            if (id <= options_.warmup || id > end || id <= last) continue;
            last = id;
            samples.values["gpu_ms"].push_back(timing_.at("gpu_ms").get<double>());
            if (options_.hair && timing_.contains("hair_gpu_ms"))
            {
                samples.values["hair_gpu_ms"].push_back(timing_.at("hair_gpu_ms").get<double>());
                for (const auto* key : OptionalPassKeys)
                    samples.values[key].push_back(timing_.at(key).get<double>());
                for (const auto* key : PassKeys)
                    samples.values[key].push_back(timing_.at(key).get<double>());
            }
        }

        HairPass::MotionStats motion;
        if (options_.hair && !hair_.ReadMotionStats(motion)) return Fail("Invalid hair simulation data.");
        unsigned references = 0, capacity = 0;
        const bool visibleHair = options_.hair && !hair_.shadowOnly;
        if (visibleHair && !hair_.ReadStats(references, capacity)) return Fail("Hair counters unavailable.");
        if (!options_.render.empty())
        {
            FramePixels frame;
            std::string error;
            fs::create_directories(options_.render.parent_path());
            if (!ReadRenderFrame(frame) || !SaveFramePixelsPng(frame, options_.render, error))
                return Fail("PNG readback failed. " + error);
        }
        if (!options_.shadowMaps.empty())
        {
            fs::create_directories(options_.shadowMaps);
            unsigned saved = 0;
            for (unsigned slot = 0; slot < 2; ++slot)
            {
                FramePixels image;
                if (!hair_.ReadTransmission(slot, image)) continue;
                std::string error;
                const auto path = options_.shadowMaps / ("Studio" + std::to_string(4 + slot) + ".png");
                if (!SaveFramePixelsPng(image, path, error)) return Fail("Transmission PNG failed. " + error);
                ++saved;
            }
            if (!saved || saved != shadow.lights) return Fail("Missing or invalid hair transmission layers.");
        }
        const auto logs = agent_.DispatchEnvelope({{"command", "logs.query"},
            {"params", {{"min_severity", "error"}, {"limit", 2048}}}});
        if (!logs.at("ok").get<bool>()) return Fail(logs.dump());
        const auto& errors = logs.at("result").at("entries");
        const auto stats = samples.Summarize();
        const bool validTimings = stats.contains("gpu_ms") && stats["gpu_ms"]["count"] == options_.frames &&
            (!options_.hair || (stats.contains("hair_gpu_ms") && stats["hair_gpu_ms"]["count"] == options_.frames));
        const json report = {
            {"renderer", "vulkan"}, {"width", w}, {"height", h}, {"render_scale", 1.0},
            {"shot", options_.shot}, {"shot_name", Shots[options_.shot - 1].name},
            {"motion", Motions[options_.motion]}, {"simulation", options_.simulation}, {"wind", options_.wind},
            {"motion_stats", {{"guides",motion.guides},{"root_mm",motion.rootMm},{"max_tip_mm",motion.maxTipMm},
                {"rms_tip_mm",motion.rmsTipMm},{"max_stretch_pct",motion.maxStretchPct}}},
            {"frames", options_.frames}, {"warmup", options_.warmup}, {"hair", options_.hair},
            {"strands", options_.hair ? options_.strands : 0u}, {"points", options_.points}, {"debug_view", hair_.debugView},
            {"gloss", hair_.gloss}, {"width_scale", hair_.widthScale}, {"brightness", hair_.brightness},
            {"hair_shadows", {{"cast", options_.hair && hair_.castShadows}, {"self", visibleHair && hair_.selfShadows},
                {"only", options_.hair && hair_.shadowOnly}, {"strength", hair_.shadowStrength},
                {"density", hair_.shadowDensity}, {"lights", shadow.lights}, {"size", shadow.size},
                {"step", shadow.step}, {"updates", updates}, {"reuses", reuses}}},
            {"tile_references", references}, {"tile_capacity", capacity}, {"overflow", references > capacity},
            {"timings", stats}, {"timings_complete", validTimings}, {"log_errors", errors.size()}, {"errors", errors}
        };
        if (!options_.report.empty())
        {
            fs::create_directories(options_.report.parent_path());
            if (!(std::ofstream(options_.report) << report.dump(2))) return Fail("Could not save report.");
        }
        std::cout << report.dump() << '\n';
        if (visibleHair && references == 0) return Fail("No strands were binned in this camera.");
        if (references > capacity) return Fail("Hair tile reference capacity exceeded.");
        if (!errors.empty()) return Fail("logs.query reported errors.");
        if (!validTimings && options_.frames > 1) return Fail("Incomplete GPU timestamps.");
        return true;
    }

private:
    void MountStudio()
    {
        const auto add = [&](const char* name) -> SceneNode& {
            return scene_.CreateNode(name, &scene_.Root(), SceneNodeFlags::Locked);
        };
        auto& cam = add("PortraitCamera").AddComponent<CameraComponent>();
        cam.isPrimary_ = true;
        cam.smoothRate_ = 0.0f;
        auto& env = add("Environment").AddComponent<EnvironmentComponent>();
        env.mode_ = SceneEnvironmentMode::Hdri;
        env.hdrPath_ = model_.EnvironmentHdrPath().u8string();
        auto& pp = add("PostProcess").AddComponent<PostProcessComponent>();
        pp.fxaaEnabled_ = false;
        pp.shadowMode_ = SceneShadowMode::ShadowMap;
        auto& subject = add("PortraitSubject");
        auto& model = subject.AddComponent<ModelComponent>();
        model.source_ = ModelSource::External;
        model.externalKey_ = "digital_human";
        model.SetStats(model_.Bounds(), model_.TotalTriangles() * 3, model_.TotalTriangles(), 1, 1, false);
        auto& mat = subject.AddComponent<DigitalHumanMaterialComponent>();
        studio_.Mount(scene_, mat);
        mat.studioShot_ = studio_.DefaultShot();
        studio_.Select(scene_, mat.studioShot_, false);
        // Keep the authored lamp identities even if the Forward+ slot order changes.
        for (unsigned i = 0; i < 2; ++i)
            if (const auto* node = scene_.FindByPath("/Lights/Studio" + std::to_string(4 + i)))
                hair_.shadowLights[i] = node->Id();
        image_ = studio_.Image(mat.studioShot_);
        image_.renderScale = 1.0f;
        image_.blurRadius = 0.0f;
        image_.sampleDepth = true;
        SelectShot(options_.shot);
    }

    void SelectShot(unsigned number)
    {
        auto* cam = scene_.FindPrimaryCamera();
        if (!cam) return;
        options_.shot = number;
        const auto& shot = Shots[number - 1];
        cam->fovDeg_ = 20.0f;
        cam->nearPlane_ = 0.015f;
        cam->minDistance_ = 0.22f;
        cam->maxDistance_ = 3.5f;
        cam->orbitRoll_ = 0;
        cam->orbitTarget_ = cam->orbitGoalTarget_ = Vector3f(0, 0, shot.height);
        cam->orbitYaw_ = cam->orbitGoalYaw_ = shot.yaw;
        cam->orbitPitch_ = cam->orbitGoalPitch_ = shot.pitch;
        cam->orbitDistance_ = cam->orbitTargetDistance_ = shot.distance;
        cam->SyncNodeFromRig();
    }

    void Animate(unsigned ticks)
    {
        if (motion_.TakeReset() || hairVisible_ != options_.hair)
        {
            hairVisible_ = options_.hair;
            hair_.ResetSimulation(motion_.World());
        }
        for (unsigned i = 0; i < ticks; ++i)
        {
            if (options_.motion == DragReplay)
            {
                // Exercise the same path as an LMB pull, reversal and release.
                const int t = replayTick_++;
                const float dx = t<24 ? -6.f : t>=51 && t<72 ? 14.f : 0.f;
                motion_.Drag(dx, dx*.18f, t<94, scene_.FindPrimaryCamera()->GetViewMatrix());
            }
            motion_.Tick();
            if (options_.hair) hair_.Tick(motion_.World(),motion_.Wind(),motion_.enabled);
        }
        renderer_.SetHeadTransform(motion_.World());
    }

    bool DrawScene(unsigned width, unsigned height)
    {
        auto* mat = scene_.FindFirstComponent<DigitalHumanMaterialComponent>();
        if (!mat) return Fail("Missing studio material.");
        SceneViewRequest view(width, height);
        view.image = image_;
        view.observer = this;
        if (options_.hair)
        {
            const auto* subject = mat->Owner();
            const auto* model = subject->GetComponent<ModelComponent>();
            hair_.lightMask = model ? model->lightMask_ : 0u;
            hair_.receiveShadows = model && model->receiveShadow_;
            hair_.shadowMask = model && subject->IsActiveInHierarchy() && model->IsEnabled() &&
                model->visible_ && model->castShadow_ ? model->shadowMask_ : 0u;
            hair_.Bind(view);
        }
        std::string error;
        return renderer_.RenderFrame(scene_, view, model_, *mat, error) || Fail(error);
    }

    void HandleInput(CameraComponent& cam, unsigned w, unsigned h)
    {
        motion_.Input(cam.GetViewMatrix());
        const auto& io = ImGui::GetIO();
        if (!io.WantCaptureKeyboard)
        {
            for (unsigned i = 1; i <= ShotCount; ++i)
                if (ImGui::IsKeyPressed('0' + i, false)) SelectShot(i);
            if (ImGui::IsKeyPressed('R', false)) SelectShot(options_.shot);
            if (ImGui::IsKeyPressed('H', false)) options_.hideUi = !options_.hideUi;
            if (ImGui::IsKeyPressed('G', false)) options_.hair = !options_.hair;
        }
        if (io.WantCaptureMouse || !w || !h) return;
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Right))
            cam.AddOrbitDelta(-io.MouseDelta.x * .008f, io.MouseDelta.y * .006f, true);
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
            cam.PanOrbit(io.MouseDelta.x, io.MouseDelta.y, static_cast<float>(w), static_cast<float>(h));
        if (io.MouseWheel != 0) cam.AddZoomDelta(io.MouseWheel, true);
    }

    void DrawPanel()
    {
        const auto display = ImGui::GetIO().DisplaySize;
        if (display.x < 200 || display.y < 120) return;
        const float width = (std::min)(17.2f * ImGui::GetFontSize(), display.x - 24);
        ImGui::SetNextWindowPos({display.x - 12, 12}, ImGuiCond_Always, {1, 0});
        ImGui::SetNextWindowSizeConstraints({width, 0}, {width, display.y - 24});
        ImGui::SetNextWindowCollapsed(display.x < 1050, ImGuiCond_Once);
        if (ImGui::Begin("Hair  /  Vulkan", nullptr, ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize))
        {
            const ImVec4 accent(.61f, .86f, .98f, 1);
            ImGui::TextColored(accent, "%u strands   /   %u points", options_.strands, options_.points);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##camera", Shots[options_.shot - 1].name))
            {
                for (unsigned i = 1; i <= ShotCount; ++i)
                    if (ImGui::Selectable(Shots[i - 1].name, i == options_.shot)) SelectShot(i);
                ImGui::EndCombo();
            }
            ImGui::Checkbox("Show strands   [G]", &options_.hair);
            if (options_.hair)
            {
                int mode = static_cast<int>(hair_.debugView);
                ImGui::SetNextItemWidth(-1);
                if (ImGui::Combo("##mode", &mode, "Beauty\0Coverage\0Tile load\0Depth slices\0Guides - tip displacement\0"))
                    hair_.debugView = static_cast<unsigned>(mode);
                const auto slider = [](const char* label, float& value, float lo, float hi) {
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.3f);
                    if (ImGui::SliderFloat(label, &value, lo, hi, "%.2f")) value = std::clamp(value, lo, hi);
                };
                slider("Width", hair_.widthScale, .25f, 2.5f);
                slider("Gloss", hair_.gloss, 0, 1);
                slider("Brightness", hair_.brightness, .25f, 3.0f);
                if (ImGui::CollapsingHeader("Hair shadows"))
                {
                    ImGui::Checkbox("Cast on surfaces", &hair_.castShadows);
                    ImGui::Checkbox("Self-shadow", &hair_.selfShadows);
                    ImGui::Checkbox("Hide hair, keep cast", &hair_.shadowOnly);
                    int lights = static_cast<int>(hair_.shadowLightCount);
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::Combo("##shadowLights", &lights, "No shadows\0Studio4\0Studio4 + Studio5\0"))
                        hair_.shadowLightCount = static_cast<unsigned>(lights);
                    const auto choice = [](const char* label, unsigned& value, const auto& choices, const char* names) {
                        int index = static_cast<int>(std::find(std::begin(choices), std::end(choices), value) - std::begin(choices));
                        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.3f);
                        if (ImGui::Combo(label, &index, names)) value = choices[index];
                    };
                    choice("Map size", hair_.shadowSize, ShadowSizes, "Auto\0" "256\0" "512\0" "1024\0");
                    choice("Strands", hair_.shadowStep, ShadowSteps, "Auto\0All\0Half\0Quarter\0Eighth\0");
                    slider("Strength", hair_.shadowStrength, 0, 1);
                    slider("Density", hair_.shadowDensity, 0, 2);
                    const auto stats = hair_.GetShadowStats();
                    if (stats.lights)
                        ImGui::TextDisabled("%u maps  %u px  1/%u  Cached %u", stats.lights, stats.size, stats.step, stats.reuses);
                }
            }
            motion_.Panel();
            ImGui::Separator();
            if (timing_.contains("gpu_ms"))
            {
                ImGui::Text("View GPU     %6.2f ms", timing_.at("gpu_ms").get<double>());
                if (timing_.contains("hair_gpu_ms"))
                    ImGui::TextColored(accent, "Hair GPU     %6.2f ms", timing_.at("hair_gpu_ms").get<double>());
            }
            if (timing_.contains("hair_sim_gpu_ms"))
                ImGui::Text("Sim %.2f  Deform %.2f ms", timing_["hair_sim_gpu_ms"].get<double>(),
                    timing_["hair_deform_gpu_ms"].get<double>());
            if (timing_.contains("hair_shadow_gpu_ms"))
                ImGui::Text("Shadow maps  %6.2f ms", timing_["hair_shadow_gpu_ms"].get<double>());
            ImGui::TextDisabled("LMB head    RMB orbit");
            ImGui::TextDisabled("MMB pan     Wheel zoom");
            ImGui::TextDisabled("1-7 camera   R reset    H hide");
        }
        ImGui::End();
    }

    Options options_;
    AgentServer& agent_;
    Scene scene_;
    DigitalHumanModel model_;
    PortraitStudio studio_;
    DigitalHumanRenderer renderer_;
    HairPass hair_;
    HairSample::HairMotion motion_;
    int replayTick_ = 0;
    float elapsed_ = 0;
    bool hairVisible_ = true;
    std::unique_ptr<SceneAgentBridge> bridge_;
    ImageSettings image_;
    json timing_;
    bool complete_ = false;
};
} // namespace

int wmain(int argc, wchar_t** argv)
{
    try
    {
        Options o;
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring arg = argv[i];
            const auto next = [&]() {
                if (++i >= argc) throw std::runtime_error("Missing command line argument.");
                return std::wstring(argv[i]);
            };
            const auto count = [&](unsigned lo, unsigned hi) {
                const auto text = next();
                size_t n = 0;
                const auto v = std::stoull(text, &n);
                if (n != text.size() || v < lo || v > hi) throw std::runtime_error("Invalid numeric argument.");
                return static_cast<unsigned>(v);
            };
            const auto number = [&](float lo, float hi) {
                const auto text = next();
                size_t n = 0;
                const float v = std::stof(text, &n);
                if (n != text.size() || !std::isfinite(v) || v < lo || v > hi)
                    throw std::runtime_error("Invalid material parameter.");
                return v;
            };
            if (arg == L"--renderer")
            {
                if (next() != L"vulkan") throw std::runtime_error("HairSample supports Vulkan only.");
            }
            else if (arg == L"--check-groom") o.checkGroom = true;
            else if (arg == L"--smoke") o.smoke = true;
            else if (arg == L"--headless") o.headless = true;
            else if (arg == L"--asset") o.asset = fs::absolute(next());
            else if (arg == L"--render") o.render = fs::absolute(next());
            else if (arg == L"--report") o.report = fs::absolute(next());
            else if (arg == L"--width") o.width = count(64, 4096);
            else if (arg == L"--height") o.height = count(64, 4096);
            else if (arg == L"--strands") o.strands = count(1, 524288);
            else if (arg == L"--points") o.points = count(8, 128);
            else if (arg == L"--frames") { o.frames = count(1, 10000); o.batch = true; }
            else if (arg == L"--warmup") { o.warmup = count(0, 10000); o.batch = true; }
            else if (arg == L"--shot") o.shot = count(1, ShotCount);
            else if (arg == L"--no-hair") o.hair = false;
            else if (arg == L"--no-hair-shadows") o.castShadows = o.selfShadows = false;
            else if (arg == L"--no-cast-shadow") o.castShadows = false;
            else if (arg == L"--no-self-shadow") o.selfShadows = false;
            else if (arg == L"--shadow-only") o.shadowOnly = true;
            else if (arg == L"--shadow-maps") { o.shadowMaps = fs::absolute(next()); o.batch = true; }
            else if (arg == L"--shadow-lights") o.shadowLightCount = count(0, 2);
            else if (arg == L"--shadow-size")
            {
                o.shadowSize = count(0, 1024);
                if (std::find(std::begin(ShadowSizes), std::end(ShadowSizes), o.shadowSize) == std::end(ShadowSizes))
                    throw std::runtime_error("Expected shadow size 0, 256, 512 or 1024.");
            }
            else if (arg == L"--shadow-step")
            {
                o.shadowStep = count(0, 8);
                if (std::find(std::begin(ShadowSteps), std::end(ShadowSteps), o.shadowStep) == std::end(ShadowSteps))
                    throw std::runtime_error("Expected shadow step 0, 1, 2, 4 or 8.");
            }
            else if (arg == L"--shadow-strength") o.shadowStrength = number(0, 1);
            else if (arg == L"--shadow-density") o.shadowDensity = number(0, 2);
            else if (arg == L"--hide-ui") o.hideUi = true;
            else if (arg == L"--gloss") o.gloss = number(0, 1);
            else if (arg == L"--brightness") o.brightness = number(.25f, 3);
            else if (arg == L"--width-scale") o.widthScale = number(.25f, 2.5f);
            else if (arg == L"--debug-view") o.debugView = count(0, 4);
            else if (arg == L"--motion")
            {
                const auto s = fs::path(next()).u8string();
                const auto mode = std::find(std::begin(Motions),std::end(Motions),s);
                if (mode == std::end(Motions)) throw std::runtime_error("Unknown motion.");
                o.motion = static_cast<int>(mode-std::begin(Motions));
            }
            else if (arg == L"--no-simulation") o.simulation = false;
            else if (arg == L"--wind") o.wind = number(-1,1);
            else if (arg == L"--sequence") { o.sequence = fs::absolute(next()); o.batch = true; }
            else if (arg == L"--capture-every") o.captureEvery = count(1,600);
            else if (arg == L"--agent-pipe" || arg == L"--ipc-pipe") o.pipe = next();
            else if (arg == L"--agent-mode")
            {
                const auto mode = next();
                if (mode != L"dev" && mode != L"readonly") throw std::runtime_error("Invalid agent mode.");
                o.readOnly = mode == L"readonly";
            }
            else if (arg == L"--help")
            {
                std::cout << "HairSample --renderer vulkan [--asset PROFILE.json] [--shot 1..7] [--hide-ui]\n"
                             "  [--width W --height H] [--strands N --points 8..128] [--no-hair]\n"
                             "  [--gloss N --brightness N --width-scale N] [--debug-view 0..4]\n"
                             "  [--no-hair-shadows] [--no-cast-shadow] [--no-self-shadow] [--shadow-only]\n"
                             "  [--shadow-maps DIR] (write the four transmission layers per active light)\n"
                             "  [--shadow-lights 0..2] [--shadow-size 0|256|512|1024] [--shadow-step 0|1|2|4|8]\n"
                             "  [--shadow-strength 0..1] [--shadow-density 0..2] (size/step 0 selects auto)\n"
                             "  [--motion manual|turn|nod|tilt|whip|wind|combined|drag] [--wind -1..1] [--no-simulation]\n"
                             "  [--sequence DIR --capture-every N] (60 Hz replay)\n"
                             "  [--render FILE.png --report FILE.json] [--frames N --warmup N]\n"
                             "  [--agent-pipe NAME --agent-mode dev|readonly] [--headless] [--smoke] [--check-groom]\n";
                return EXIT_SUCCESS;
            }
            else throw std::runtime_error("Unknown argument. Try --help.");
        }
        if (o.checkGroom)
        {
            std::string error;
            if (HairSample::ValidateGroom(error, o.strands, o.points) && HairSample::ValidateHairMotion(error)) return EXIT_SUCCESS;
            std::cerr << error << '\n';
            return EXIT_FAILURE;
        }
        if (o.strands * o.points > 4194304)
            throw std::runtime_error("Maximum groom size is 4,194,304 points.");
        o.batch |= o.smoke || !o.render.empty() || !o.report.empty() || (o.headless && o.pipe.empty());
        if (o.batch && !o.pipe.empty()) throw std::runtime_error("Cannot run a batch with an Agent pipe.");
        if (o.report.empty() && !o.render.empty()) o.report = fs::path(o.render).concat(".report.json");
        if (o.asset.empty())
        {
            o.asset = StudioProfile();
            if (!fs::is_regular_file(o.asset))
            {
                std::cerr << "Missing dev/data/sample/digitalhuman/girl/girl.json. Use --asset to locate the portrait pack.\n";
                return o.smoke ? 77 : EXIT_FAILURE;
            }
        }

        RegisterEngineCVars();
        AgentServer server;
        server.SetMode(o.readOnly ? AgentMode::ReadOnly : AgentMode::Dev);
        AgentPipeOptions pipe{o.pipe, &server};
        HairApplication app(o, server);
        WindowsApplicationOptions window;
        window.title = L"AuroraEngine | Hair Sample";
        window.width = static_cast<int>(o.width);
        window.height = static_cast<int>(o.height);
        window.rendererOverride = RendererType::Vulkan;
        window.perMonitorDpi = true;
        window.headless = o.headless || o.batch;
        if (o.batch) window.captureFrame = [&] { return app.RunBatch(); };
        else if (!o.pipe.empty()) window.agentPipe = &pipe;
        return RunWindowsApplication("", window);
    }
    catch (const std::exception& e)
    {
        std::cerr << "HairSample: " << e.what() << '\n';
        return EXIT_FAILURE;
    }
}
