#include "Core/AgentServer.h"
#include "Core/Application.h"
#include "Core/CheckpointRegistry.h"
#include "Core/CmdSystem.h"
#include "Core/InspectHub.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/SimulationControl.h"
#include "FbxPreview.h"
#include "Render/FrameReadback.h"
#include "Render/GPUParticleSystem.h"
#include "Render/Gui.h"
#include "Render/HdrScene.h"
#include "Render/ProfilerOverlay.h"
#include "Render/TextureGen/TextureGraph.h"
#include "PlatformWin.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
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
        params_.seed = options.seed;
        count_ = static_cast<int>(options.counts.empty() ? 1000000 : options.counts.front());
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
            texture.seed = params_.seed;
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
        hdr_.Reset();
        render_ = {};
        particles_ = {};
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
                count_ = static_cast<int>(count);
                reset_ = true;
                if (!Draw(true) || !GRenderDevice->FinishFrame())
                    return false;
                RunResult warmup{}, run{};
                if (!Measure(options_.warmup, warmup))
                    return false;
                reset_ = true;
                if (!Draw(true) || !GRenderDevice->FinishFrame() || !Measure(options_.seconds, run))
                    return false;
                const double meanFps = run.frames / run.seconds;
                const bool acceptance = count == 1000000 && width_ == 1920 && height_ == 1080 &&
                    options_.seconds >= 30 && options_.warmup >= 5;
                const bool pass = meanFps >= 60;
                csv << options_.Backend() << ',' << width_ << ',' << height_ << ',' << count << ',' << params_.gasCount
                    << ',' << count - params_.gasCount << ',' << params_.seed << ',' << FixedStep << ',' << options_.warmup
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

    struct AgentBindingGuard
    {
        ScopedInspectNode inspect;
        ScopedCheckpointProvider checkpoint;
    };

    AgentBindingGuard RegisterAgentSupport(AgentServer& server)
    {
        using nlohmann::json;
        auto buildStateJson = [this]() -> json {
            return json{
                {"count", count_},
                {"gas_count", params_.gasCount},
                {"seed", params_.seed},
                {"sim_time", params_.time},
                {"paused", paused_},
                {"camera", json{
                    {"yaw", yaw_},
                    {"pitch", pitch_},
                    {"distance", distance_},
                }},
            };
        };

        server.RegisterCommand(
            AgentCommandSpec{
                "particles.reset",
                "app",
                "Reset particle simulation time and reinitialize buffers with optional seed.",
                json{{"type", "object"}, {"properties", json{
                    {"seed", json{{"type", "integer"}, {"minimum", 0}}},
                }}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json& params, const AgentRequestContext&) -> AgentResponse {
                if (const auto it = params.find("seed"); it != params.end())
                {
                    if (!it->is_number_integer() && !it->is_number_unsigned())
                        return AgentResponse::Fail("invalid_params", "seed must be a nonnegative integer.");
                    const auto v = it->get<std::int64_t>();
                    if (v < 0 || v > UINT32_MAX)
                        return AgentResponse::Fail("invalid_params", "seed must fit in uint32.");
                    params_.seed = static_cast<uint32>(v);
                    SimulationControl::Get().SetRandomSeed(params_.seed);
                }
                params_.time = 0.0f;
                reset_ = true;
                server.BumpRevision("particles.reset");
                return AgentResponse::Ok(buildStateJson());
            });

        AgentBindingGuard guard;
        guard.inspect = ScopedInspectNode(InspectHub::Get(), "particles",
            "GPU particle simulation state and camera parameters.",
            [buildStateJson](AgentDetailLevel) -> json { return buildStateJson(); });
        guard.checkpoint = ScopedCheckpointProvider(CheckpointRegistry::Get(), "particles",
            CheckpointProvider{
                [this]() -> json {
                    return json{
                        {"count", count_},
                        {"seed", params_.seed},
                        {"sim_time", params_.time},
                        {"paused", paused_},
                        {"yaw", yaw_},
                        {"pitch", pitch_},
                        {"distance", distance_},
                    };
                },
                [this](const json& data, std::string& error) -> bool {
                    if (!data.is_object())
                    {
                        error = "Expected object for particles checkpoint.";
                        return false;
                    }
                    count_ = std::clamp(data.value("count", count_), 1, static_cast<int>(MaxParticles));
                    params_.seed = data.value("seed", params_.seed);
                    params_.time = data.value("sim_time", params_.time);
                    paused_ = data.value("paused", paused_);
                    yaw_ = data.value("yaw", yaw_);
                    pitch_ = data.value("pitch", pitch_);
                    distance_ = data.value("distance", distance_);
                    reset_ = true;
                    return true;
                },
            });
        return guard;
    }

private:
    struct RunResult
    {
        size_t frames = 0;
        double seconds = 0, p95 = 0;
        std::array<double, 3> gpu{{-1, -1, -1}};
    };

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
        struct StateGuard
        {
            ParticleViewer& owner;
            GalaxyParams params;
            int count;
            float opacity;
            float gasRatio;
            bool paused;
            float frameDt;
            float accumulator;
            ~StateGuard()
            {
                owner.params_ = params;
                owner.count_ = count;
                owner.opacity_ = opacity;
                owner.gasRatio_ = gasRatio;
                owner.paused_ = paused;
                owner.frameDt_ = frameDt;
                owner.accumulator_ = accumulator;
                owner.reset_ = true;
            }
        } guard{*this, params_, count_, opacity_, gasRatio_, paused_, frameDt_, accumulator_};

        count_ = 8193;
        opacity_ = 3.0f;
        gasRatio_ = 0.2f;
        reset_ = true;
        if (!Draw(true))
            return false;
        std::vector<SampleParticle> first(count_), now(count_);
        if (!particles_.ReadState(first.data(), first.size() * sizeof(SampleParticle)))
            return Fail("Could not read initial particle state.");
        for (size_t i = 0; i < first.size(); ++i)
        {
            const auto r = first[i].position.Length();
            const auto v = first[i].velocity.Length();
            if (!(r >= params_.innerRadius && r <= params_.outerRadius * 1.001f &&
                std::abs(v - std::sqrt(params_.gravity / r)) < 1e-4f))
                return Fail("Particle initialization differs from circular orbit.");
        }
        // Raise the absorption radius to exercise regeneration quickly.
        params_.innerRadius = params_.outerRadius * 0.58f;
        for (int n = 0; n < 16; ++n)
            if (!Draw(true) || !GRenderDevice->FinishFrame())
                return false;
        if (!particles_.ReadState(now.data(), now.size() * sizeof(SampleParticle)))
            return Fail("Could not read updated particle state.");
        size_t regenerated = 0;
        for (size_t i = 0; i < now.size(); ++i)
        {
            const auto r = now[i].position.Length();
            if (!std::isfinite(r) || !std::isfinite(now[i].velocity.Length()))
                return Fail("Non-finite orbit state.");
            if (i < params_.gasCount)
                regenerated += now[i].generation > 0 ? 1 : 0;
            else if (now[i].generation || std::abs(r - first[i].position.Length()) > 0.005f)
                return Fail("Unexpected solid orbit drift.");
        }
        if (!regenerated)
            return Fail("Gas particles did not regenerate.");
        paused_ = true;
        frameDt_ = 0.03f;
        accumulator_ = FixedStep;
        if (!Draw(false) || !particles_.ReadState(first.data(), first.size() * sizeof(SampleParticle)) ||
            std::memcmp(first.data(), now.data(), now.size() * sizeof(SampleParticle)) != 0)
            return Fail("Paused particle state changed.");
        paused_ = false;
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
        std::cout << options_.Backend() << " smoke passed, regenerated " << regenerated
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
        // Ten simulated seconds cover multiple periods even at the outer edge.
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

    ParticleCamera Camera() const
    {
        const Vector3f offset(std::sin(yaw_) * std::cos(pitch_), std::sin(pitch_),
            -std::cos(yaw_) * std::cos(pitch_));
        const Vector3f eye = focus_ + offset * distance_;
        const Vector3f forward = -offset;
        Vector3f right = Vector3f::Cross(Vector3f(0, 1, 0), forward);
        right.Normalize();
        const auto up = Vector3f::Cross(forward, right);
        return {Matrix4f::LookAtLH(eye, focus_, up) *
                    Matrix4f::PerspectiveFovLH(0.72f, float(width_) / float(height_), 0.08f, 300.0f),
            Vector4f(right.x, right.y, right.z, 0), Vector4f(up.x, up.y, up.z, 0)};
    }

    bool Draw(bool fixed)
    {
        auto& device = *GRenderDevice;
        device.GetFrameBufferSize(width_, height_);
        if (!width_ || !height_)
            return Fail("Render target has zero size.");
        device.MarkFrameStage(0);
        {
            GA_PROFILE_SCOPE_CAT("Particle::Simulate", ProfileCategory::Render);
            if (reset_)
            {
                if (params_.count != static_cast<uint32>(count_) || !particles_.Instances())
                {
                    // The window loop or benchmark completes earlier draws before replacing buffers.
                    if (!particles_.Create(device, *galaxy_, sizeof(SampleParticle), sizeof(params_), count_))
                        return Fail("Could not allocate GPU particle buffers for the requested count.");
                }
                params_.count = static_cast<uint32>(count_);
                params_.gasCount = static_cast<uint32>(count_ * gasRatio_);
                params_.time = 0;
                params_.initialize = 1;
                if (!particles_.Step(&params_, params_.count, 128))
                    return Fail("Particle initialization failed.");
                params_.initialize = 0;
                reset_ = appearanceChanged_ = false;
                accumulator_ = 0;
            }
            else
            {
                if (!fixed && paused_)
                    accumulator_ = 0;
                else
                    accumulator_ += fixed ? FixedStep : frameDt_ * rate_;
                for (int i = 0; i < 8 && accumulator_ >= FixedStep; ++i)
                {
                    accumulator_ -= FixedStep;
                    params_.dt = FixedStep;
                    params_.time += FixedStep;
                    if (!particles_.Step(&params_, params_.count, 128))
                        return Fail("Particle simulation failed.");
                    appearanceChanged_ = false;
                }
                accumulator_ = (std::min)(accumulator_, FixedStep);
                if (appearanceChanged_)
                {
                    params_.dt = 0;
                    if (!particles_.Step(&params_, params_.count, 128))
                        return Fail("Particle appearance update failed.");
                    appearanceChanged_ = false;
                }
            }
        }

        device.MarkFrameStage(1);
        GA_PROFILE_SCOPE_CAT("Particle::Render", ProfileCategory::Render);
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
            Color(0.002f, 0.003f, 0.008f, 1));
        const auto camera = Camera();
        bool drawn = false;
        std::string error;
        const bool post = hdr_.Draw(width_, height_, nullptr, exposure_, bloom_, [&] {
            const auto& instances = *particles_.Instances();
            drawn = render_.Draw(instances, 0, params_.gasCount, camera, density_.get(), opacity_) &&
                render_.Draw(instances, params_.gasCount, params_.count - params_.gasCount, camera, nullptr, 1);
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
            if (ImGui::IsMouseDragging(0))
            {
                yaw_ -= io.MouseDelta.x * 0.008f;
                pitch_ = std::clamp(pitch_ + io.MouseDelta.y * 0.008f, 0.03f, 1.54f);
            }
            if (ImGui::IsMouseDragging(1))
            {
                const auto cam = Camera();
                focus_ += (Vector3f(cam.right.x, cam.right.y, cam.right.z) * -io.MouseDelta.x +
                    Vector3f(cam.up.x, cam.up.y, cam.up.z) * io.MouseDelta.y) * (distance_ * 0.0015f);
            }
            distance_ = std::clamp(distance_ * std::exp(-io.MouseWheel * 0.12f), 2.0f, 100.0f);
        }

        ImGui::SetNextWindowSize(ImVec2(330, 0), ImGuiCond_FirstUseEver);
        ImGui::Begin("ParticleViewer");
        ImGui::Text("%s  |  %.1f FPS  |  %.2f ms", options_.Backend(),
            frameMs_ > 0 ? 1000 / frameMs_ : 0, frameMs_);
        if (GRenderDevice->GetFrameStageTimes(gpuTimes_))
        {
            hasGpuTimes_ = true;
            static constexpr const char* kStageNames[3] = {"Simulation", "Draw", "Post"};
            Profiler::Get().SetGpuStageTimes(kStageNames, gpuTimes_.data(), 3);
        }
        if (hasGpuTimes_)
            ImGui::Text("GPU ms  %.2f simulation  %.2f draw  %.2f post", gpuTimes_[0], gpuTimes_[1], gpuTimes_[2]);
        ImGui::Text("Queued %.1f FPS  |  Skipped %llu", presentedFps_, static_cast<unsigned long long>(skipped_));
        ImGui::Checkbox("Pause", &paused_);
        ImGui::SameLine();
        if (ImGui::Button("Reset"))
            reset_ = true;
        ImGui::SliderFloat("Time scale", &rate_, 0.1f, 4.0f);
        ImGui::Text("Changing count or gas fraction restarts the scene.");
        ImGui::SliderInt("Particle count", &count_, 10000, MaxParticles);
        if (ImGui::IsItemDeactivatedAfterEdit())
            reset_ = true;
        ImGui::SliderFloat("Gas fraction", &gasRatio_, 0, 1);
        if (ImGui::IsItemDeactivatedAfterEdit())
            reset_ = true;
        ImGui::SliderFloat("Gravity", &params_.gravity, 2, 24);
        ImGui::SliderFloat("Absorption radius", &params_.innerRadius, 0.9f, 4);
        ImGui::SliderFloat("Gas disturbance", &params_.disturbance, 0, 0.6f);
        ImGui::SliderFloat("Gas drag", &params_.drag, 0, 0.2f);
        appearanceChanged_ |= ImGui::DragFloatRange2("Gas size", &params_.gasSize.x, &params_.gasSize.y,
            0.001f, 0.002f, 0.5f);
        appearanceChanged_ |= ImGui::DragFloatRange2("Dust size", &params_.dustSize.x, &params_.dustSize.y,
            0.001f, 0.002f, 0.3f);
        appearanceChanged_ |= ImGui::ColorEdit3("Gas color A", &params_.gasLow.x);
        appearanceChanged_ |= ImGui::ColorEdit3("Gas color B", &params_.gasHigh.x);
        appearanceChanged_ |= ImGui::ColorEdit3("Dust color A", &params_.dustLow.x);
        appearanceChanged_ |= ImGui::ColorEdit3("Dust color B", &params_.dustHigh.x);
        ImGui::SliderFloat("Gas opacity", &opacity_, 0, 2);
        ImGui::SliderFloat("Exposure", &exposure_, -5, 5);
        ImGui::SliderFloat("Bloom", &bloom_.intensity, 0, 2);
        ImGui::End();
    }

    Options options_;
    GalaxyParams params_;
    GPUParticleSystem particles_;
    ParticleRenderer render_;
    HdrScene hdr_;
    std::shared_ptr<const ShaderAsset> galaxy_;
    std::unique_ptr<TextureGenerator> textures_;
    std::shared_ptr<Texture> density_;
    BloomSettings bloom_;
    uint width_ = 1920, height_ = 1080;
    int count_ = 1000000;
    float gasRatio_ = 0.2f, rate_ = 1, accumulator_ = 0, frameDt_ = 0, opacity_ = 1, exposure_ = 0.45f;
    float yaw_ = 0.35f, pitch_ = 0.89f, distance_ = 45;
    Vector3f focus_{0, 0, 0};
    std::array<double, 3> gpuTimes_{};
    ProfilerOverlay profilerOverlay_;
    double frameMs_ = 0, presentationElapsed_ = 0, presentedFps_ = 0;
    uint64 presentedBefore_ = 0, skipped_ = 0;
    bool paused_ = false, reset_ = true, appearanceChanged_ = false, hasGpuTimes_ = false;
};

uint32 Unsigned(const std::wstring& value, uint32 low, uint32 high)
{
    size_t read = 0;
    const auto number = std::stoull(value, &read);
    if (read != value.size() || number < low || number > high)
        throw std::runtime_error("Invalid command line number.");
    return static_cast<uint32>(number);
}
}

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
            else if (arg == L"--count") options.counts.push_back(Unsigned(value(), 1, MaxParticles));
            else if (arg == L"--width") options.width = Unsigned(value(), 64, 4096);
            else if (arg == L"--height") options.height = Unsigned(value(), 64, 4096);
            else if (arg == L"--seed") options.seed = Unsigned(value(), 0, UINT32_MAX);
            else if (arg == L"--seconds") options.seconds = Unsigned(value(), 1, 600);
            else if (arg == L"--warmup") options.warmup = Unsigned(value(), 0, 60);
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
        ParticleViewer app(options);
        WindowsApplicationOptions window;
        window.title = L"GaEngine ParticleViewer";
        window.width = options.width;
        window.height = options.height;
        window.rendererOverride = options.renderer;
        window.headless = options.headless;
        AgentServer agentServer;
        AgentPipeOptions agentPipe;
        ParticleViewer::AgentBindingGuard agentBinding;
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
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
