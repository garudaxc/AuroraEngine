#include "Core/AgentServer.h"
#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/SimulationControl.h"
#include "FbxPreview.h"
#include "Render/FrameReadback.h"
#include "Render/GPUParticleSystem.h"
#include "Render/Gui.h"
#include "Render/HdrScene.h"
#include "Render/ProfilerOverlay.h"
#include "Render/SceneInspectorUi.h"
#include "Render/SceneRenderExtractor.h"
#include "Render/TextureGen/TextureGraph.h"
#include "Scene/Scene.h"
#include "Scene/SceneAgentBridge.h"
#include "Scene/SceneComponents.h"
#include "PlatformWin.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>

namespace
{
using namespace Aurora;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

constexpr uint32 MaxParticles = 4000000;
constexpr float FixedStep = 1.0f / 60.0f;

struct GalaxyParams
{
    uint32 count = 1000000, gasCount = 200000, seed = 42, initialize = 1;
    float dt = FixedStep, time = 0, gravity = 16, innerRadius = 1.2f;
    float outerRadius = 14, disturbance = 0.16f, drag = 0.024f, thickness = 0.16f;
    Vector4f gasSize{0.08f, 0.40f, 0.035f, 0.13f};
    Vector4f dustSize{0.007f, 0.024f, 0.015f, 2.6f};
    Vector4f gasLow{0.15f, 0.075f, 0.68f, 0.68f}, gasHigh{0.08f, 0.57f, 1.0f, 0.95f};
    Vector4f dustLow{0.96f, 0.43f, 0.14f, 0.58f}, dustHigh{0.46f, 0.67f, 1.0f, 0.93f};
};
static_assert(sizeof(GalaxyParams) == 144);

struct SampleParticle
{
    Vector3f position;
    uint32 seed;
    Vector3f velocity;
    uint32 generation;
};
static_assert(sizeof(SampleParticle) == 32);

struct Options
{
    RendererType renderer = IRenderDevice::GetDefaultType();
    bool benchmark = false, smoke = false;
    unsigned width = 1920, height = 1080;
    double warmup = 5, seconds = 30;
    uint32 seed = 42;
    std::vector<uint32> counts;
    fs::path csv, png;
    std::wstring agentPipe;
    bool headless = false;
    bool agentReadOnly = false;
    bool Offscreen() const { return benchmark || smoke || !png.empty(); }
    const char* Backend() const { return renderer == RendererType::Vulkan ? "vulkan" : "dx11"; }
};

class ParticleViewer final : public Application
{
public:
    explicit ParticleViewer(const Options& options) : Application("ParticleViewer"), options_(options)
    {
        BuildDefaultScene();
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
            const auto dir = FbxViewer::ExecutableDirectory();
            const bool vk = options_.renderer == RendererType::Vulkan;
            std::string error;
            auto assets = OpenShaderAssets({}, dir / (vk ? "fbxviewer.vulkan.shaderpack" : "fbxviewer.shaderpack"), error);
            if (!assets)
                return Fail(error);
            galaxy_ = assets->Load("galaxy-particles", error);
            const auto billboards = assets->Load("particle-billboard", error);
            if (!galaxy_ || !billboards || !render_.Create(*GRenderDevice, *billboards) ||
                !hdr_.Create(*assets, nullptr, error))
                return Fail(error.empty() ? "Could not initialize particle shaders." : error);
            textures_ = std::make_unique<TextureGenerator>(
                dir / (vk ? "texturegen.vulkan.shaderpack" : "texturegen.shaderpack"));
            auto graph = TextureGraph::Load(dir / "particle-clouds.json");
            TextureGenParams texture;
            texture.width = texture.height = 128;
            texture.seed = ParticlesComp().seed_;
            density_ = textures_->Generate(graph, texture);
            if (!density_)
                return Fail("TextureGen did not generate the cloud density texture.");
            return options_.Offscreen() || EnableGui(CPlatform::MainScreen);
        }
        catch (const std::exception& error)
        {
            return Fail(error.what());
        }
    }

    void OnShutdownApp() override
    {
        agentBridge_.reset();
        hdr_.Reset();
        render_ = {};
        particles_ = {};
        galaxy_.reset();
        density_.reset();
        textures_.reset();
    }

