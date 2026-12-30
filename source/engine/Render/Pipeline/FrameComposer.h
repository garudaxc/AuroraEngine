#pragma once

#include "Render/PostProcess/PostProcess.h"
#include <functional>

namespace Aurora
{
struct ScopedSceneCounters;
struct ExtractedRenderScene;

// Draw callbacks must only submit prepared objects. In particular, a failed
// output resolve must never advance simulation, material generations or GPU culling.
class FrameComposer
{
public:
    using Draw = std::function<bool()>;
    using Resolve = std::function<bool(const std::function<void()>& draw)>;

    struct Result
    {
        bool drawn = false;
        bool fxaa = false;
        bool replayed = false;
    };

    static bool ValidViewport(unsigned width, unsigned height, const PostProcess::Viewport& viewport);

    // A null resolve means direct presentation. Internal draw errors are fatal
    // even when the output pass succeeded. Raw RHI capture retains both attempts.
    static Result Compose(ExtractedRenderScene& scene, ScopedSceneCounters& counters,
        const Draw& draw, const Resolve& resolve = {}, const std::function<void()>& resetExternal = {});
};
} // namespace Aurora
