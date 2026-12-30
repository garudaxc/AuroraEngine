// This host deliberately has no Sample includes, external geometry or AgentServer.
#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "PlatformWin.h"
#include "Render/PostProcess/BloomPass.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/Reflections/ReflectionPyramid.h"
#include "Render/RHI/RhiDebug.h"
#include "Render/Pipeline/SceneRenderer.h"
#include "AtmosphereGpuCases.h"
#include "OceanGpuCases.h"
#include "Shader/ShaderPackPaths.h"
#include "System/Platform.h"
#include <algorithm>
#include <cmath>
#include <functional>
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
        const auto sphere = l.light.BoundingSphere();
        const auto p = Vector3f(sphere.x, sphere.y, sphere.z) - c.eye;
        spheres.push_back({{p.Dot(right), p.Dot(up), p.Dot(c.forward)},
            sphere.w, static_cast<unsigned>(l.slot)});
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

// Reuse the previous test's disabled lights. The receiver is a neutral wall
// facing -Y at y=0, seen head-on, with only direct lighting visible.
struct ForwardPlusPixels
{
    const std::vector<LightComponent*>& lights;
    const Report& report;
    std::function<bool(bool, FramePixels&)> draw;

    // Compare RGB across many tile boundaries, including unlit pixels. For a
    // sequence, also bound differences in the per-pixel changes between frames.
    static bool Match(const std::string& label, const FramePixels& actual, const FramePixels& expected,
        const FramePixels* lastActual = nullptr, const FramePixels* lastExpected = nullptr)
    {
        int peak = 0, temporal = 0, signal = 0;
        double error = 0;
        for (unsigned y = 60; y < 300; ++y)
        for (unsigned x = 160; x < 480; ++x)
        for (unsigned c = 0; c < 3; ++c)
        {
            const auto i = (y * actual.width + x) * 4 + c;
            const int delta = actual.rgba[i] - expected.rgba[i];
            peak = (std::max)(peak, std::abs(delta));
            error += std::abs(delta);
            signal = (std::max)(signal, int(expected.rgba[i]));
            if (lastActual && lastExpected)
            {
                const int previous = lastActual->rgba[i] - lastExpected->rgba[i];
                temporal = (std::max)(temporal, std::abs(delta - previous));
            }
        }
        error /= 320 * 240 * 3;
        if (signal < 32 || peak > 3 || temporal > 4 || error > 0.15)
            return Fail(label + " RGB reference peak=" + std::to_string(signal) +
                " max error=" + std::to_string(peak) + " mean=" + std::to_string(error) +
                " frame delta error=" + std::to_string(temporal));
        return true;
    }

    static double Center(const FramePixels& image, unsigned channel)
    {
        // Average the four samples straddling the camera axis.
        double total = 0;
        for (unsigned y = 179; y <= 180; ++y)
        for (unsigned x = 319; x <= 320; ++x)
            total += image.rgba[(y * image.width + x) * 4 + channel];
        return total * 0.25;
    }