    void OnRender() override
    {
        if (options_.Offscreen())
            return;
        GuiNewFrame();
        Controls();
        uint viewW = 0, viewH = 0;
        GRenderDevice->GetFrameBufferSize(viewW, viewH);
        profilerOverlay_.Draw({0.0f, 0.0f, static_cast<float>(viewW), static_cast<float>(viewH), 1.0f});
        if (!Draw(false))
            PostQuitMessage(EXIT_FAILURE);
    }

    void OnUpdate(float dt) override
    {
        frameDt_ = std::clamp(dt, 0.0f, 0.067f);
        if (dt > 0)
        {
            frameMs_ = frameMs_ * 0.95 + dt * 50;
            presentationElapsed_ += dt;
            if (presentationElapsed_ >= 1)
            {
                const auto stats = GRenderDevice->GetPresentationStats();
                presentedFps_ = (stats.queued - presentedBefore_) / presentationElapsed_;
                presentedBefore_ = stats.queued;
                skipped_ = stats.skipped;
                presentationElapsed_ = 0;
            }
        }
    }

    bool RunOffscreen()
    {
        auto& pc = ParticlesComp();
        if (!options_.benchmark && !options_.smoke && !Draw(true))
            return false;
        if (options_.smoke && !Smoke())
            return false;
        if (!options_.benchmark && options_.smoke && !options_.png.empty() && !Draw(true))
            return false;
        bool success = true;
        if (options_.benchmark)
        {
            std::ofstream file;
            if (!options_.csv.empty())
            {
                file.open(options_.csv);
                if (!file)
                    return Fail("Could not open benchmark report.");
            }
            std::ostream& csv = file.is_open() ? static_cast<std::ostream&>(file) : std::cout;
            csv << "backend,width,height,particles,gas,dust,seed,dt,warmup_s,frames,seconds,average_fps,"
                   "mean_frame_ms,p95_frame_ms,simulation_gpu_ms,draw_gpu_ms,post_gpu_ms,particle_bytes,status\n";
            const auto counts = options_.counts.empty() ? std::vector<uint32>{100000, 1000000, 2000000} : options_.counts;
            for (const auto count : counts)
            {
                pc.count_ = count;
                pc.RequestReset();
                if (!Draw(true) || !GRenderDevice->FinishFrame())
                    return false;
                RunResult warmup{}, run{};
                if (!Measure(options_.warmup, warmup))
                    return false;
                pc.RequestReset();
                if (!Draw(true) || !GRenderDevice->FinishFrame() || !Measure(options_.seconds, run))
                    return false;
                const double meanFps = run.frames / run.seconds;
                const bool acceptance = count == 1000000 && width_ == 1920 && height_ == 1080 &&
                    options_.seconds >= 30 && options_.warmup >= 5;
                const bool pass = meanFps >= 60;
                const uint32 gasCount = static_cast<uint32>(pc.count_ * pc.gasRatio_);
                csv << options_.Backend() << ',' << width_ << ',' << height_ << ',' << count << ',' << gasCount
                    << ',' << count - gasCount << ',' << pc.seed_ << ',' << FixedStep << ',' << options_.warmup
                    << ',' << run.frames << ',' << run.seconds << ',' << meanFps << ',' << 1000 / meanFps << ',' << run.p95
                    << ',' << run.gpu[0] << ',' << run.gpu[1] << ',' << run.gpu[2] << ',' << particles_.AllocatedBytes()
                    << ',' << (acceptance ? (pass ? "pass" : "fail") : "measured") << '\n';
                csv.flush();
                success &= !acceptance || pass;
            }
            if (!csv)
                return Fail("Could not write benchmark report.");
        }

        if (!options_.png.empty())
        {
            FramePixels frame;
            std::string error;
            if (!ReadRenderFrame(frame) || !FbxViewer::SavePreviewPng(frame, options_.png, error))
                return Fail(error.empty() ? "Could not capture particle frame." : error);
        }
        return success;
    }

