#pragma once

#include "Core/AgentServer.h"
#include "Render/GpuDrivenScene.h"
#include "Render/RhiDebug.h"
#include "Render/SceneRenderExtractor.h"
#include <functional>
#include <memory>
#include <vector>

namespace Aurora
{

struct ExternalNodeRenderState
{
    NodeId nodeId = InvalidNodeId;
    const char* pathType = "external";
    bool ready = false;
    std::uint32_t draws = 0;
    bool castsShadow = false;
    bool receivesShadow = false;
    AABB worldBounds;
};

// Application-specific facts that cannot be inferred from the component configuration.
struct SceneFrameInfo
{
    int left = 0;
    int width = 0;
    int height = 0;
    bool hdrAvailable = false;
    bool hdr = false;
    bool shadowMap = false;
    bool rtShadow = false;
    bool rtao = false;
    bool dynamicReceivesShadow = false;
    std::uint32_t infiniteGroundLightSlots = 0;
    nlohmann::json surfaceStats;
    std::uint32_t textureCount = 0;
    std::uint32_t compressedTextureCount = 0;
    std::uint64_t textureVramBytes = 0;
    std::uint32_t terrainCount = 0;
    std::uint32_t terrainVisiblePatches = 0;
    std::uint64_t terrainTriangles = 0;
    std::uint64_t terrainVramBytes = 0;
    std::uint64_t terrainUncompressedEquivalentBytes = 0;
    std::string terrainBuildState = "none";
    float terrainBuildProgress = 0.0f;
    GpuDrivenFrameStats gpuDriven;
    SpatialIndexStats spatialIndex;
    // Optional callback to export scene_depth (mipLevel < 0) or hiz_mipK (mipLevel >= 0) as RGBA8.
    std::function<bool(int mipLevel, std::vector<std::uint8_t>& outRgba, uint32& outW, uint32& outH,
        float& outMinD, float& outMaxD, std::string& error)> exportHiZ;
    std::vector<ExternalNodeRenderState> externalNodes;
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
