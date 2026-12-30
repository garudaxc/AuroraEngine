#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "PlatformWin.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/PostProcess/HdrScene.h"
#include "Render/Particles/SceneParticlePass.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "System/Platform.h"
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>

namespace
{
using namespace Aurora;
struct SampleParticle
{
    Vector3f position;
    uint32 seed;
    Vector3f velocity;
    uint32 generation;
};
static_assert(sizeof(SampleParticle) == 32);

bool Fail(const std::string& message)
{
    std::cerr << message << '\n';
    return false;
}

class ParticleTest final : public Application
{
public:
    explicit ParticleTest(bool vk) : Application("ParticleGpuTests"), vk_(vk) {}

    void OnConfigureStartup() override
    {
        if (std::getenv("GA_TEST_VK_VALIDATION"))
            GetCommandSystem().SetCVarText("r.Vulkan.ValidationLayer", "true", CVarSource::Code);
    }

    bool OnInitApp() override
    {
        std::string error;
        assets_ = OpenShaderAssets({}, GetExecutableDirectory() /
            (vk_ ? "fbxviewer.vulkan.shaderpack" : "fbxviewer.shaderpack"), error);
        if (!assets_ || !hdr_.Create(*assets_, nullptr, error))
            return Fail(error);
        auto& cam = scene_.CreateNode("Camera").AddComponent<CameraComponent>();
        cam.isPrimary_ = true;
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
        return true;
    }

    void OnShutdownApp() override
    {
        pass_.Reset();
        hdr_.Reset();
        assets_.reset();
    }

    bool Run()
    {
        auto& pc = scene_.CreateNode("Particles").AddComponent<ParticleSystemComponent>();
        pc.count_ = 8193;
        pc.gasOpacity_ = 3.0f;
        if (!Advance() || !pass_.Stats().initialized)
            return Fail("Failed to initialize particles.");
        std::vector<SampleParticle> first(pc.count_), now(pc.count_);
        if (!pass_.System().ReadState(first.data(), first.size() * sizeof(SampleParticle)))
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
        for (int n = 0; n < 16; ++n)
            if (!Advance() || !GRenderDevice->FinishFrame())
                return false;
        if (!pass_.System().ReadState(now.data(), now.size() * sizeof(SampleParticle)))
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
        if (!Advance() || pass_.Stats().steps || !Render() || !pass_.System().ReadState(first.data(), first.size() * sizeof(SampleParticle)) ||
            std::memcmp(first.data(), now.data(), now.size() * sizeof(SampleParticle)) != 0)
            return Fail("Paused particle state changed.");
        pc.paused_ = false;
        const float time = pc.simTime_;
        pc.MarkAppearanceDirty();
        if (!Prepare() || !pass_.Stats().appearanceUpdated || pc.simTime_ != time ||
            !pass_.System().ReadState(first.data(), first.size() * sizeof(SampleParticle)) ||
            std::memcmp(first.data(), now.data(), now.size() * sizeof(SampleParticle)) != 0)
            return Fail("Zero-dt appearance refresh changed the simulation.");

        FramePixels frame;
        if (!ReadRenderFrame(frame))
            return Fail("Could not check rendered pixels.");
        size_t colored = 0;
        for (size_t i = 0; i < frame.rgba.size(); i += 4)
            colored += (std::max)({frame.rgba[i], frame.rgba[i + 1], frame.rgba[i + 2]}) > 30 ? 1 : 0;
        if (colored < 10)
            return Fail("Particle draw did not produce a visible image.");

        pc.count_ = 257;
        pc.innerRadius_ = 0.8f;
        pc.outerRadius_ = 1.8f;
        pc.gasRatio_ = 0;
        pc.RequestReset();
        std::array<SampleParticle, 257> initial{}, later{};
        if (!Prepare() || !pass_.System().ReadState(initial.data(), sizeof(initial)))
            return Fail("Could not initialize short orbits.");
        for (int i = 0; i < 600; ++i)
        {
            if (!Advance() || pass_.Stats().steps != 1 || (i % 16 == 15 && !GRenderDevice->FinishFrame()))
                return Fail("Short orbit integration failed.");
        }
        if (!pass_.System().ReadState(later.data(), sizeof(later)))
            return Fail("Could not read short orbits.");
        for (size_t i = 0; i < later.size(); ++i)
        {
            const float reference = initial[i].position.Length();
            const float radius = later[i].position.Length();
            if (!std::isfinite(radius) || std::abs(radius - reference) > 0.015f * reference)
                return Fail("Short orbit drift exceeded 1.5 percent.");
        }
        pc.SetEnabled(false);
        if (!Prepare() || pass_.System().AllocatedBytes() || pass_.Stats().draws)
            return Fail("Inactive system retained GPU buffers.");
        std::cout << "Particle compute, reset, pause, appearance, draw and orbit tests passed.\n";
        return true;
    }

private:
    bool Advance()
    {
        pass_.Update(ParticleSimulationSteps::FixedStep);
        return Prepare();
    }

    bool Prepare()
    {
        std::string error;
        return pass_.Prepare(ExtractRenderScene(scene_, 16.0f / 9.0f), *assets_, nullptr, {}, error) || Fail(error);
    }

    bool Render()
    {
        auto& device = *GRenderDevice;
        uint w = 0, h = 0;
        device.GetFrameBufferSize(w, h);
        device.SetViewport(0, 0, w, h);
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, Color::BLACK);
        bool drawn = false;
        std::string error;
        const bool ok = hdr_.Draw(w, h, nullptr, 0.45f, {}, [&] { drawn = pass_.Draw(error); }, error);
        return (drawn && ok) || Fail(error);
    }

    bool vk_;
    Scene scene_;
    SceneParticlePass pass_;
    HdrScene hdr_;
    std::unique_ptr<IShaderAssetLibrary> assets_;
};
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2 || (std::wstring(argv[1]) != L"vulkan" && std::wstring(argv[1]) != L"dx11"))
        return EXIT_FAILURE;
    const bool vk = std::wstring(argv[1]) == L"vulkan";
    ParticleTest app(vk);
    WindowsApplicationOptions window;
    window.width = 640;
    window.height = 360;
    window.rendererOverride = vk ? RendererType::Vulkan : RendererType::DirectX11;
    window.headless = true;
    window.captureFrame = [&] { return app.Run(); };
    return RunWindowsApplication("", window);
}