    void AttachAgent(AgentServer& server)
    {
        SceneAgentHooks hooks;
        hooks.onSceneMutated = [this](std::string_view) {
            SimulationControl::Get().SetRandomSeed(ParticlesComp().seed_);
        };
        hooks.onSceneRestored = [this](Scene& s) {
            if (const auto* n = s.FindByPath("/MainCamera"))
                cameraNodeId_ = n->Id();
            if (const auto* n = s.FindByPath("/PostProcess"))
                postNodeId_ = n->Id();
            if (const auto* n = s.FindByPath("/GalaxyParticles"))
            {
                particleNodeId_ = n->Id();
                inspector_.SelectNode(particleNodeId_);
            }
        };
        agentBridge_ = std::make_unique<SceneAgentBridge>(scene_, std::move(hooks));
        agentBridge_->Attach(server);
        inspector_.SelectNode(particleNodeId_);
    }

private:
    struct RunResult
    {
        size_t frames = 0;
        double seconds = 0, p95 = 0;
        std::array<double, 3> gpu{{-1, -1, -1}};
    };

    void BuildDefaultScene()
    {
        scene_.Clear(false);

        SceneNode& camNode = scene_.CreateNode("MainCamera", &scene_.Root(), SceneNodeFlags::Locked);
        cameraNodeId_ = camNode.Id();
        auto& cam = camNode.AddComponent<CameraComponent>();
        cam.isPrimary_ = true;
        cam.fovDeg_ = 0.72f * (180.0f / Mathf::PI);
        cam.nearPlane_ = 0.08f;
        cam.farPlane_ = 300.0f;
        cam.clearColor_ = Vector4f(0.002f, 0.003f, 0.008f, 1.0f);
        cam.rigMode_ = CameraRigMode::Orbit;
        cam.orbitTarget_ = cam.orbitGoalTarget_ = Vector3f::ZERO;
        cam.orbitDistance_ = cam.orbitTargetDistance_ = 45.0f;
        cam.orbitYaw_ = cam.orbitGoalYaw_ = -1.22f;
        cam.orbitPitch_ = cam.orbitGoalPitch_ = 0.68f;
        cam.minPitch_ = 0.03f;
        cam.maxPitch_ = 1.54f;
        cam.minDistance_ = 2.0f;
        cam.maxDistance_ = 120.0f;
        cam.SyncNodeFromRig();

        SceneNode& ppNode = scene_.CreateNode("PostProcess", &scene_.Root(), SceneNodeFlags::Locked);
        postNodeId_ = ppNode.Id();
        auto& pp = ppNode.AddComponent<PostProcessComponent>();
        pp.exposureEv_ = 0.45f;
        pp.fxaaEnabled_ = false;
        pp.bloom_.enabled = true;
        pp.bloom_.intensity = 0.25f;

        SceneNode& particleNode = scene_.CreateNode("GalaxyParticles", &scene_.Root(), SceneNodeFlags::Locked);
        particleNodeId_ = particleNode.Id();
        auto& pc = particleNode.AddComponent<ParticleSystemComponent>();
        pc.seed_ = options_.seed;
        pc.count_ = options_.counts.empty() ? 1000000u : options_.counts.front();
        pc.gasRatio_ = 0.2f;
        pc.RequestReset();
    }

    CameraComponent& CameraComp()
    {
        if (SceneNode* n = scene_.FindById(cameraNodeId_))
            if (auto* c = n->GetComponent<CameraComponent>())
                return *c;
        if (auto* c = scene_.FindPrimaryCamera())
            return *c;
        SceneNode& n = scene_.CreateNode("MainCamera", &scene_.Root(), SceneNodeFlags::Locked);
        cameraNodeId_ = n.Id();
        return n.AddComponent<CameraComponent>();
    }

    PostProcessComponent& PostProcessComp()
    {
        if (SceneNode* n = scene_.FindById(postNodeId_))
            if (auto* p = n->GetComponent<PostProcessComponent>())
                return *p;
        if (auto* p = scene_.FindFirstComponent<PostProcessComponent>(false))
            return *p;
        SceneNode& n = scene_.CreateNode("PostProcess", &scene_.Root(), SceneNodeFlags::Locked);
        postNodeId_ = n.Id();
        return n.AddComponent<PostProcessComponent>();
    }

    ParticleSystemComponent& ParticlesComp()
    {
        if (SceneNode* n = scene_.FindById(particleNodeId_))
            if (auto* p = n->GetComponent<ParticleSystemComponent>())
                return *p;
        if (auto* p = scene_.FindFirstComponent<ParticleSystemComponent>(false))
            return *p;
        SceneNode& n = scene_.CreateNode("GalaxyParticles", &scene_.Root(), SceneNodeFlags::Locked);
        particleNodeId_ = n.Id();
        return n.AddComponent<ParticleSystemComponent>();
    }

