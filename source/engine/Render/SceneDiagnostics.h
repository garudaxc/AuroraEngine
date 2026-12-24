#pragma once

#include "Core/AgentServer.h"
#include "Render/RhiDebug.h"
#include "Render/SceneRenderExtractor.h"
#include <memory>

namespace Aurora
{

// Application-specific facts that cannot be inferred from the component configuration.
struct SceneFrameInfo
{
    int left = 0;
    int width = 0;
    int height = 0;
    bool characterSample = false;
    bool hdrAvailable = false;
    bool hdr = false;
    bool shadowMap = false;
    bool rtShadow = false;
    bool rtao = false;
    bool externalReady = false;
    std::uint32_t externalDraws = 0;
    AABB externalBounds;
};

class SceneDiagnostics
{
public:
    SceneDiagnostics(AgentServer& server, const Scene& scene, std::vector<std::string>& registered);
    ~SceneDiagnostics();
    void Publish(const ExtractedRenderScene& extracted, const SceneFrameInfo& info, const ScopedSceneCounters& counters);

private:
    struct Snapshot;
    std::unique_ptr<Snapshot> frame_;
    AgentServer& server_;
    const Scene& scene_;
};

} // namespace Aurora