    bool CheckClusterBudgets()
    {
        auto& vars = GetCommandSystem();
        auto set = [&](const char* name, const char* value) {
            return vars.SetCVarText(name, value, CVarSource::Code) == CVarSetResult::Applied;
        };
        // All 128 local lights overlap at the receiver. Compare every bit
        // against an unlimited readback with the same grid and light order.
        FramePixels pixels;
        auto read = [&](std::vector<float>& mask) {
            if (!draw(true, pixels)) return false;
            const auto& v = report.lighting;
            const auto& g = v.grid;
            if (!v.masks || v.localCount != 128 || g.words != 9 || g.slices != 16 || g.tile != 32)
                return Fail("Unexpected mobile light table or cluster grid.");
            mask.resize(size_t(g.rows) * g.columns * g.slices * g.words);
            return GRenderDevice->ReadTexture2D(*v.masks, mask.data(), mask.size() * sizeof(float));
        };
        std::vector<float> full, limited;
        if (!set("r.ForwardPlus.MaxLocalLights", "128") || !set("r.ForwardPlus.DepthSlices", "16") ||
            !read(full) || report.lighting.maxClusterLights != 128)
            return Fail("Full mobile light capacity was not retained.");
        for (unsigned limit : {8u, 17u})
        {
            if (!set("r.ForwardPlus.MaxLightsPerTile", std::to_string(limit).c_str()) ||
                !read(limited) || report.lighting.maxClusterLights != int(limit))
                return Fail("Cluster light limit was ignored.");
            for (size_t i = 0; i < full.size(); i += 9)
            {
                unsigned remaining = limit, groups = 0;
                for (unsigned j = 1; j < 9; ++j)
                {
                    unsigned word = static_cast<unsigned>(full[i + j]), expected = 0;
                    while (word && remaining)
                    {
                        expected |= word & (0u - word);
                        word &= word - 1;
                        --remaining;
                    }
                    if (expected) groups |= 1u << (j - 1);
                    if (limited[i + j] != float(expected)) return Fail("Unstable cluster light order.");
                }
                if (limited[i] != float(groups)) return Fail("Truncated cluster group mismatch.");
            }
        }
        // Changing only the depth slice count must replace the mask texture.
        if (!set("r.ForwardPlus.DepthSlices","17") || !draw(true,pixels) ||
            report.lighting.grid.slices != 17 || report.lighting.maxClusterLights != 17)
            return Fail("Depth-only grid resize failed.");
        const auto& grid = report.lighting.grid;
        auto heatmap = report.info.exportTargets.find("cluster_heatmap");
        std::vector<std::uint8_t> rgba;
        uint32 w = 0, h = 0;
        float lo = 0, hi = 0;
        std::string error;
        if (heatmap == report.info.exportTargets.end() || !heatmap->second(rgba,w,h,lo,hi,error) ||
            w != grid.columns * 4 || h != grid.rows * 5 || hi != 17 || rgba.back() != 0)
            return Fail("Partial heatmap row missing or invalid: " + error);
        return set("r.ForwardPlus.MaxLocalLights","0") && set("r.ForwardPlus.DepthSlices","0") &&
            set("r.ForwardPlus.MaxLightsPerTile","0");
    }

    bool Accumulation()
    {
        // Within each group the BRDF, attenuation and direction coincide.
        // Linearity in radiance gives an independent three-light reference
        // before tonemapping, even for the full 16 words of the cluster mask.
        const Vector3f positions[] = {{-0.45f,-1,0.15f}, {0.45f,-1,0.15f}, {0,-1,-0.4f}};
        for (unsigned count : {17u, 65u, 128u, 256u})
        {
            Vector3f sum[] = {Vector3f::ZERO, Vector3f::ZERO, Vector3f::ZERO};
            for (unsigned i = 0; i < count; ++i)
            {
                const unsigned group = i % 3;
                auto& l = *lights[i];
                l.SetEnabled(true);
                l.Owner()->SetWorldPosition(positions[group]);
                l.lightType_ = LightType::Point;
                l.priority_ = -int(i); // Fix the slot, independent of distance or node ID.
                l.range_ = 2.4f;
                l.sourceRadius_ = 0.04f;
                const float tint = 0.03f + 0.012f * float(i % 11);
                l.color_ = {group == 0 ? 1.0f : tint, group == 1 ? 1.0f : tint, group == 2 ? 1.0f : tint};
                l.intensity_ = (2.0f + 0.25f * float(i % 7)) / float(count);
                if (i == count - 1) l.intensity_ += 0.55f; // Detect a dropped last bit.
                sum[group] += l.color_ * l.intensity_;
            }
            FramePixels actual, expected;
            if (!draw(true, actual)) return false;
            if (report.lighting.localCount != count || report.lighting.maxClusterLights != int(count))
                return Fail("Missing overlapping lights for " + std::to_string(count));
            if (count == 128 && !CheckClusterBudgets()) return false;
            if (count == 256)
            {
                lights[255]->intensity_ = 0;
                FramePixels withoutLast;
                if (!draw(true, withoutLast)) return false;
                if (report.lighting.localCount != count || Center(actual, 0) - Center(withoutLast, 0) < 5)
                    return Fail("Updating slot 255 did not change the red channel.");
            }
            for (unsigned i = 3; i < count; ++i) lights[i]->SetEnabled(false);
            for (unsigned i = 0; i < 3; ++i)
            {
                lights[i]->color_ = sum[i];
                lights[i]->intensity_ = 1;
            }
            if (!draw(false, expected) || !Match("Overlapping lights " + std::to_string(count), actual, expected))
                return false;
        }
        std::cout << "Forward+ RGB accumulation matched 17/65/128/256 lights and slot 255.\n";
        return true;
    }