    void SyncParamsFromComponent(const ParticleSystemComponent& pc, GalaxyParams& out)
    {
        out.count = std::clamp(pc.count_, 1u, MaxParticles);
        out.gasCount = static_cast<uint32>(out.count * std::clamp(pc.gasRatio_, 0.0f, 1.0f));
        out.seed = pc.seed_;
        out.gravity = pc.gravity_;
        out.innerRadius = pc.innerRadius_;
        out.outerRadius = pc.outerRadius_;
        out.disturbance = pc.disturbance_;
        out.drag = pc.drag_;
        out.thickness = pc.thickness_;
        out.gasSize = pc.gasSizeRange_;
        out.dustSize = pc.dustSizeRange_;
        out.gasLow = pc.gasColorLow_;
        out.gasHigh = pc.gasColorHigh_;
        out.dustLow = pc.dustColorLow_;
        out.dustHigh = pc.dustColorHigh_;
    }

    static bool Fail(const std::string& message)
    {
        std::cerr << message << '\n';
        if (GLog)
            GLog->Error("%s", message.c_str());
        return false;
    }

    bool Measure(double duration, RunResult& result)
    {
        if (duration <= 0)
            return true;
        std::vector<double> frameTimes;
        std::array<double, 3> sum{};
        size_t gpuSamples = 0;
        const auto start = Clock::now();
        auto now = start;
        do
        {
            const auto before = now;
            if (!Draw(true) || !GRenderDevice->FinishFrame())
                return false;
            now = Clock::now();
            frameTimes.push_back(std::chrono::duration<double, std::milli>(now - before).count());
            std::array<double, 3> timing;
            if (GRenderDevice->GetFrameStageTimes(timing))
            {
                for (size_t i = 0; i < sum.size(); ++i)
                    sum[i] += timing[i];
                ++gpuSamples;
            }
            result.seconds = std::chrono::duration<double>(now - start).count();
        } while (result.seconds < duration);
        result.frames = frameTimes.size();
        std::sort(frameTimes.begin(), frameTimes.end());
        result.p95 = frameTimes[static_cast<size_t>(std::ceil(frameTimes.size() * 0.95)) - 1];
        if (gpuSamples)
            for (size_t i = 0; i < sum.size(); ++i)
                result.gpu[i] = sum[i] / gpuSamples;
        return true;
    }

