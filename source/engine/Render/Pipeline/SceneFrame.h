#pragma once

#include "Math/Color.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/Visibility/GpuDrivenScene.h"
#include "Render/PostProcess/PostProcess.h"
#include "Render/PostProcess/ImageSettings.h"
#include "Render/RHI/RhiDebug.h"
#include "Render/Pipeline/SceneRenderExtractor.h"

#include <functional>
#include <map>
#include <optional>

namespace Aurora
{
class SkinnedModel;
class StudioEnvironment;
class ViewTimings;
enum class FrameStatus { Rendered, Skipped, Failed };
enum class HdrPolicy { Required, Automatic, Disabled };

struct FrameResult
{
    FrameStatus status = FrameStatus::Failed;
    std::uint64_t requestId = 0;
    std::string stage, error;
    std::string fxaaFallback, shadowFallback, aoFallback, depthFallback, environmentFallback;
    bool recoverable = false;
    bool hdr = false, fxaa = false, replayed = false;
    bool shadowMap = false, rtShadow = false, rtao = false, hiZ = false, gpuCulling = false;
    explicit operator bool() const { return status == FrameStatus::Rendered; }
};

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
    int top = 0;
    nlohmann::json pipeline;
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
    nlohmann::json particleStats;
    nlohmann::json effectStats;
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
    using ExportTarget = std::function<bool(std::vector<std::uint8_t>&, uint32&, uint32&,
        float&, float&, std::string&)>;
    std::map<std::string, ExportTarget> exportTargets;
    std::vector<ExternalNodeRenderState> externalNodes;
};

// Optional synchronous observer. No agent, capture or readback is required by the renderer.
class SceneFrameObserver
{
public:
    virtual ~SceneFrameObserver() = default;
    virtual void Publish(const ExtractedRenderScene&, const SceneFrameInfo&, const ScopedSceneCounters&) = 0;
};

struct SceneViewRequest
{
    unsigned width = 0, height = 0;
    PostProcess::Viewport viewport{};
    Color clearColor = Color::BLACK;
    bool clearOutput = true;
    bool exactGpuStats = false, synchronousTerrain = false;
    HdrPolicy hdr = HdrPolicy::Required;
    const ExtractedCamera* fallbackCamera = nullptr;
    const PostProcessComponent* postOverride = nullptr;
    std::optional<bool> showSky;
    SceneFrameObserver* observer = nullptr;
    ImageSettings image{};
    // After clustered light selection and before the main view's geometry.
    // Optional per-light visibility resources live through the linear composite.
    using PrepareLighting = std::function<bool(ViewLights&, const ExtractedCamera&, unsigned,
        ViewTimings&, std::string&)>;
    PrepareLighting prepareLighting;
    // Between opaque/transparent geometry and image resolve. Both targets are unbound here.
    using LinearPass = std::function<bool(RenderTarget&, RenderTarget&, const ExtractedCamera&,
        ViewTimings&, std::string&)>;
    LinearPass linearPass;

    SceneViewRequest() = default;
    SceneViewRequest(unsigned w, unsigned h) : width(w), height(h), viewport{0, 0, w, h} {}
    double oceanTime = -1; // Negative uses the engine simulation clock.

    bool FullViewport() const
    {
        return !viewport.x && !viewport.y && viewport.width == width && viewport.height == height;
    }
};

struct SceneSkin
{
    NodeId node = InvalidNodeId;
    SkinnedModel& model;
    const std::vector<Matrix4f>& joints;
    Matrix4f world;
    Vector3f shadowFocus;
    const char* pathType = "skinned";
};

// The renderer owns pass boundaries and dynamic models. The host supplies only
// its own geometry and bindings, borrowed for this synchronous request.
struct SceneDrawContext
{
    const ExtractedRenderScene& scene;
    const StudioEnvironment& environment;
    const DirectionalShadowFrame& shadow;
    std::string& error;
};

struct SceneDrawSource
{
    using Draw = std::function<bool(const SceneDrawContext&)>;
    ExternalNodeRenderState node;
    std::vector<ShadowCasterDraw> casters;
    Draw beforeDynamic, afterDynamic, transparent, display, overlay;
};
} // namespace Aurora
