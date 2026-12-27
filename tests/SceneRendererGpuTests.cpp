// This host deliberately has no Sample includes, external geometry or AgentServer.
#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "PlatformWin.h"
#include "Render/FrameReadback.h"
#include "Render/SceneRenderer.h"
#include "Shader/ShaderPackPaths.h"
#include "System/Platform.h"
#include <algorithm>
#include <cmath>
#include <iostream>

namespace
{
using namespace Aurora;

struct Report final : SceneFrameObserver
{
    SceneFrameInfo info;
    std::uint32_t published = 0, draws = 0;
    bool submitted = false;
    float aspect = 0;

    void Publish(const ExtractedRenderScene& scene, const SceneFrameInfo& frame,
        const ScopedSceneCounters& counters) override
    {
        ++published;
        info = frame;
        draws = counters.draws;
        aspect = scene.camera.proj._22 / scene.camera.proj._11;
        submitted = scene.dynamicModels.size() == 1 && scene.dynamicModels.front().submittedDraws > 0;
    }
};

bool Fail(const std::string& message)
{
    std::cerr << "SceneRendererGpuTests: " << message << '\n';
    return false;
}

class RendererTest final : public Application
{
public:
    explicit RendererTest(bool vk) : Application("SceneRendererGpuTests"), vk_(vk) {}

    void OnConfigureStartup() override
    {
        if (std::getenv("GA_TEST_VK_VALIDATION"))
            GetCommandSystem().SetCVarText("r.Vulkan.ValidationLayer", "true", CVarSource::Code);
    }

    bool OnInitApp() override
    {
        std::string error;
        assets_ = OpenShaderAssets({}, FindShaderPack(GetExecutableDirectory(), "fbxviewer", vk_), error);
        if (!assets_) return Fail(error);
        auto& node = scene_.CreateNode("View");
        auto& camera = node.AddComponent<CameraComponent>();
        camera.isPrimary_ = true;
        node.SetWorldPosition({0, -4, 1.4f});
        node.LookAt({0, 0, 0.75f});
        auto& sun = scene_.CreateNode("Key").AddComponent<LightComponent>();
        sun.castShadows_ = true;
        sun.intensity_ = 3.0f;
        sun.SetDirectionToLight({0.45f, -0.5f, 0.7f}, error);
        auto& env = scene_.CreateNode("Environment").AddComponent<EnvironmentComponent>();
        env.infiniteGroundEnabled_ = true;
        auto& post = scene_.CreateNode("Post").AddComponent<PostProcessComponent>();
        post.fxaaEnabled_ = true;
        post.shadowMode_ = SceneShadowMode::ShadowMap;
        auto& ball = scene_.CreateNode("Ball");
        ball.SetWorldPosition({0, 0, 0.75f});
        auto& model = ball.AddComponent<ModelComponent>();
        model.source_ = ModelSource::Primitive;
        model.primitiveKind_ = PrimitiveKind::Sphere;
        model.primitiveSize_ = {1.5f, 1.5f, 1.5f};
        model.overrideMaterial_ = true;
        model.baseColor_ = {0.85f, 0.02f, 0.01f, 1};
        return renderer_.Initialize(*assets_, scene_, error) || Fail(error);
    }

    void OnShutdownApp() override
    {
        renderer_.Reset();
        assets_.reset();
    }

    bool Run()
    {
        uint32 w = 0, h = 0;
        GRenderDevice->GetFrameBufferSize(w, h);
        if (w != 640 || h != 360) return Fail("Unexpected framebuffer size.");
        SceneViewRequest view(w, h);
        Report report;
        view.observer = &report;
        view.viewport = {120, 40, 480, 240};
        const auto first = renderer_.Render(scene_, view);
        if (!first) return Fail(first.stage + " " + first.error);
        if (report.published != 1 || !report.submitted || !report.draws || !report.info.hdr ||
            !report.info.shadowMap || !first.fxaa || std::abs(report.aspect - 2.0f) > 0.001f ||
            report.info.left != 120 || report.info.top != 40 || report.info.width != 480 || report.info.height != 240)
            return Fail("Incorrect HDR, shadow or subviewport report.");
        FramePixels pixels;
        if (!ReadRenderFrame(pixels) || pixels.width != w || pixels.height != h ||
            pixels.rgba.size() != static_cast<size_t>(w) * h * 4)
            return Fail("No rendered pixels.");
        size_t red = 0;
        for (unsigned y = 130; y < 190; ++y)
            for (unsigned x = 330; x < 390; ++x)
            {
                const auto* p = &pixels.rgba[4 * (x + w * y)];
                red += p[0] > 40 && p[0] > p[1] * 1.3f && p[0] > p[2] * 1.3f;
            }
        if (red < 500) return Fail("The submitted red sphere is missing from the central crop.");
        auto invalid = view;
        invalid.viewport.width = 0;
        if (renderer_.Render(scene_, invalid).status != FrameStatus::Skipped || report.published != 1)
            return Fail("A skipped frame published a snapshot.");
        SceneDrawSource fault;
        unsigned attempts = 0;
        fault.afterDynamic = [&](const SceneDrawContext& ctx) {
            ++attempts;
            ctx.error = "intentional draw failure";
            return false;
        };
        const auto failed = renderer_.Render(scene_, view, nullptr, &fault);
        if (failed.status != FrameStatus::Failed || failed.error != "intentional draw failure" ||
            report.published != 1 || attempts != 1)
            return Fail("A failed draw was replayed or published.");
        renderer_.Reset();
        if (renderer_.Render(scene_, view).status != FrameStatus::Failed || report.published != 1)
            return Fail("A reset renderer retained its device state.");
        std::string error;
        if (!renderer_.Initialize(*assets_, scene_, error)) return Fail(error);
        const auto last = renderer_.Render(scene_, SceneViewRequest(w, h));
        if (!last || last.requestId <= first.requestId || !last.hdr || !last.shadowMap)
            return Fail("Failed to reinitialize for a full view without any observer: " + last.error);
        std::cout << "HDR, shadow, subviewport, error propagation and reinitialization passed. "
                  << red << " red pixels.\n";
        return true;
    }

private:
    bool vk_;
    Scene scene_;
    std::unique_ptr<IShaderAssetLibrary> assets_;
    SceneRenderer renderer_;
};
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2 || (std::wstring(argv[1]) != L"vulkan" && std::wstring(argv[1]) != L"dx11"))
        return EXIT_FAILURE;
    const bool vk = std::wstring(argv[1]) == L"vulkan";
    RendererTest app(vk);
    WindowsApplicationOptions window;
    window.width = 640;
    window.height = 360;
    window.rendererOverride = vk ? RendererType::Vulkan : RendererType::DirectX11;
    window.headless = true;
    window.captureFrame = [&] { return app.Run(); };
    return RunWindowsApplication("", window);
}