    bool SpotCone()
    {
        lights[1]->SetEnabled(false);
        lights[2]->SetEnabled(false);
        auto& light = *lights[0];
        light.Owner()->SetWorldPosition({0,-1,0});
        light.color_ = {1,1,1};
        light.innerConeDeg_ = 10;
        light.outerConeDeg_ = 30;
        // Compare with a point light of known power, independent of the shared
        // spot shader. t is cosine-space position from outer to inner cone.
        struct Sample { float t, power; };
        const Sample samples[] = {{1.1f,1}, {0.75f,0.84375f}, {0.5f,0.5f}, {0.25f,0.15625f}, {-0.2f,0}};
        double previous = 256;
        for (const auto& sample : samples)
        {
            constexpr float inner = 0.98480775f, outer = 0.86602540f; // cos(10°), cos(30°)
            const float cosine = outer + sample.t * (inner - outer);
            std::string error;
            if (!light.SetDirectionToLight({std::sqrt(1 - cosine*cosine), -cosine, 0}, error))
                return Fail(error);
            light.lightType_ = LightType::Spot;
            light.intensity_ = 1;
            FramePixels spot, point;
            if (!draw(true, spot)) return false;
            light.lightType_ = LightType::Point;
            light.intensity_ = sample.power;
            if (!draw(false, point)) return false;
            const double value = Center(spot, 1);
            if (std::abs(value - Center(point, 1)) > 2 || previous - value < 3 ||
                (sample.power == 0 && value > 1))
                return Fail("Spot cone t=" + std::to_string(sample.t) + " measured=" +
                    std::to_string(value) + " point reference=" + std::to_string(Center(point, 1)));
            previous = value;
        }
        std::cout << "Forward+ spot inner cone, three penumbra samples and outer cone matched.\n";
        return true;
    }

    bool LayeredBeams(Scene& scene, ModelComponent& wall, PostProcessComponent& post)
    {
        // Five active projectors without a sun. Only slot 4 shares the wall's
        // receiver layer. A small off-axis blocker shades the wall centre.
        wall.lightMask_ = 32;
        wall.shadowMask_ = 2;
        auto& node = scene.CreateNode("BeamBlocker");
        node.SetWorldPosition({-0.5f,-1,0});
        auto& blocker = node.AddComponent<ModelComponent>();
        blocker.source_ = ModelSource::Primitive;
        blocker.primitiveSize_ = {0.3f,0.3f,0.3f};
        blocker.shadowMask_ = 1;
        post.localShadowSize_ = 256;
        post.shadowMode_ = SceneShadowMode::ShadowMap;
        for (unsigned i = 0; i < 5; ++i)
        {
            auto& lamp = *lights[i];
            lamp.SetEnabled(true);
            lamp.priority_ = 10 - int(i);
            lamp.lightType_ = i < 2 ? LightType::Spot : LightType::Box;
            lamp.lightMask_ = i < 4 ? 1 : 32;
            lamp.shadowMask_ = 1;
            lamp.castShadows_ = true;
            lamp.boxWidth_ = lamp.boxHeight_ = 0.9f;
            lamp.range_ = 3.5f;
            lamp.intensity_ = 3;
            lamp.innerConeDeg_ = 10;
            lamp.outerConeDeg_ = 30;
            lamp.color_ = {1,1,1};
            lamp.Owner()->SetWorldPosition({-1,-2,0});
            lamp.Owner()->LookAt({0,0,0});
        }
        FramePixels shadow, lit, excluded, outside;
        if (!draw(true, shadow) || !CompareMasks(report)) return false;
        if (report.lighting.shadowTiles != 5 || !report.lighting.localAtlas ||
            report.lighting.sunId != InvalidNodeId || report.lighting.localCount != 5)
            return Fail("Five local shadow tiles without a directional light expected.");
        blocker.shadowMask_ = 2;
        if (!draw(true, lit)) return false;
        if (Center(lit, 1) < 30 || Center(shadow, 1) > Center(lit, 1) * 0.3)
            return Fail("Box projection caster mask did not change centre visibility.");
        wall.lightMask_ = 4;
        if (!draw(true, excluded) || Center(excluded, 1) > 1)
            return Fail("An excluded light affected a receiver.");
        wall.lightMask_ = 32;
        lights[4]->Owner()->LookAt({1.5f,0,0});
        if (!draw(true, outside) || Center(outside, 1) > 1)
            return Fail("A Box emitted light outside its projected bounds.");
        lights[4]->Owner()->LookAt({0,0,0});
        lights[4]->lightType_ = LightType::Spot;
        blocker.shadowMask_ = 1;
        if (!draw(true, shadow)) return false;
        wall.receiveShadow_ = false;
        if (!draw(true, lit) || Center(lit, 1) < 30 || Center(shadow, 1) > Center(lit, 1) * 0.3)
            return Fail("Spot projection or receiveShadow failed on the fifth light.");
        std::cout << "Forward+ Box bounds, layer masks and five local shadow tiles passed.\n";
        return true;
    }

