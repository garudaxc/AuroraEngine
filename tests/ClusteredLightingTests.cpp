#include "Core/CmdSystem.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Render/RHI/RenderProfile.h"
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

    // The compute-only pretransform uses positive forward depth. Rotating
    // and translating the camera must affect centres but never translate axes.
    {
        auto rotated = camera;
        rotated.eye = {100, 20, -30};
        rotated.forward = Vector3f::UNIT_X;
        rotated.view = Matrix4f::LookAtRH(rotated.eye, rotated.eye + rotated.forward, Vector3f::UNIT_Z);
        AnalyticLight lamp;
        lamp.type = LightType::Spot;
        lamp.position = {106, 18, -27};
        lamp.directionToLight = {-3, 4, 0};
        lamp.range = 23;
        lamp.color = {0.25f, 2, 1};
        lamp.intensity = 3;
        Vector4f bounds, cone;
        ClusterGrid::TransformLight(rotated, lamp, bounds, cone);
        check(bounds.x == 2 && bounds.y == 3 && bounds.z == 6 && bounds.w == 23,
            "cluster pretransform preserves sphere radius and positive depth");
        check(std::abs(cone.x - 0.8f) < 1e-6f && cone.y == 0 && std::abs(cone.z - 0.6f) < 1e-6f &&
            cone.w == 6, "normalized spot emission axis and HDR peak");
        lamp.type = LightType::Point;
        ClusterGrid::TransformLight(rotated, lamp, bounds, cone);
        check(cone.x == 0 && cone.y == 0 && cone.z == 0 && cone.w == 6, "no cone for point lights");

        ViewLights view;
        view.active = true;
        view.grid.words = 2;
        view.localCapacity = 128;
        check(!view.CanUseCompactIterator(), "empty light view");
        view.localCount = 128;
        check(view.CanUseCompactIterator(), "compact point or spot view");
        view.shadowTiles = 1;
        check(!view.PointSpotOnly() && !view.CanUseCompactIterator(), "shadow projection must retain table columns");
        view.shadowTiles = 0;
        view.hasLocalBox = true;
        check(!view.PointSpotOnly() && !view.CanUseCompactIterator(), "Box requires general iterator");
        view.hasLocalBox = false;
        view.grid.words = 9;
        check(view.PointSpotOnly() && !view.CanUseCompactIterator(), "bitmask can pretransform independently");
        view.grid.words = 2;
        view.localCapacity = view.localCount = 16;
        check(!view.CanUseCompactIterator(), "two-word ordinary bitmask stays distinct from compact encoding");
    }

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
    check(!f.lighting.hasLocalBox && f.lighting.visibleLocal == 2 && f.lighting.localCount == 2 &&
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
    auto& vars = GetCommandSystem();
    const auto set = [&](const char* name, const char* value) {
        check(vars.SetCVarText(name, value, CVarSource::Code) == CVarSetResult::Applied, name);
    };
    set("r.ForwardPlus.MaxLocalLights", "128");
    set("r.ForwardPlus.TileSize", "32");
    set("r.ForwardPlus.DepthSlices", "16");
    set("r.ForwardPlus.MaxLightsPerTile", "8");
    set("r.ForwardPlus.Low", "true");
    f = extract();
    check(f.lighting.localCount == 128 && f.lighting.maxLightsPerTile == 8 &&
        f.lighting.visibleLocal == 261, "tile limit must not truncate local light list");
    check(grid.Configure(camera, 1921, 1081, f.lighting.low) && grid.tile == 32 &&
        grid.columns == 61 && grid.rows == 34 && grid.words == 9 && grid.slices == 16,
        "explicit settings override the low preset");
    // Mobile fits log slices to the selected light volumes. Use the heights and
    // ranges in the overhead night view, plus two deliberately irrelevant lights.
    {
        ExtractedCamera overhead = camera;
        overhead.eye = {0, 0, 46};
        overhead.forward = {0, 0, -1};
        ViewLights lights;
        lights.candidates.resize(4);
        auto& spot = lights.candidates[0];
        spot.slot = 0;
        spot.light.type = LightType::Spot;
        spot.light.position = {21, -10, 3.84f};
        spot.light.range = 7.4f;
        auto& point = lights.candidates[1];
        point.slot = 1;
        point.light.type = LightType::Point;
        point.light.position = {-21, 10, 1.12f};
        point.light.range = 4.8f;
        lights.candidates[2].slot = 0; // Directional slot shares the same index.
        lights.candidates[2].light.range = 1000;
        lights.candidates[3].light.type = LightType::Point; // Not selected.
        lights.candidates[3].light.range = 1000;
        for (unsigned slices : {8u, 16u, 32u})
        {
            set("r.ForwardPlus.DepthSlices", std::to_string(slices).c_str());
            check(grid.Configure(overhead, 2280, 1080, false), "night grid");
            const float originalScale = grid.logScale;
            grid.FitLightDepth(overhead, {});
            check(grid.nearZ == overhead.nearPlane && grid.logScale == originalScale,
                "empty selection preserves camera range");
            grid.FitLightDepth(overhead, lights);
            Vector3f lo, hi;
            grid.Bounds(0, 0, slices - 1, lo, hi);
            check(std::abs(grid.nearZ - 34.759f) < 0.0001f && std::abs(hi.z - 49.681f) < 0.0001f,
                "only selected local lights contribute to the fitted range");
            check(grid.Slice(1) == 0 && grid.Slice(500) == slices - 1, "fitted slice limits");
            grid.Bounds(0, 0, grid.Slice(46), lo, hi);
            check(lo.z <= 46 && hi.z >= 46 && hi.z - lo.z < 2.1f, "night floor depth inversion");
        }
        point.light.range = 1000;
        grid.FitLightDepth(overhead, lights);
        Vector3f lo, hi;
        grid.Bounds(0, 0, grid.slices - 1, lo, hi);
        check(grid.nearZ == overhead.nearPlane && std::abs(hi.z - overhead.farPlane) < 0.001f,
            "near and far are clamped to the camera planes");
    }
    for (unsigned budget : {0u, 1u, 4u, 8u, 48u, 256u})
    {
        set("r.ForwardPlus.MaxLightsPerTile", std::to_string(budget).c_str());
        const auto view = extract();
        check(view.lighting.maxLightsPerTile == budget && view.lighting.localCount == 128 &&
            view.lighting.visibleLocal == 261, "cluster budgets preserve the view light table");
    }
    set("r.ForwardPlus.DepthSlices", "16");
    set("r.ForwardPlus.MaxLocalLights", "129");
    check(grid.Configure(camera, 1920, 1080, false) && grid.words == 10, "partial mask word");
    check(vars.ValidateCVarText("r.ForwardPlus.MaxLocalLights","257") == CVarSetResult::InvalidValue &&
        vars.ValidateCVarText("r.ForwardPlus.TileSize","1") == CVarSetResult::InvalidValue &&
        vars.ValidateCVarText("r.ForwardPlus.MaxLightsPerTile","-1") == CVarSetResult::InvalidValue,
        "invalid cluster budgets");
    set("r.ForwardPlus.MaxLocalLights", "0");
    set("r.ForwardPlus.TileSize", "0");
    set("r.ForwardPlus.DepthSlices", "0");
    set("r.ForwardPlus.MaxLightsPerTile", "0");
    set("r.ForwardPlus.Low", "false");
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
    Scene studio;
    post.forwardPlus_.enabled = true;
    post.csm_.enabled = false;
    for (unsigned i = 0; i < 5; ++i)
    {
        auto& source = studio.CreateNode("Beam" + std::to_string(i));
        source.SetWorldPosition({15.0f,10.0f,0});
        auto& lamp = source.AddComponent<LightComponent>();
        lamp.lightType_ = LightType::Box;
        lamp.boxWidth_ = 14.0f;
        lamp.boxHeight_ = 2.0f;
        lamp.range_ = 1.0f;
        lamp.lightMask_ = 32;
        lamp.shadowMask_ = 1;
        source.LookAt(source.WorldPosition() + Vector3f::UNIT_Y, Vector3f::UNIT_X);
        const auto before = source.WorldRight();
        std::string error;
        check(lamp.SetDirectionToLight(lamp.DirectionToLight(), error) &&
            (before - source.WorldRight()).LengthSQ() < 1e-8f, "restoring direction preserves Box roll");
        auto a = lamp.ToAnalyticLight();
        const auto sphere = a.BoundingSphere();
        check(std::abs(sphere.y - 10.5f) < 0.001f && std::abs(sphere.w - std::sqrt(50.25f)) < 0.001f,
            "box is bounded about its midpoint, including its widest corner");
        const auto shape = a.ShapeAndMask();
        check(shape.x == 7 && shape.y == 1 && shape.z == 1 && shape.w == 32 && a.shadowMask == 1,
            "packed half extents and independent casting layer");
    }
    auto beams = ExtractRenderScene(studio, 1, {true, &camera});
    ResolveViewLights(studio, beams, post, true);
    check(!beams.hasPrimaryLight && beams.lighting.hasLocalBox &&
        beams.lighting.localCount == 5 && beams.lightRig.Count() == 0,
        "offscreen Box origins retain visible volume and never become a sun");
    // Mobile depth fitting must include the whole beam, including the wide end
    // of a projector whose emitter lies outside the frustum.
    ClusterGrid beamGrid;
    check(beamGrid.Configure(camera, 1080, 1080, false), "projector grid");
    beamGrid.FitLightDepth(camera, beams.lighting);
    Vector3f beamLo, beamHi;
    beamGrid.Bounds(0, 0, beamGrid.slices - 1, beamLo, beamHi);
    const float beamRadius = std::sqrt(50.25f);
    check(beamGrid.nearZ <= 10.5f - beamRadius && beamHi.z >= 10.5f + beamRadius,
        "depth fitting includes the projector bounding sphere");
    check(ViewLights::Receiver(0xffff, true).x == 0 && ViewLights::Receiver(0, false).x == 65535 &&
        (static_cast<unsigned>(ViewLights::Receiver(289, true).x) & 32u) == 0, "receiver mask encoding");
#if defined(_WIN32)
    // The test executable starts without a device. The profile must be
    // shared with the engine library, and it cannot change after startup.
    RegisterDirectionalShadowCVars();
    set("r.Shadow.Directional.PcfSamples", "4");
    ViewLights preview;
    preview.active = true;
    preview.localCount = preview.localCapacity = 128;
    preview.grid.words = 2;
    check(GetRenderProfile() == RenderProfile::Desktop && !UseMobileReflections() &&
        !preview.UseCompactPass(), "desktop defaults to the general lighting path");
    check(SetRenderProfile(RenderProfile::Mobile) && IsMobileRender() && UseMobileReflections() &&
        preview.UseCompactPass(), "mobile selects compact shaders for point lights and four-tap PCF");
    preview.hasLocalBox = true;
    check(!preview.UseCompactPass(), "mobile projectors retain the general shader");
    preview.hasLocalBox = false;
    set("r.Shadow.Directional.PcfSamples", "9");
    check(!preview.UseCompactPass(), "non-four-tap PCF keeps the general shader");
    LockRenderProfile();
    check(SetRenderProfile(RenderProfile::Mobile) && !SetRenderProfile(RenderProfile::Desktop) &&
        IsMobileRender(), "locked profile survives a device restart");
#endif
    return failures ? 1 : 0;
}
