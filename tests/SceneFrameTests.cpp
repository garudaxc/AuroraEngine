#include "Render/FrameComposer.h"
#include "Render/SceneRenderer.h"
#include "Render/SurfaceFocus.h"
#include "Render/SceneParticlePass.h"
#include "Render/SceneRenderExtractor.h"
#include "Render/ReflectionView.h"
#include <cmath>
#include <cstdio>
#include <limits>

int RunSceneFrameUnitTests()
{
    using namespace Aurora;
    int failures = 0;
    auto check = [&](bool condition, const char* message) {
        if (!condition)
        {
            std::fprintf(stderr, "SceneFrameTests: %s\n", message);
            ++failures;
        }
    };

    {
        ExtractedCamera camera, mirror;
        camera.eye = Vector3f(.2f, -4, 2);
        camera.forward = Vector3f(0,4,-1);
        camera.forward.Normalize();
        camera.view = Matrix4f::LookAtRH(camera.eye, camera.eye+camera.forward, Vector3f::UNIT_Z);
        camera.proj = Matrix4f::PerspectiveFovRH(camera.fovRadians,1.75f,.05f,1000.f);
        check(MakeReflectionCamera(camera,.5f,mirror), "visible horizontal mirror");
        check(std::abs(mirror.eye.z+1.f)<1e-6f && mirror.forward.z>0, "reflected eye and direction");
        check(mirror.right.Dot(mirror.forward.Cross(mirror.up))>.9999f, "mirror preserves front faces");
        Vector4f q;
        Vector4Transform(q, Vector4f(0,0,.5f,1), mirror.viewProj);
        check(std::abs(q.z)<1e-5f && q.w>0, "mirror plane maps to oblique near clip");
        Vector4Transform(q, Vector4f(0,0,0,1), mirror.viewProj);
        check(q.z<0, "mirror clips below-floor geometry");
        Vector4Transform(q, Vector4f(.4f,1,1.9f,1), mirror.viewProj);
        check(q.z>0 && q.z<q.w, "mirror retains subject above the floor");
        Matrix4f inverse;
        MatrixInverse(inverse,mirror.viewProj);
        Vector4f p;
        Vector4Transform(p,q,inverse);
        check(std::abs(p.z/p.w-1.9f)<.0001f, "mirror depth reconstructs world hit");
        const float contact = (camera.eye.z-.5f) / (1.9f-mirror.eye.z);
        const auto onPlane = mirror.eye + (Vector3f(.4f,1,1.9f) - mirror.eye) * contact;
        Vector4Transform(p, Vector4f(onPlane.x,onPlane.y,onPlane.z,1), mirror.viewProj);
        const float ratio = (q.z/q.w)*p.w / ((camera.eye.z-.5f)*mirror.viewProj._33);
        check(std::abs(ratio-(1.f-contact))<1e-5f, "mobile planar depth matches world-space filter radius");
        check(!MakeReflectionCamera(camera,2,mirror), "eye in plane is rejected");
        camera.proj = Matrix4f::OrthoRH(3,2,.05f,100.f);
        check(!MakeReflectionCamera(camera,0,mirror), "orthographic camera falls back");
        const ReflectionSettings defaults;
        check(!defaults.planar && !defaults.ssr, "legacy views keep IBL only");
    }
    ParticleSimulationSteps steps;
    constexpr float dt = ParticleSimulationSteps::FixedStep;
    steps.Update(dt * .5f);
    check(steps.Consume(1, false) == 0, "fractional step");
    steps.Update(dt * .5f);
    check(steps.Consume(1, false) == 1, "accumulation");
    steps.Update(1);
    check(steps.Consume(1, false) == 8, "catch-up limit");
    check(steps.Consume(1, false) == 0, "screenshot replays retained step");
    steps.Update(dt);
    check(steps.Consume(1, false) == 2, "retained step bounded");
    steps.Update(dt);
    check(steps.Consume(1, true) == 0 && steps.Consume(1, false) == 0, "component pause");
    steps.Update(dt);
    steps.Reset();
    check(steps.Consume(1, false) == 0, "reset leaked pending time");
    steps.Update(dt);
    check(steps.Consume(2, false) == 2, "time scale");

    Scene scene;
    auto& a = scene.CreateNode("First");
    auto& system = a.AddComponent<ParticleSystemComponent>();
    auto& b = scene.CreateNode("Second");
    b.AddComponent<ParticleSystemComponent>();
    auto frame = ExtractRenderScene(scene, 1);
    check(frame.particleSystems == 2 && frame.particleNode == a.Id() &&
        frame.mutableParticles == &system, "particle ownership");
    system.SetEnabled(false);
    frame = ExtractRenderScene(static_cast<const Scene&>(scene), 1);
    check(frame.particleSystems == 1 && frame.particleNode == b.Id() &&
        !frame.mutableParticles, "active system and const extraction");
    check(FrameComposer::ValidViewport(1280, 720, {300, 64, 980, 656}), "nested viewport");
    check(!FrameComposer::ValidViewport(1280, 720, {300, 64, ~0u, 656}) &&
        !FrameComposer::ValidViewport(1280, 720, {0, 1, 1280, 720}), "viewport overflow");
    ImageSettings image;
    check(!image.Grade() && !image.NeedsDepth() && !image.Resolve() && image.Scaled(641) == 641,
        "neutral image defaults preserve previous rendering");
    image.contrast = -200;
    image.saturation = std::numeric_limits<float>::quiet_NaN();
    image.renderScale = 1.5f;
    image.blurRadius = 30;
    image.nearBlurStart = 1;
    image.nearBlurEnd = 0.1f;
    auto clean = image.Sanitized();
    check(clean.contrast == -100 && clean.saturation == 0 && clean.blurRadius == 0 &&
        clean.nearBlurStart == 0 && clean.Scaled(641) == 962, "image parameter limits and odd resolution");
    image.farBlurStart = 0.2f;
    image.farBlurEnd = 0.25f;
    image.renderScale = std::numeric_limits<float>::infinity();
    clean = image.Sanitized();
    check(clean.blurRadius == 16 && clean.Resolve() && clean.NeedsDepth() && clean.renderScale == 1,
        "valid depth of field requires the scene depth at native size");

    SceneRenderer renderer;
    auto skipped = renderer.Render(scene, {0, 720});
    SceneViewRequest bad(1280, 720);
    bad.viewport.y = 1;
    const auto failed = renderer.Render(scene, bad);
    check(skipped.status == FrameStatus::Skipped && failed.status == FrameStatus::Failed &&
        failed.stage == "viewport" && failed.requestId > skipped.requestId, "invalid requests and serials");
    ExtractedCamera fallback;
    fallback.eye = Vector3f(1, 2, 3);
    auto selected = ExtractRenderScene(scene, 1, {true, &fallback});
    check(selected.hasCamera && selected.camera.eye.z == 3, "fallback required before frustum extraction");

    {
        Scene cameraScene;
        auto& cam = cameraScene.CreateNode("Camera").AddComponent<CameraComponent>();
        std::string error;
        const float aspect = 16.0f / 9.0f;
        const float fov = 7.926702f;
        const float roll = Mathf::PI / 6;
        check(cam.ApplyPatch({{"rig_mode", "orbit"}, {"orbit_target", {0, 0, 1}},
            {"orbit_yaw", Mathf::HALF_PI}, {"orbit_pitch", 0.0f}, {"orbit_distance", 2.0f},
            {"fov_deg", fov}, {"near_plane", 0.01f}}, false, error), "accept a narrow orbit camera");
        const auto base = ExtractRenderScene(cameraScene, aspect).camera;
        check((base.eye - Vector3f(0, -2, 1)).LengthSQ() < 1e-8f &&
            (base.up - Vector3f::UNIT_Z).LengthSQ() < 1e-8f, "default orbit has no roll");
        check(cam.ApplyPatch({{"orbit_roll", roll}}, false, error), "apply roll through camera reflection");
        const auto tilted = ExtractRenderScene(cameraScene, aspect).camera;
        const Vector3f expectedUp(0.5f, 0, std::sqrt(0.75f));
        const Vector3f matrixUp(tilted.view._12, tilted.view._22, tilted.view._32);
        check((tilted.up - expectedUp).LengthSQ() < 1e-8f && (matrixUp - expectedUp).LengthSQ() < 1e-8f &&
            (tilted.eye - base.eye).LengthSQ() < 1e-8f && (tilted.forward - base.forward).LengthSQ() < 1e-8f,
            "positive orbit roll rotates the view up towards camera right without changing its optical axis");
        const float yScale = 1.0f / std::tan(fov * Mathf::PI / 360.0f);
        check(std::abs(tilted.proj._22 - yScale) < 1e-4f &&
            std::abs(tilted.proj._11 * aspect - yScale) < 1e-4f &&
            std::abs(tilted.nearPlane - 0.01f) < 1e-6f, "narrow perspective projection and near clip");
        const float focal = cam.GetFocalLengthMm();
        cam.SetFocalLengthMm(focal);
        check(std::abs(focal - 173.2f) < 0.01f && std::abs(cam.fovDeg_ - fov) < 1e-4f,
            "telephoto focal length round trip");

        Scene restored;
        check(restored.Deserialize(cameraScene.Serialize(AgentDetailLevel::Full), error),
            "deserialize a rolled camera");
        if (auto* saved = restored.FindPrimaryCamera())
        {
            for (int i = 0; i < 5; ++i) saved->StepRig(0);
            const auto pose = ExtractRenderScene(restored, aspect).camera;
            check(std::abs(saved->orbitRoll_ - roll) < 1e-5f && std::abs(saved->fovDeg_ - fov) < 1e-4f &&
                (pose.up - expectedUp).LengthSQ() < 1e-8f && (pose.eye - base.eye).LengthSQ() < 1e-8f,
                "serialized lens and roll survive repeated rig updates");
            check(saved->ApplyPatch({{"orbit_roll", 0.0f}}, false, error) &&
                (saved->GetUp() - base.up).LengthSQ() < 1e-8f, "reset roll without residual rotation");
        }
        else check(false, "restored scene contains a camera");
    }

    {
        using nlohmann::json;
        Scene live;
        auto& cameraNode = live.CreateNode("Camera");
        auto& camera = cameraNode.AddComponent<CameraComponent>();
        std::string error;
        check(camera.ApplyPatch({{"min_distance", 0.01}, {"max_pitch", 1.57}, {"fov_deg", 1.0}},
            false, error), "accept decimal limits and the narrowest FOV");
        const auto source = live.Serialize();
        const auto lens = camera.Serialize(AgentDetailLevel::Full)["focal_length_mm"];
        check(lens > 500.0 && !source["root"]["children"][0]["components"]["Camera"].contains("focal_length_mm"),
            "derived lens is diagnostic only");
        check(!camera.ApplyPatch({{"min_distance", 0.00999}}, true, error) &&
            !camera.ApplyPatch({{"max_pitch", 1.57001}}, true, error) &&
            !camera.ApplyPatch({{"focal_length_mm", 501}}, true, error), "reject values outside the input ranges");
        Vector3f vector;
        check(ReflectionDetail::ParseVec3(json::array({0.01f, 0.01, 1.57f}), vector, 0.01, 1.57, error) &&
            !ReflectionDetail::ParseVec3(json::array({0.00999, 0.01, 1.57}), vector, 0.01, 1.57, error),
            "float vectors use the same boundary rules");
        double precise = 0;
        check(!ReflectionDetail::ParseDouble(json(0.01f), precise, 0.01, 1.57, error),
            "double limits must not lose precision");

        // A host may have live state outside the document schema. Failed loads
        // must retain it and all borrowed pointers, even when replay would fail.
        camera.minDistance_ = 0.0f;
        live.CreateNode("Sentinel");
        const auto before = live.Serialize();
        const auto revision = live.Revision();
        const auto assetRevision = live.ProceduralAssets().Revision();
        int restored = 0, changed = 0;
        live.SetOnChangedCallback([&](std::string_view) { ++changed; });
        live.SetOnRestoredCallback([&](Scene& scene) {
            ++restored;
            check(&scene == &live && scene.Root().OwnerScene() == &live &&
                scene.FindPrimaryCamera() && scene.FindPrimaryCamera()->OwnerScene() == &live,
                "restored callback sees rebound scene and component owners");
        });
        auto invalid = source;
        invalid["next_node_id"] = 0;
        check(!live.Deserialize(invalid, error) && error.find("next_node_id") != std::string::npos,
            "late validation failure reports the original error");
        check(live.Serialize() == before && live.FindByPath("/Camera") == &cameraNode &&
            live.FindPrimaryCamera() == &camera && live.ProceduralAssets().Revision() == assetRevision &&
            changed == 0 && restored == 0, "failed load preserves identities, data, revisions and callbacks");

        auto legacy = source;
        legacy["root"]["children"][0]["components"]["Camera"]["focal_length_mm"] = lens;
        check(live.Deserialize(legacy, error) && restored == 1 && changed == 1 &&
            live.Revision() == revision + 1 && live.ProceduralAssets().Revision() > assetRevision &&
            !live.FindByPath("/Sentinel"), "commit a legacy document once");
        const auto* saved = live.FindPrimaryCamera();
        check(saved && saved->fovDeg_ == 1.0f && saved->minDistance_ == 0.01f && saved->maxPitch_ == 1.57f,
            "legacy lens does not override FOV and rounded float limits survive");
        CameraComponent lensOnly;
        check(lensOnly.Deserialize({{"focal_length_mm", 50.0}}, error) &&
            std::abs(lensOnly.GetFocalLengthMm() - 50.0f) < 0.001f, "support focal-only camera documents");
    }

    {
        Scene focusScene;
        auto& cam = focusScene.CreateNode("Lens").AddComponent<CameraComponent>();
        cam.rigMode_ = CameraRigMode::Orbit;
        cam.orbitYaw_ = cam.orbitGoalYaw_ = Mathf::HALF_PI;
        cam.orbitPitch_ = cam.orbitGoalPitch_ = 0.0f;
        cam.orbitDistance_ = cam.orbitTargetDistance_ = 2.0f;
        cam.orbitTarget_ = cam.orbitGoalTarget_ = {0, 0, 1};
        cam.nearPlane_ = 0.02f;
        cam.SyncNodeFromRig();
        SurfaceFocus surface;
        surface.AddTriangle(Vector3f::ZERO, Vector3f::UNIT_X, Vector3f::ZERO);
        surface.Build();
        check(!surface.Ready(), "empty or degenerate geometry has no focus surface");
        // Put nearer triangles late in the input to exercise tree subdivision
        // and ensure nearest-hit selection does not depend on traversal order.
        for (int layer = 0; layer <= 16; ++layer)
        {
            const float y = 0.4f - layer * 0.05f;
            surface.AddTriangle({-0.2f, y, 0.8f}, {0.2f, y, 0.8f}, {0, y, 1.2f});
        }
        surface.Build();
        float hit = 3;
        check(surface.Intersect({0,-2,1}, Vector3f::UNIT_Y, 1.61f, hit) && std::abs(hit - 1.65f) < 1e-5f,
            "autofocus skips near-clipped triangles in the local BVH");
        hit = 1;
        check(!surface.Intersect({0,-2,1}, Vector3f::UNIT_Y, 0, hit) && hit == 1,
            "autofocus preserves far limit on miss");

        ImageSettings shot;
        shot.nearBlurStart = 1.6f;
        shot.nearBlurEnd = 1.9f;
        shot.farBlurStart = 2.1f;
        shot.farBlurEnd = 2.5f;
        shot.blurRadius = 6;
        FocusTracker lens;
        lens.Reset(cam, shot);
        auto focusImage = shot;
        lens.Apply(surface, cam, Matrix4f::IDENTITY, 1, focusImage, 0);
        check(!lens.Tracking() && lens.Distance() == 2 && focusImage.nearBlurStart == shot.nearBlurStart &&
            focusImage.farBlurEnd == shot.farBlurEnd, "camera cut keeps authored focus bands");

        cam.orbitDistance_ = cam.orbitTargetDistance_ = 1.5f;
        cam.SyncNodeFromRig();
        lens.Apply(surface, cam, Matrix4f::IDENTITY, 1, focusImage, 0);
        check(lens.Tracking() && std::abs(lens.Distance() - 1.1f) < 1e-5f &&
            focusImage.nearBlurEnd < 1.1f && 1.1f < focusImage.farBlurStart && focusImage.blurRadius == 6,
            "paused camera zoom focuses on the subject surface rather than the pivot");
        Matrix4f world = Matrix4f::Scale({1, 2, 1});
        world._42 = 0.1f;
        focusImage = shot;
        lens.Apply(surface, cam, world, 1, focusImage, 0, 0.02f);
        check(std::abs(lens.Distance() - 0.82f) < 1e-5f, "subject transform and focus offset preserve axis depth");
        world._41 = 0.19f;
        focusImage = shot;
        lens.Apply(surface, cam, world, 1, focusImage, 0);
        check(std::abs(lens.Distance() - 0.8f) < 1e-5f, "off-axis focus probes measure camera-Z, not ray length");
        world._41 = 5;
        world._42 = 0.2f;
        focusImage = shot;
        lens.Apply(surface, cam, world, 1, focusImage, 0);
        check(std::abs(lens.Distance() - 0.9f) < 1e-5f, "retain the tracked surface point when panning off subject");

        focusImage = shot;
        lens.Apply(surface, cam, Matrix4f::IDENTITY, 1, focusImage, dt);
        check(lens.Distance() > 0.9f && lens.Distance() <= 1.1f && focusImage.nearBlurEnd < 1.1f &&
            focusImage.farBlurStart > 1.1f, "continuous focus keeps a large movement inside the sharp interval");
        lens.Reset(cam);
        focusImage = shot;
        lens.Apply(surface, cam, world, 1, focusImage, 0);
        check(!lens.Tracking() && lens.Distance() == 2, "reset drops the previous subject and refills authored depth");
        FocusTracker::SetDistance(focusImage, 0.03f);
        check(focusImage.nearBlurStart > 0 && focusImage.nearBlurStart < focusImage.nearBlurEnd && focusImage.nearBlurEnd < 0.03f &&
            focusImage.farBlurStart > 0.03f && focusImage.Sanitized().blurRadius == 6, "close manual focus maintains valid ramps");
    }

    ScopedSceneCounters counters(false);
    counters.draws = 3;
    counters.passes.push_back({"Shadow", 3});
    frame.dynamicModels.resize(1);
    frame.terrains.resize(1);
    int external = 0, attempts = 0;
    const auto draw = [&]() {
        ++attempts;
        ++external;
        ++counters.draws;
        counters.passes.push_back({"Opaque", 1});
        ++frame.dynamicModels[0].submittedDraws;
        ++frame.terrains[0].submittedDraws;
        return true;
    };
    const auto retry = FrameComposer::Compose(frame, counters, draw,
        [](const auto& submit) { submit(); return false; }, [&] { external = 0; });
    check(retry.drawn && retry.replayed && !retry.fxaa && attempts == 2 && external == 1 &&
        counters.draws == 4 && counters.passes.size() == 2 && frame.dynamicModels[0].submittedDraws == 1 &&
        frame.terrains[0].submittedDraws == 1, "FXAA output retry must count only the final attempt");
    attempts = 0;
    const auto early = FrameComposer::Compose(frame, counters, draw, [](const auto&) { return false; });
    check(early.drawn && !early.replayed && attempts == 1, "FXAA setup failure");
    for (bool resolved : {false, true})
    {
        attempts = 0;
        const auto error = FrameComposer::Compose(frame, counters, [&] { ++attempts; return false; },
            [&](const auto& submit) { submit(); return resolved; });
        check(!error.drawn && attempts == 1, "internal drawing failures cannot be retried or masked");
    }
    return failures;
}