    bool Motion(CameraComponent& camera)
    {
        auto& light = *lights[0];
        light.lightType_ = LightType::Point;
        light.range_ = 0.58f;
        light.intensity_ = 0.13f;
        // First record the legacy sequence, then run consecutive clustered
        // frames without switching paths or clearing the light table between them.
        constexpr unsigned frames = 13;
        const auto move = [&](unsigned i) {
            const float t = 2.0f * float(i) / float(frames - 1) - 1.0f;
            camera.Owner()->SetWorldPosition({0.85f*t, -4.0f - 0.65f*t, 0.55f*t});
            light.Owner()->SetWorldPosition({-0.15f*t, -0.28f - 0.04f*t, -0.12f*t});
        };
        FramePixels legacy[frames], last;
        for (unsigned i = 0; i < frames; ++i)
        {
            move(i);
            if (!draw(false, legacy[i])) return false;
        }
        int firstX = 0, firstY = 0, firstZ = 0;
        for (unsigned i = 0; i < frames; ++i)
        {
            move(i);
            FramePixels current;
            if (!draw(true, current) || !Match("Moving light frame " + std::to_string(i), current, legacy[i],
                i ? &last : nullptr, i ? &legacy[i-1] : nullptr)) return false;
            const auto& g = report.lighting.grid;
            const auto& c = report.camera;
            const float depth = -c.eye.y;
            const auto p = light.Owner()->WorldPosition() - c.eye;
            const int x = int((1 + p.x * c.proj._11 / depth) * current.width / (2 * g.tile));
            const int y = int((1 - p.z * c.proj._22 / depth) * current.height / (2 * g.tile));
            const int z = int(g.Slice(depth));
            if (!i) { firstX = x; firstY = y; firstZ = z; }
            if (i == frames - 1 && (std::abs(x-firstX) < 2 || std::abs(y-firstY) < 2 || std::abs(z-firstZ) < 2))
                return Fail("The illuminated wall patch did not cross multiple X/Y tiles and depth slices.");
            last = std::move(current);
        }
        std::cout << "Forward+ matched moving legacy light and frame differences across XYZ clusters.\n";
        return true;
    }
};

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
        // The failed draw still recorded commands that reference renderer-owned buffers.
        if (!GRenderDevice->FinishFrame()) return Fail("Cannot finish the failed draw before renderer reset.");
        renderer_.Reset();
        if (renderer_.Render(scene_, view).status != FrameStatus::Failed || report.published != 1)
            return Fail("A reset renderer retained its device state.");
        std::string error;
        if (!renderer_.Initialize(*assets_, scene_, error)) return Fail(error);
        const auto last = renderer_.Render(scene_, SceneViewRequest(w, h));
        if (!last || last.requestId <= first.requestId || !last.hdr || !last.shadowMap)
            return Fail("Failed to reinitialize for a full view without any observer: " + last.error);
        if (!CheckHdrPaths(w, h) || !CheckImage(w, h) || !CheckReflectionComposite(w, h)) return false;
        if (!CheckReflectionPyramid() || !CheckLighting(w, h)) return false;
        if (!AtmosphereGpuCases::Check(*assets_)) return false;
        if (!OceanGpuCases::Check(*assets_)) return false;
        std::cout << "HDR, shadow, subviewport, error propagation and reinitialization passed. "
                  << red << " red pixels.\n";
        return true;
    }

