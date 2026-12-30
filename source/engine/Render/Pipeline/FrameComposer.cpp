#include "Core/stdheader.h"
#include "Render/Pipeline/FrameComposer.h"
#include "Render/RHI/RhiDebug.h"
#include "Render/Pipeline/SceneRenderExtractor.h"

namespace Aurora
{
bool FrameComposer::ValidViewport(unsigned width, unsigned height, const PostProcess::Viewport& v)
{
    return v.width && v.height && v.x < width && v.y < height &&
        v.width <= width - v.x && v.height <= height - v.y;
}

FrameComposer::Result FrameComposer::Compose(ExtractedRenderScene& scene, ScopedSceneCounters& counters,
    const Draw& draw, const Resolve& resolve, const std::function<void()>& resetExternal)
{
    if (!resolve)
        return {draw(), false, false};

    const auto passes = counters.passes;
    const auto stack = counters.stack;
    const auto draws = counters.draws;
    bool attempted = false, success = false;
    const bool resolved = resolve([&] {
        attempted = true;
        success = draw();
    });
    if (attempted && !success)
        return {};
    if (resolved && attempted)
        return {true, true, false};

    counters.passes = passes;
    counters.stack = stack;
    counters.draws = draws;
    if (attempted)
    {
        for (auto& model : scene.dynamicModels)
            model.submittedDraws = model.solidDraws = 0;
        for (auto& model : scene.offFrustumInstancedModels)
            model.submittedDraws = model.solidDraws = 0;
        for (auto& terrain : scene.terrains)
            terrain.submittedDraws = 0;
        if (resetExternal)
            resetExternal();
    }
    return {draw(), false, attempted};
}
} // namespace Aurora
