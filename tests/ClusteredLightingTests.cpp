#include "Render/SceneRenderExtractor.h"
#include <cmath>
#include <cstdio>

int main()
{
    using namespace Aurora;
    int failures = 0;
    const auto check = [&](bool value, const char* test) {
        if (!value)
        {
            ++failures;
            std::fprintf(stderr, "ClusteredLightingTests: %s\n", test);
        }
    };

    ExtractedCamera camera;
    camera.nearPlane = 0.05f;
    camera.farPlane = 800.0f;
    camera.fovRadians = Mathf::PI / 2;
    camera.view = Matrix4f::LookAtRH(camera.eye, Vector3f::UNIT_Y, Vector3f::UNIT_Z);
    camera.proj = Matrix4f::PerspectiveFovRH(camera.fovRadians, 1, camera.nearPlane, camera.farPlane);
    MatrixMultiply(camera.viewProj, camera.view, camera.proj);
    ClusterGrid grid;
    check(grid.Configure(camera, 1920, 1080, false) && grid.columns == 60 &&
        grid.rows == 34 && grid.slices == 24 && grid.words == 17, "standard capacity");
    check(grid.Slice(0) == 0 && grid.Slice(800) == 23 && grid.Slice(50000) == 23, "slice limits");
    for (unsigned z = 0; z < grid.slices; ++z)
    {
        Vector3f lo, hi;
        grid.Bounds(59, 33, z, lo, hi);
        check(lo.x > 0 && hi.y < 0 && std::abs(hi.x - hi.z) < hi.z * 1e-5f &&
            std::abs(lo.y + hi.z) < hi.z * 1e-5f, "last tile matches viewport");
        check(grid.Slice(std::sqrt(lo.z * hi.z)) == z, "depth inversion");
    }
    check(grid.Configure(camera, 1921, 1081, true) && grid.columns == 31 && grid.rows == 17 &&
        grid.slices == 16 && grid.words == 5, "low odd resolution");
    check(!grid.Configure(ExtractedCamera{}, 1280, 720, false), "non-perspective fallback");
    check(!grid.Configure(camera, 0, 720, false), "zero width");

    Scene scene;
    auto& env = scene.CreateNode("Environment").AddComponent<EnvironmentComponent>();
    auto& post = scene.CreateNode("Post").AddComponent<PostProcessComponent>();
    const auto light = [&](const std::string& name, LightType type, int priority, Vector3f p) -> NodeId {
        auto& n = scene.CreateNode(name);
        Transform t;
        t.SetTranslation(p);
        n.SetLocalTransform(t);
        auto& l = n.AddComponent<LightComponent>();
        l.lightType_ = type;
        l.castShadows_ = true;
        l.priority_ = priority;
        l.range_ = 1;
        return n.Id();
    };
    const auto bright = light("PriorityPoint", LightType::Point, 100, {0,10,0});
    const auto first = light("Sun", LightType::Directional, 2, {});
    const auto other = light("Other", LightType::Directional, 2, {});
    light("VisibleEdge", LightType::Spot, 14, {10.5f,10,0});
    light("Outside", LightType::Spot, 14, {20,10,0});
    const auto extract = [&]() {
        auto f = ExtractRenderScene(scene, 1, {true, &camera});
        ResolveViewLights(scene, f, post, true);
        return f;
    };
    auto f = extract();
    check(!f.lighting.modern && f.primaryLight.type == LightType::Point &&
        f.rankedLights.front() == bright && f.lightRig.Count() == 4, "legacy priority");
    post.forwardPlus_.enabled = true;
    f = extract();
    check(f.lighting.sunId == first && f.primaryLight.type == LightType::Directional &&
        f.lightRig.Count() == 2 && f.lighting.directionalCount == 2, "directional tie break");
    check(f.lighting.visibleLocal == 2 && f.lighting.localCount == 2 &&
        f.lighting.localShadows == 3, "sphere intersection and unsupported shadow warning");
    env.sunNode_ = "/Other";
    f = extract();
    check(f.lighting.sunId == other && f.rankedLights.front() == other, "explicit sun");
    env.sunNode_ = "/PriorityPoint";
    f = extract();
    check(!f.hasPrimaryLight && !f.primaryLightCastsShadow && f.lighting.invalidSun &&
        f.lighting.localCount == 2, "invalid reference leaves local illumination");
    check(f.lighting.directionalCount == 2, "invalid reference preserves independent directional fills");
    env.sunNode_.clear();
    for (int i = 0; i < 259; ++i)
        light("Lamp" + std::to_string(i), LightType::Point, 1, {0, float(3 + i % 4), 0});
    f = extract();
    check(f.lighting.visibleLocal == 261 && f.lighting.localCount == 256 &&
        f.lightRig.Count() == 2, "bounded local capacity");
    unsigned selected = 0;
    for (const auto& l : f.lighting.candidates)
        if (l.light.type != LightType::Directional && l.slot >= 0)
            check(l.slot == static_cast<int>(selected++), "stable ascending local indices");
    check(selected == 256, "unique local slots");
    post.forwardPlus_.enabled = false;
    post.csm_.enabled = true;
    f = extract();
    check(f.rankedLights.front() == first && f.lightRig.Count() == 4 &&
        f.lightRig.KeyLight().type == LightType::Directional, "four-slot sun fallback");

    Scene noSun;
    auto& local = noSun.CreateNode("Only").AddComponent<LightComponent>();
    local.lightType_ = LightType::Point;
    post.forwardPlus_.enabled = true;
    auto localFrame = ExtractRenderScene(noSun, 1, {true, &camera});
    ResolveViewLights(noSun, localFrame, post, true);
    check(!localFrame.hasPrimaryLight && !localFrame.primaryLightCastsShadow &&
        localFrame.lightRig.Count() == 0 && localFrame.lighting.localCount == 1, "no fake directional");
    auto& physical = noSun.CreateNode("Sky").AddComponent<EnvironmentComponent>();
    physical.mode_ = SceneEnvironmentMode::PhysicalSky;
    auto& sole = noSun.CreateNode("Solar").AddComponent<LightComponent>();
    sole.castShadows_ = true;
    sole.intensity_ = 10.0f;
    const auto resolve = [&]() {
        auto result = ExtractRenderScene(noSun, 1, {true, &camera});
        ResolveViewLights(noSun, result, post, true);
        return result;
    };
    physical.sunNode_ = "/Only"; // Point light instead of the intended sun.
    auto invalid = resolve();
    check(invalid.lighting.modern && invalid.lighting.invalidSun && !invalid.hasPrimaryLight &&
        !invalid.primaryLightCastsShadow && invalid.primaryLight.intensity == 0 &&
        invalid.lightRig.Count() == 0 && invalid.lighting.directionalCount == 0 &&
        invalid.lighting.localCount == 1, "invalid sun cannot bypass clustered solar attenuation");
    physical.sunNode_ = "/Missing";
    post.forwardPlus_.enabled = false;
    invalid = resolve();
    check(invalid.lighting.modern && invalid.lighting.invalidSun && invalid.lightRig.Count() == 1 &&
        invalid.lightRig.KeyLight().type == LightType::Point && invalid.lighting.directionalCount == 0,
        "invalid sun excludes lone directional from four-slot fallback");
    local.SetEnabled(false);
    invalid = resolve();
    check(invalid.lighting.modern && invalid.lightRig.Count() == 0 &&
        invalid.lighting.candidates.size() == 1 && !invalid.lighting.candidates.front().visible &&
        invalid.lighting.candidates.front().slot < 0, "no legacy default light when fallback is empty");
    physical.sunNode_ = "/Solar";
    const auto recovered = resolve();
    check(recovered.hasPrimaryLight && recovered.primaryLightCastsShadow && recovered.lightRig.Count() == 1 &&
        recovered.lightRig.KeyLight().intensity == 10.0f, "valid reference restores the sun immediately");
    return failures ? 1 : 0;
}