private:
    // Exercise the two HDR hooks in one view. The linear pass must see the
    // completed transparent draw and contribute to the resolved image.
    bool CheckReflectionComposite(unsigned width, unsigned height)
    {
        auto& post = *scene_.FindFirstComponent<PostProcessComponent>();
        auto& ball = *scene_.FindFirstComponent<ModelComponent>();
        const bool fxaa = post.fxaaEnabled_, ssr = post.reflections_.ssr, receiver = ball.ssrReceiver_;
        post.fxaaEnabled_ = false;
        post.reflections_.ssr = ball.ssrReceiver_ = true;
        SceneViewRequest view(width, height);
        view.image.renderScale = 1.5f;
        Report report;
        view.observer = &report;
        SceneDrawSource draws;
        std::string order;
        view.prepareLighting = [&](ViewLights& lights, const ExtractedCamera&, unsigned renderHeight,
                                   ViewTimings&, std::string& error) {
            order += 'L';
            if (renderHeight != height * 3 / 2 || lights.hairShadows[0].depth || lights.hairShadows[1].transmission)
            {
                error = "Lighting preparation received stale resources or an incorrect render size.";
                return false;
            }
            return true;
        };
        draws.beforeDynamic = [&](const SceneDrawContext&) { order += 'O'; return true; };
        draws.transparent = [&](const SceneDrawContext&) { order += 'T'; return true; };
        view.linearPass = [&](RenderTarget& color, RenderTarget& depth, const ExtractedCamera&,
                              ViewTimings&, std::string& error) {
            order += 'C';
            if (color.GetDesc().nWidth != width * 3 / 2 || depth.GetDesc().nHeight != height * 3 / 2 ||
                depth.GetDesc().nFormat != Surface::FMT_D32F)
            {
                error = "Linear composite received the wrong HDR attachments.";
                return false;
            }
            RenderPassDesc desc{};
            desc.colorTarget = &color;
            desc.clearColor = true;
            desc.clearColorValue = Color(0, 1, 0, 1);
            desc.debugName = "TestLinearComposite";
            const ScopedRenderPass pass(*GRenderDevice, desc);
            return static_cast<bool>(pass);
        };
        const auto result = renderer_.Render(scene_, view, nullptr, &draws);
        post.fxaaEnabled_ = fxaa;
        post.reflections_.ssr = ssr;
        ball.ssrReceiver_ = receiver;
        if (!result || order != "LOTC" || !report.info.pipeline.at("reflections").at("ssr").get<bool>())
            return Fail("Lighting, geometry, SSR and composite order failed: " + order + " " + result.error);
        FramePixels pixels;
        if (!ReadRenderFrame(pixels) || pixels.rgba.size() != size_t(width) * height * 4)
            return Fail("Missing linear composite readback.");
        const auto* center = &pixels.rgba[4 * ((height / 2) * width + width / 2)];
        if (center[1] < 80 || center[1] < center[0] * 2 || center[1] < center[2] * 2)
            return Fail("Linear composite did not reach the resolved image.");
        std::cout << "SSR, transparency and linear HDR composite passed in one supersampled view.\n";
        return true;
    }

    bool CheckReflectionPyramid()
    {
        // Odd axes and a final 2x1 level exercise both overlapping footprints
        // and singleton axes. Keep an unrelated logical output bound as in FXAA.
        constexpr unsigned width = 71, height = 39;
        auto& device = *GRenderDevice;
        auto outer = device.CreateColorTarget(width, height, Surface::FMT_R8G8B8A8);
        auto color = device.CreateColorTarget(width, height, Surface::FMT_A16B16G16R16F);
        auto depth = device.CreateDepthTarget(width, height, Surface::FMT_D32F);
        if (!outer || !color || !depth) return Fail("Missing reflection test targets.");
        ReflectionPyramid pyramid;
        std::string error;
        {
            RenderPassDesc pass{};
            pass.colorTarget = outer.get();
            pass.viewportWidth = width;
            pass.viewportHeight = height;
            const ScopedRenderPass enclosing(device, pass);
            if (!enclosing) return Fail("Missing reflection test outer pass.");
            {
                pass.colorTarget = color.get();
                pass.depthTarget = depth.get();
                pass.clearColor = pass.clearDepth = true;
                const ScopedRenderPass opaque(device, pass);
                if (!opaque) return Fail("Missing reflection test opaque pass.");
                PostProcessComponent post;
                post.fxaaEnabled_ = false;
                post.shadowMode_ = SceneShadowMode::Off;
                SceneViewRequest view(width, height);
                view.hdr = HdrPolicy::Disabled; // Draw the test sphere straight into the float target.
                view.clearOutput = false;
                view.postOverride = &post;
                const auto frame = renderer_.Render(scene_, view);
                if (!frame) return Fail("Reflection input draw failed: " + frame.error);
            }
            if (!pyramid.Prepare(*assets_, color.get(), depth.get(), error)) return Fail(error);
        }
        if (!pyramid.Color() || !pyramid.Depth() || pyramid.Color()->GetDesc().nMipLevels != 7 ||
            pyramid.Depth()->GetDesc().nMipLevels != 7)
            return Fail("Incorrect reflection mip chain length.");
        unsigned sw = width, sh = height;
        std::vector<float> z(sw * sh);
        std::vector<std::uint16_t> rgba(sw * sh * 4);
        if (!device.ReadTexture2D(*depth, z.data(), z.size() * sizeof(float)) ||
            !device.ReadTexture2D(*color, rgba.data(), rgba.size() * sizeof(std::uint16_t)) ||
            *std::min_element(z.begin(), z.end()) >= *std::max_element(z.begin(), z.end()))
            return Fail("Missing or uniform reflection test input.");

        for (unsigned mip = 0; mip < 7; ++mip)
        {
            const unsigned w = (std::max)(1u, width >> mip), h = (std::max)(1u, height >> mip);
            std::vector<float> reducedZ(w * h);
            std::vector<std::uint16_t> reducedColor(w * h * 4);
            if (!device.ReadTextureMip(*pyramid.Depth(), mip, reducedZ.data(), reducedZ.size() * sizeof(float)) ||
                !device.ReadTextureMip(*pyramid.Color(), mip, reducedColor.data(), reducedColor.size() * sizeof(std::uint16_t)))
                return Fail("Reflection mip readback failed.");
            if (!mip && (rgba != reducedColor || z != reducedZ)) return Fail("Inexact reflection mip zero copy.");
            // Enumerate intersections directly from the two pixel grids
            // without assuming how many taps the shader takes per axis.
            for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x)
            {
                float nearest = 1;
                double sum[4]{};
                for (unsigned j = y * sh / h; j * h < (y + 1) * sh; ++j)
                for (unsigned i = x * sw / w; i * w < (x + 1) * sw; ++i)
                {
                    const unsigned dx = (std::min)((i+1)*w, (x+1)*sw) - (std::max)(i*w, x*sw);
                    const unsigned dy = (std::min)((j+1)*h, (y+1)*sh) - (std::max)(j*h, y*sh);
                    nearest = (std::min)(nearest, z[j*sw+i]);
                    for (unsigned k = 0; k < 4; ++k)
                        sum[k] += double(HalfToFloat(rgba[(j*sw+i)*4+k])) * dx * dy;
                }
                if (reducedZ[y*w+x] != nearest) return Fail("Incorrect nearest reflection depth.");
                for (unsigned k = 0; k < 4; ++k)
                {
                    const double expected = sum[k] / (sw*sh);
                    const double actual = HalfToFloat(reducedColor[(y*w+x)*4+k]);
                    if (!std::isfinite(actual) || std::abs(expected-actual) > .0011 * (1 + std::abs(expected)))
                        return Fail("Incorrect reflection color at mip " + std::to_string(mip));
                }
            }
            z.swap(reducedZ);
            rgba.swap(reducedColor);
            sw = w;
            sh = h;
        }
        pyramid.Reset();
        if (pyramid.Color() || pyramid.Depth()) return Fail("Reflection pyramid retained stale textures.");
        std::cout << "Reflection pyramid checked seven RGBA16F and min-depth levels at 71x39.\n";
        return true;
    }

    bool CheckHdrPaths(unsigned width, unsigned height)
    {
        // Exercise the actual legacy shader pack fallback as the pixel reference.
        struct LegacyPack final : IShaderAssetLibrary
        {
            explicit LegacyPack(IShaderAssetLibrary& shaders) : source(shaders) {}
            bool Contains(const std::string& id) const override
            {
                return id != BloomPass::ComputePrefilterShaderId &&
                    id != BloomPass::FinalUpsampleShaderId && source.Contains(id);
            }
            std::shared_ptr<const ShaderAsset> Load(const std::string& id, std::string& error) override
            {
                if (Contains(id)) return source.Load(id, error);
                error = "Missing shader " + id;
                return {};
            }
            IShaderAssetLibrary& source;
        } pack(*assets_);
        SceneRenderer legacy;
        std::string error;
        if (!legacy.Initialize(pack, scene_, error)) return Fail(error);

        auto& post = *scene_.FindFirstComponent<PostProcessComponent>();
        const auto saved = post.bloom_;
        post.fxaaEnabled_ = false; // Desktop compute requires an empty logical pass stack.
        post.bloom_.threshold = 0.15f;
        post.bloom_.intensity = 0.75f;
        SceneViewRequest view(width, height);
        auto& tracker = RhiDebugTracker::Get();
        const auto capture = [&](SceneRenderer& renderer, bool expectCompute, FramePixels& pixels) {
            tracker.BeginFrameCapture(1, vk_ ? "vulkan" : "dx11");
            const auto r = renderer.Render(scene_, view);
            tracker.EndFrameCapture();
            if (!r || !ReadRenderFrame(pixels) || pixels.rgba.size() != size_t(width) * height * 4)
                return Fail("HDR path capture failed: " + r.error);
            const auto& frame = tracker.LastFrame();
            const auto pass = [&](const char* name) {
                return std::any_of(frame.passes.begin(), frame.passes.end(),
                    [&](const auto& p) { return p.name == name; });
            };
            const bool dispatched = std::any_of(frame.works.begin(), frame.works.end(),
                [](const auto& w) { return w.debugName == "BloomPrefilterCompute"; });
            if (!pass("HdrOpaque") || !pass("HdrSky") || pass("BloomPrefilter") == dispatched ||
                dispatched != expectCompute)
                return Fail("Unexpected HDR sky or bloom path.");
            return true;
        };
        FramePixels reference, result;
        for (bool karis : {false, true})
        {
            post.bloom_.karisAverage = karis;
            if (!capture(legacy, false, reference) || !capture(renderer_, true, result)) return false;
            size_t total = 0;
            for (size_t i = 0; i < result.rgba.size(); ++i)
            {
                const int delta = std::abs(int(result.rgba[i]) - int(reference.rgba[i]));
                if (delta > 3) return Fail("HDR sky or compute bloom pixel mismatch.");
                total += delta;
            }
            if (total > result.rgba.size() / 10) return Fail("Excessive HDR image drift.");
        }
        post.bloom_.maxMipCount = 1;
        if (!capture(renderer_, false, result)) return false;
        post.bloom_ = saved;
        view.viewport = {120, 40, 480, 240};
        if (!capture(renderer_, false, result)) return false;
        // Both desktop backends reject dispatch inside the FXAA logical pass.
        // The next unconstrained view must be able to use compute again.
        view = SceneViewRequest(width, height);
        post.fxaaEnabled_ = true;
        if (!capture(renderer_, false, result)) return false;
        post.fxaaEnabled_ = false;
        if (!capture(renderer_, true, result)) return false;
        post.fxaaEnabled_ = true;
        return true;
    }

    bool CheckImage(unsigned width, unsigned height)
    {
        SceneViewRequest view(width, height);
        Report report;
        view.observer = &report;
        const auto capture = [&](FramePixels& pixels, const SceneDrawSource* external = nullptr) {
            const auto r = renderer_.Render(scene_, view, nullptr, external);
            if (!r) return Fail(r.stage + " " + r.error);
            if (!r.fxaa || r.hiZ || !ReadRenderFrame(pixels) || pixels.width != width || pixels.height != height)
                return Fail("Unexpected image output size, FXAA or Hi-Z state.");
            return true;
        };
        FramePixels reference, sharp, blurred, grey, reset;
        if (!capture(reference)) return false;
        view.image.renderScale = 1.5f;
        view.image.farBlurStart = 12;
        view.image.farBlurEnd = 16;
        view.image.blurRadius = 10;
        if (!capture(sharp)) return false;
        auto exportDepth = report.info.exportHiZ;
        std::vector<std::uint8_t> depth;
        uint32 w = 0, h = 0;
        float lo = 0, hi = 0;
        std::string error;
        if (!exportDepth || !exportDepth(-1, depth, w, h, lo, hi, error) ||
            w != width * 3 / 2 || h != height * 3 / 2 || !(lo < hi && hi <= 1) ||
            depth[(w * (h / 2) + w / 2) * 4] == 0)
            return Fail("No supersampled sphere depth: " + error);

        // An external draw runs after the sphere. Change only depth so a color
        // difference can come only from resolving with that same attachment.
        SceneDrawSource farPlane;
        farPlane.afterDynamic = [](const SceneDrawContext&) {
            GRenderDevice->Clear(IRenderDevice::CLEAR_DEPTH_BUFFER);
            return true;
        };
        if (!capture(blurred, &farPlane)) return false;
        if (exportDepth(-1, depth, w, h, lo, hi, error)) return Fail("Stale image depth was readable.");
        if (!report.info.exportHiZ || !report.info.exportHiZ(-1, depth, w, h, lo, hi, error) || lo != 1.0f)
            return Fail("External depth change missing: " + error);
        unsigned changed = 0;
        for (unsigned y = height / 4; y < 3 * height / 4; ++y)
            for (unsigned x = width / 4; x < 3 * width / 4; ++x)
            {
                const auto i = (y * width + x) * 4;
                changed += std::abs(int(blurred.rgba[i + 1]) - sharp.rgba[i + 1]) > 5;
            }
        if (changed < 100) return Fail("Image resolve did not respond to external depth.");

        view.image = {};
        view.image.contrast = -27.0f;
        view.image.saturation = -100;
        view.image.vignette = 0.243f;
        if (!capture(grey)) return false;
        const auto center = (height / 2 * width + width / 2) * 4;
        if (std::abs(int(grey.rgba[center]) - grey.rgba[center + 1]) > 3 ||
            std::abs(int(reference.rgba[center]) - reference.rgba[center + 1]) < 20)
            return Fail("Color grading did not desaturate the red sphere.");
        // Zero gain removes scene radiance before the filmic curve. A display-
        // linear blue black point of 0.25 then encodes to ~137 in sRGB.
        view.image = {};
        view.image.gain = {0,0,0};
        view.image.lift = {0,0,0.25f};
        FramePixels blue;
        if (!capture(blue)) return false;
        if (blue.rgba[center] > 2 || blue.rgba[center + 1] > 2 ||
            std::abs(int(blue.rgba[center + 2]) - 137) > 3)
            return Fail("Scene gain or display lift was not applied in the expected color space.");

        view.image = {};
        if (!capture(reset) || reset.rgba != reference.rgba || report.info.exportHiZ)
            return Fail("Image controls leaked into a default view.");
        std::cout << "HDR image controls, external D32 and 1.5x resolve passed. " << changed
                  << " pixels changed with depth.\n";
        return true;
    }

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
            if (!ReadRenderFrame(pixels) || pixels.width != width || pixels.height != height ||
                pixels.rgba.size() != size_t(width) * height * 4)
                return Fail("Clustered image readback failed.");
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

        post.visualizationMode_ = RenderVisualizationMode::DirectLighting;
        post.shadowMode_ = SceneShadowMode::Off;
        key.intensity_ = 0; // Reserve global slot zero in both paths.
        env.infiniteGroundEnabled_ = false;
        env.showSky_ = false;
        auto& camera = *scene_.FindFirstComponent<CameraComponent>();
        camera.nearPlane_ = 1;
        camera.farPlane_ = 16;
        camera.Owner()->SetWorldPosition({0,-4,0});
        camera.Owner()->LookAt({0,0,0});
        scene_.FindFirstComponent<ModelComponent>()->SetEnabled(false);
        auto& wall = scene_.CreateNode("Receiver");
        wall.SetWorldPosition({0,0.05f,0});
        auto& model = wall.AddComponent<ModelComponent>();
        model.source_ = ModelSource::Primitive;
        model.primitiveKind_ = PrimitiveKind::Box;
        model.primitiveSize_ = {12,0.1f,8};
        model.overrideMaterial_ = true;
        model.baseColor_ = {0.8f,0.8f,0.8f,1};
        model.roughness_ = 0.85f;
        ForwardPlusPixels cases{locals, report, draw};
        if (!cases.Accumulation()) return false;
        view.exactGpuStats = false;
        if (!cases.SpotCone() || !cases.Motion(camera)) return false;
        key.SetEnabled(false);
        camera.Owner()->SetWorldPosition({0,-4,0});
        camera.Owner()->LookAt({0,0,0});
        view.exactGpuStats = true;
        return cases.LayeredBeams(scene_, model, post);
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