    bool Smoke()
    {
        auto& pc = ParticlesComp();
        const ParticleSystemComponent saved = pc;
        struct RestoreGuard
        {
            ParticleViewer& owner;
            ParticleSystemComponent snapshot;
            ~RestoreGuard()
            {
                owner.ParticlesComp() = snapshot;
                owner.ParticlesComp().RequestReset();
            }
        } guard{*this, saved};

        pc.count_ = 8193;
        pc.gasOpacity_ = 3.0f;
        pc.gasRatio_ = 0.2f;
        pc.paused_ = false;
        pc.RequestReset();
        if (!Draw(true))
            return false;

        std::vector<SampleParticle> first(pc.count_), now(pc.count_);
        if (!particles_.ReadState(first.data(), first.size() * sizeof(SampleParticle)))
            return Fail("Could not read initial particle state.");
        for (size_t i = 0; i < first.size(); ++i)
        {
            const auto r = first[i].position.Length();
            const auto v = first[i].velocity.Length();
            if (!(r >= pc.innerRadius_ && r <= pc.outerRadius_ * 1.001f &&
                std::abs(v - std::sqrt(pc.gravity_ / r)) < 1e-4f))
                return Fail("Particle initialization differs from circular orbit.");
            // Verify Z-up disk orientation: vertical Z extent is bounded by sin(thickness)*r.
            const float maxZ = r * std::sin(pc.thickness_) * 1.05f + 1e-4f;
            if (std::abs(first[i].position.z) > maxZ)
                return Fail("Particle Z-up disk orientation check failed.");
        }
        // Raise the absorption radius to exercise regeneration quickly.
        pc.innerRadius_ = pc.outerRadius_ * 0.58f;
        params_.innerRadius = pc.innerRadius_;
        for (int n = 0; n < 16; ++n)
            if (!Draw(true) || !GRenderDevice->FinishFrame())
                return false;
        if (!particles_.ReadState(now.data(), now.size() * sizeof(SampleParticle)))
            return Fail("Could not read updated particle state.");
        size_t regenerated = 0;
        const uint32 gasCount = static_cast<uint32>(pc.count_ * pc.gasRatio_);
        for (size_t i = 0; i < now.size(); ++i)
        {
            const auto r = now[i].position.Length();
            if (!std::isfinite(r) || !std::isfinite(now[i].velocity.Length()))
                return Fail("Non-finite orbit state.");
            if (i < gasCount)
                regenerated += now[i].generation > 0 ? 1 : 0;
            else if (now[i].generation || std::abs(r - first[i].position.Length()) > 0.005f)
                return Fail("Unexpected solid orbit drift.");
        }
        if (!regenerated)
            return Fail("Gas particles did not regenerate.");

        pc.paused_ = true;
        frameDt_ = 0.03f;
        accumulator_ = FixedStep;
        if (!Draw(false) || !particles_.ReadState(first.data(), first.size() * sizeof(SampleParticle)) ||
            std::memcmp(first.data(), now.data(), now.size() * sizeof(SampleParticle)) != 0)
            return Fail("Paused particle state changed.");
        pc.paused_ = false;

        FramePixels frame;
        if (!ReadRenderFrame(frame))
            return Fail("Could not check rendered pixels.");
        size_t colored = 0;
        for (size_t i = 0; i < frame.rgba.size(); i += 4)
            colored += (std::max)({frame.rgba[i], frame.rgba[i + 1], frame.rgba[i + 2]}) > 30 ? 1 : 0;
        if (colored < 10)
            return Fail("Particle draw did not produce a visible image.");
        if (!CheckShortOrbits())
            return false;
        std::cout << options_.Backend() << " smoke passed (Z-up), regenerated " << regenerated
                  << " particles, " << colored << " colored pixels\n";
        return true;
    }

    bool CheckShortOrbits()
    {
        constexpr uint32 count = 257;
        GPUParticleSystem test;
        if (!test.Create(*GRenderDevice, *galaxy_, sizeof(SampleParticle), sizeof(GalaxyParams), count))
            return Fail("Could not allocate the orbit test buffers.");
        GalaxyParams orbit;
        orbit.count = count;
        orbit.gasCount = 0;
        orbit.innerRadius = 0.8f;
        orbit.outerRadius = 1.8f;
        std::array<SampleParticle, count> initial{}, later{};
        if (!test.Step(&orbit, count, 128) || !test.ReadState(initial.data(), sizeof(initial)))
            return Fail("Could not initialize short orbits.");

        orbit.initialize = 0;
        for (int i = 0; i < 600; ++i)
        {
            orbit.time += orbit.dt;
            if (!test.Step(&orbit, count, 128) || (i % 16 == 15 && !GRenderDevice->FinishFrame()))
                return Fail("Short orbit integration failed.");
        }
        if (!test.ReadState(later.data(), sizeof(later)))
            return Fail("Could not read short orbits.");
        for (size_t i = 0; i < later.size(); ++i)
        {
            const float reference = initial[i].position.Length();
            const float radius = later[i].position.Length();
            if (!std::isfinite(radius) || std::abs(radius - reference) > 0.015f * reference)
                return Fail("Short orbit drift exceeded 1.5 percent.");
        }
        return true;
    }

