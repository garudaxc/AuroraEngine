#pragma once

#include "Core/AgentServer.h"
#include "Render/Pipeline/SceneFrame.h"
#include <memory>
#include <vector>

namespace Aurora
{

class SceneDiagnostics : public SceneFrameObserver
{
public:
    SceneDiagnostics(AgentServer& server, const Scene& scene, std::vector<std::string>& registered);
    ~SceneDiagnostics();
    void Invalidate();
    void Publish(const ExtractedRenderScene& extracted, const SceneFrameInfo& info, const ScopedSceneCounters& counters) override;

private:
    struct Snapshot;
    std::unique_ptr<Snapshot> frame_;
    std::uint64_t serial_ = 0;
    AgentServer& server_;
    const Scene& scene_;
};

} // namespace Aurora
