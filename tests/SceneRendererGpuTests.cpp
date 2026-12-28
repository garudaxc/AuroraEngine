// This host deliberately has no Sample includes, external geometry or AgentServer.
#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "PlatformWin.h"
#include "Render/FrameReadback.h"
#include "Render/SceneRenderer.h"
#include "AtmosphereGpuCases.h"
#include "Shader/ShaderPackPaths.h"
#include "System/Platform.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>

namespace
{
using namespace Aurora;

struct Report final : SceneFrameObserver
{
    SceneFrameInfo info;
    std::uint32_t published = 0, draws = 0;
    bool submitted = false;
    float aspect = 0;
    ExtractedCamera camera;
    ViewLights lighting; // GPU handles are borrowed until the next Render.

    void Publish(const ExtractedRenderScene& scene, const SceneFrameInfo& frame,
        const ScopedSceneCounters& counters) override
    {
        ++published;
        info = frame;
        camera = scene.camera;
        lighting = scene.lighting;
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

// Brute-force all cluster/light pairs without using the compute shader's
// grouping logic. Each sphere can enter any number of depth slices.
bool CompareMasks(const Report& report)
{
    const auto& v = report.lighting;
    const auto& g = v.grid;
    if (!v.active || !v.masks || !v.table || !v.localCount)
        return Fail("Cluster build inactive: " + v.fallback);
    const auto count = static_cast<size_t>(g.columns) * g.rows * g.slices;
    std::vector<float> mask(count * g.words);
    if (!GRenderDevice->ReadTexture2D(*v.masks, mask.data(), mask.size() * sizeof(float)))
        return Fail("Cluster mask readback failed.");
    struct Sphere { Vector3f center; float range; unsigned slot; };
    std::vector<Sphere> spheres;
    const auto& c = report.camera;
    const Vector3f right{c.view._11,c.view._21,c.view._31};
    const Vector3f up{c.view._12,c.view._22,c.view._32};
    for (const auto& l : v.candidates)
    {
        if (l.light.type == LightType::Directional || l.slot < 0) continue;
        const auto p = l.light.position - c.eye;
        spheres.push_back({{p.Dot(right), p.Dot(up), p.Dot(c.forward)},
            l.light.range, static_cast<unsigned>(l.slot)});
    }
    if (spheres.size() != v.localCount) return Fail("Selected local light count mismatch.");
    int peak = 0;
    for (unsigned z = 0; z < g.slices; ++z)
        for (unsigned y = 0; y < g.rows; ++y)
            for (unsigned x = 0; x < g.columns; ++x)
            {
                Vector3f lo, hi;
                g.Bounds(x,y,z,lo,hi);
                const auto* bits = mask.data() + ((z * g.rows + y) * g.columns + x) * g.words;
                unsigned groups = 0;
                int contained = 0;
                for (unsigned j = 1; j < g.words; ++j)
                {
                    if (!(bits[j] >= 0 && bits[j] <= 65535 && bits[j] == std::floor(bits[j])))
                        return Fail("Cluster member mask is not an exact 16-bit integer.");
                    unsigned word = static_cast<unsigned>(bits[j]);
                    if (word) groups |= 1u << (j - 1);
                    while (word) { ++contained; word &= word - 1; }
                }
                if (bits[0] != static_cast<float>(groups)) return Fail("Cluster group mask mismatch.");
                peak = (std::max)(peak, contained);
                int observed = 0;
                for (const auto& sphere : spheres)
                {
                    const auto& p = sphere.center;
                    const Vector3f closest{std::clamp(p.x,lo.x,hi.x), std::clamp(p.y,lo.y,hi.y), std::clamp(p.z,lo.z,hi.z)};
                    const float dist = std::sqrt((p - closest).LengthSQ());
                    const auto word = static_cast<unsigned>(bits[1 + sphere.slot / 16]);
                    const bool included = (word & (1u << (sphere.slot % 16))) != 0;
                    observed += included;
                    const float tolerance = (std::max)(0.00025f, 0.000025f * hi.z);
                    if ((!included && dist <= sphere.range) || (included && dist > sphere.range + tolerance))
                        return Fail("Cluster disagreement at tile " + std::to_string(x) + "," +
                            std::to_string(y) + " slice " + std::to_string(z) + " slot " +
                            std::to_string(sphere.slot));
                }
                if (observed != contained) return Fail("Cluster references an unallocated local light.");
            }
    if (!peak || v.maxClusterLights != peak) return Fail("Incorrect exact peak cluster count.");
    std::cout << "Forward+ checked " << count << " clusters x " << spheres.size()
              << " lights; peak " << peak << ".\n";
    return true;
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
        if (!CheckLighting(w, h)) return false;
        if (!AtmosphereGpuCases::Check(*assets_)) return false;
        std::cout << "HDR, shadow, subviewport, error propagation and reinitialization passed. "
                  << red << " red pixels.\n";
        return true;
    }

private:
    bool CheckLighting(unsigned width, unsigned height)
    {
        auto& post = *scene_.FindFirstComponent<PostProcessComponent>();
        post.fxaaEnabled_ = false;
        post.bloom_.enabled = false;
        auto& key = *scene_.FindFirstComponent<LightComponent>();
        key.priority_ = 100;
        key.intensity_ = 0.5f;
        auto& env = *scene_.FindFirstComponent<EnvironmentComponent>();
        env.fog_.enabled = false;
        // Exercise the public PS and the compute grid even without terrain or Hi-Z.
        SceneViewRequest view(width, height);
        Report report;
        view.observer = &report;
        view.exactGpuStats = true;
        std::vector<LightComponent*> locals;
        const auto lamp = [&](LightType kind, Vector3f pos, float intensity, float range) {
            auto& n = scene_.CreateNode("Lamp" + std::to_string(locals.size()));
            n.SetWorldPosition(pos);
            n.LookAt({0,0,0.75f});
            auto& l = n.AddComponent<LightComponent>();
            l.lightType_ = kind;
            l.castShadows_ = false;
            l.range_ = range;
            l.intensity_ = intensity;
            l.sourceRadius_ = 0.04f;
            locals.push_back(&l);
        };
        const auto draw = [&](bool clustered, FramePixels& pixels) {
            post.forwardPlus_.enabled = clustered;
            const auto result = renderer_.Render(scene_, view);
            if (!result) return Fail(result.stage + " " + result.error);
            if (report.lighting.active != clustered)
                return Fail("Incorrect forward lighting path: " + report.lighting.fallback);
            if (!ReadRenderFrame(pixels)) return Fail("Clustered image readback failed.");
            return true;
        };
        const auto difference = [](const FramePixels& a, const FramePixels& b) {
            double total = 0;
            for (unsigned y = 164; y < 196; ++y)
                for (unsigned x = 304; x < 336; ++x)
                    for (unsigned c = 0; c < 3; ++c)
                    {
                        const auto i = (y * a.width + x) * 4 + c;
                        total += std::abs(static_cast<int>(a.rgba[i]) - static_cast<int>(b.rgba[i]));
                    }
            return total / (32 * 32 * 3);
        };

        FramePixels off, legacy, clustered, fifth, restored;
        if (!draw(true, off)) return false;
        if (report.lighting.localCount || report.lighting.masks || report.lighting.maxClusterLights != 0)
            return Fail("Empty light table retained old cluster data.");
        lamp(LightType::Point, {-0.5f,-1.6f,1.2f}, 0.7f, 2.5f);
        lamp(LightType::Spot, {0.5f,-1.4f,1.2f}, 0.6f, 2.8f);
        lamp(LightType::Point, {0.3f,-1.7f,0.3f}, 0.5f, 2.8f);
        if (!draw(false, legacy) || !draw(true, clustered) || !CompareMasks(report)) return false;
        if (difference(legacy, clustered) > 1.25 || difference(off, clustered) < 1.0)
            return Fail("Four-light reference differs or locals did not affect the sphere.");
        lamp(LightType::Point, {0,-1.6f,0.9f}, 12.0f, 3.5f);
        if (!draw(true, fifth)) return false;
        if (report.lighting.localCount != 4 || difference(fifth, clustered) < 1.0)
            return Fail("The fifth light did not change the shaded surface.");

        // Fill every 16-bit word including slot 255. Vary range, angular spread
        // and depth so an X/Y transpose or a stale camera-relative buffer fails.
        for (unsigned i = 0; i < 253; ++i)
            lamp(i & 1 ? LightType::Point : LightType::Spot,
                {(int(i % 17) - 8) * 0.23f, 4.0f + float(i % 41), float(i % 7) * 0.19f},
                0.01f, 0.2f + 0.17f * float(i % 9));
        if (!draw(true, clustered) || !CompareMasks(report)) return false;
        if (report.lighting.localCount != 256 || report.lighting.visibleLocal != 257)
            return Fail("Clustered capacity selection mismatch.");
        for (auto* l : locals) l->SetEnabled(false);
        if (!draw(true, restored)) return false;
        if (report.lighting.masks || report.lighting.localCount || difference(off, restored) > 0.5)
            return Fail("Removing all local lights left stale illumination.");
        return true;
    }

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