    bool Draw(bool fixed)
    {
        auto& device = *GRenderDevice;
        device.GetFrameBufferSize(width_, height_);
        if (!width_ || !height_)
            return Fail("Render target has zero size.");

        auto& pc = ParticlesComp();
        const auto& pp = PostProcessComp();
        SyncParamsFromComponent(pc, params_);

        device.MarkFrameStage(0);
        {
            GA_PROFILE_SCOPE_CAT("Particle::Simulate", ProfileCategory::Render);
            if (pc.resetRequested_ || allocatedCount_ != params_.count || !particles_.Instances())
            {
                if (allocatedCount_ != params_.count || !particles_.Instances())
                {
                    if (!particles_.Create(device, *galaxy_, sizeof(SampleParticle), sizeof(params_), params_.count))
                        return Fail("Could not allocate GPU particle buffers for the requested count.");
                    allocatedCount_ = params_.count;
                }
                params_.time = 0.0f;
                params_.initialize = 1;
                if (!particles_.Step(&params_, params_.count, 128))
                    return Fail("Particle initialization failed.");
                params_.initialize = 0;
                pc.simTime_ = 0.0f;
                pc.resetRequested_ = false;
                pc.appearanceDirty_ = false;
                accumulator_ = 0.0f;
            }
            else
            {
                if (!fixed && pc.paused_)
                    accumulator_ = 0.0f;
                else
                    accumulator_ += fixed ? FixedStep : frameDt_ * pc.timeScale_;
                for (int i = 0; i < 8 && accumulator_ >= FixedStep; ++i)
                {
                    accumulator_ -= FixedStep;
                    params_.dt = FixedStep;
                    params_.time += FixedStep;
                    if (!particles_.Step(&params_, params_.count, 128))
                        return Fail("Particle simulation failed.");
                    pc.simTime_ = params_.time;
                    pc.appearanceDirty_ = false;
                }
                accumulator_ = (std::min)(accumulator_, FixedStep);
                if (pc.appearanceDirty_)
                {
                    params_.dt = 0.0f;
                    if (!particles_.Step(&params_, params_.count, 128))
                        return Fail("Particle appearance update failed.");
                    pc.appearanceDirty_ = false;
                }
            }
        }

        const float aspect = static_cast<float>(width_) / static_cast<float>(height_);
        const ExtractedRenderScene extracted = ExtractRenderScene(scene_, aspect);
        const ParticleCamera particleCam{
            extracted.camera.viewProj,
            Vector4f(extracted.camera.right.x, extracted.camera.right.y, extracted.camera.right.z, 0.0f),
            Vector4f(extracted.camera.up.x, extracted.camera.up.y, extracted.camera.up.z, 0.0f),
        };

        device.MarkFrameStage(1);
        GA_PROFILE_SCOPE_CAT("Particle::Render", ProfileCategory::Render);
        const Color clear(extracted.camera.clearColor.x, extracted.camera.clearColor.y,
            extracted.camera.clearColor.z, 1.0f);
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, clear);
        bool drawn = false;
        std::string error;
        const bool post = hdr_.Draw(width_, height_, nullptr, pp.exposureEv_, pp.bloom_, [&] {
            const auto& instances = *particles_.Instances();
            drawn = render_.Draw(instances, 0, params_.gasCount, particleCam, density_.get(), pc.gasOpacity_) &&
                render_.Draw(instances, params_.gasCount, params_.count - params_.gasCount, particleCam, nullptr, 1.0f);
            device.MarkFrameStage(2);
        }, error);
        if (post)
            device.MarkFrameStage(3);
        return (drawn && post) || Fail(error.empty() ? "Particle draw failed." : error);
    }

    void Controls()
    {
        GA_PROFILE_SCOPE_CAT("ParticleViewer::Controls", ProfileCategory::UI);
        auto& io = ImGui::GetIO();
        if (!io.WantCaptureMouse)
        {
            auto& cam = CameraComp();
            if (ImGui::IsMouseDragging(0))
                cam.AddOrbitDelta(-io.MouseDelta.x * 0.008f, io.MouseDelta.y * 0.008f, true);
            if (ImGui::IsMouseDragging(1))
                cam.PanOrbit(io.MouseDelta.x, io.MouseDelta.y, static_cast<float>(width_), static_cast<float>(height_));
            if (io.MouseWheel != 0.0f)
                cam.AddZoomDelta(io.MouseWheel, true);
        }

        ImGui::SetNextWindowSize(ImVec2(340, 540), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("ParticleViewer (Z-up Scene)"))
        {
            ImGui::Text("%s  |  %.1f FPS  |  %.2f ms", options_.Backend(),
                frameMs_ > 0 ? 1000 / frameMs_ : 0, frameMs_);
            if (GRenderDevice->GetFrameStageTimes(gpuTimes_))
            {
                hasGpuTimes_ = true;
                static constexpr const char* kStageNames[3] = {"Simulation", "Draw", "Post"};
                Profiler::Get().SetGpuStageTimes(kStageNames, gpuTimes_.data(), 3);
            }
            if (hasGpuTimes_)
                ImGui::Text("GPU ms  %.2f sim  %.2f draw  %.2f post", gpuTimes_[0], gpuTimes_[1], gpuTimes_[2]);
            ImGui::Text("Queued %.1f FPS  |  Skipped %llu", presentedFps_, static_cast<unsigned long long>(skipped_));
            ImGui::Separator();
            inspector_.DrawContents(scene_, agentBridge_.get());
        }
        ImGui::End();
    }

    Options options_;
    Scene scene_;
    NodeId cameraNodeId_ = InvalidNodeId;
    NodeId postNodeId_ = InvalidNodeId;
    NodeId particleNodeId_ = InvalidNodeId;
    std::unique_ptr<SceneAgentBridge> agentBridge_;
    SceneInspectorUi inspector_;

    GalaxyParams params_;
    uint32 allocatedCount_ = 0;
    GPUParticleSystem particles_;
    ParticleRenderer render_;
    HdrScene hdr_;
    std::shared_ptr<const ShaderAsset> galaxy_;
    std::unique_ptr<TextureGenerator> textures_;
    std::shared_ptr<Texture> density_;
    uint width_ = 1920, height_ = 1080;
    float accumulator_ = 0, frameDt_ = 0;
    std::array<double, 3> gpuTimes_{};
    ProfilerOverlay profilerOverlay_;
    double frameMs_ = 0, presentationElapsed_ = 0, presentedFps_ = 0;
    uint64 presentedBefore_ = 0, skipped_ = 0;
    bool hasGpuTimes_ = false;
};

