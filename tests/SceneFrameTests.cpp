#include "Render/FrameComposer.h"
#include "Render/SceneRenderer.h"
#include "Render/SceneParticlePass.h"
#include "Render/SceneRenderExtractor.h"
#include <cstdio>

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