unsigned ParseUnsigned(const std::wstring& value, unsigned low, unsigned high)
{
    size_t read = 0;
    const auto number = std::stoull(value, &read);
    if (read != value.size() || number < low || number > high)
        throw std::runtime_error("Invalid numeric command line argument.");
    return static_cast<unsigned>(number);
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    try
    {
        Options options;
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring arg = argv[i];
            const auto value = [&]() {
                if (++i == argc)
                    throw std::runtime_error("Missing command line argument.");
                return std::wstring(argv[i]);
            };
            if (arg == L"--renderer")
            {
                const auto renderer = value();
                if (renderer != L"dx11" && renderer != L"vulkan")
                    throw std::runtime_error("Expected dx11 or vulkan.");
                options.renderer = renderer == L"dx11" ? RendererType::DirectX11 : RendererType::Vulkan;
            }
            else if (arg == L"--benchmark") options.benchmark = true;
            else if (arg == L"--smoke") options.smoke = true;
            else if (arg == L"--count") options.counts.push_back(ParseUnsigned(value(), 1, MaxParticles));
            else if (arg == L"--width") options.width = ParseUnsigned(value(), 64, 4096);
            else if (arg == L"--height") options.height = ParseUnsigned(value(), 64, 4096);
            else if (arg == L"--seed") options.seed = ParseUnsigned(value(), 0, UINT32_MAX);
            else if (arg == L"--seconds") options.seconds = ParseUnsigned(value(), 1, 600);
            else if (arg == L"--warmup") options.warmup = ParseUnsigned(value(), 0, 60);
            else if (arg == L"--csv") options.csv = fs::absolute(value());
            else if (arg == L"--png") options.png = fs::absolute(value());
            else if (arg == L"--agent-pipe" || arg == L"--ipc-pipe") options.agentPipe = value();
            else if (arg == L"--agent-mode")
            {
                const auto mode = value();
                if (mode == L"readonly") options.agentReadOnly = true;
                else if (mode == L"dev") options.agentReadOnly = false;
                else throw std::runtime_error("Expected --agent-mode readonly|dev.");
            }
            else if (arg == L"--headless") options.headless = true;
            else if (arg == L"--help")
            {
                std::cout << "ParticleViewer --renderer dx11|vulkan [--count N] [--width W --height H]\n"
                             "  --benchmark [--count N ...] [--warmup S --seconds S] [--csv FILE]\n"
                             "  --png FILE --smoke --seed N\n"
                             "  [--agent-pipe NAME] [--agent-mode readonly|dev] [--headless]\n";
                return EXIT_SUCCESS;
            }
            else
                throw std::runtime_error("Unknown option. Use --help.");
        }
        AgentServer agentServer;
        AgentPipeOptions agentPipe;
        ParticleViewer app(options);
        WindowsApplicationOptions window;
        window.title = L"GaEngine ParticleViewer";
        window.width = options.width;
        window.height = options.height;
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
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
