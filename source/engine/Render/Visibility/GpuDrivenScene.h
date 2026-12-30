#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "Render/RHI/GPUBuffer.h"
#include "Render/RHI/Renderer.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Scene/InstanceComponent.h"
#include "Scene/LODGroupComponent.h"
#include "Scene/SceneSpatialIndex.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace Aurora
{

// Registers r.GpuDriven.* CVars with the engine command system.
void RegisterGpuDrivenCVars();

struct GpuDrivenSettings
{
    bool enabled = true;
    bool hiZEnabled = true;
    bool freezeCulling = false;
    float lodBias = 1.0f;
    bool occluderInstances = true;
    float occluderMinRadius = 2.5f;
    std::string readbackMode = "auto"; // "auto", "sync", "async"
    std::uint32_t maxTotalInstances = 1000000u;
};

GpuDrivenSettings GetGpuDrivenSettings();

// 80 bytes per instance (uploaded to StructuredBuffer<GpuSceneInstance>, SRV t0).
struct alignas(16) GpuSceneInstance
{
    GpuInstanceData xformAndColor; // 64 B: row0, row1, row2 (pre-multiplied with node World), linearColor
    float worldSphere[4]{0.0f, 0.0f, 0.0f, 0.5f}; // xyz = worldCenter, w = worldRadius
};
static_assert(sizeof(GpuSceneInstance) == 80, "GpuSceneInstance must be 80 bytes.");

// 32 bytes per spatially coherent cluster of 1..64 instances (StructuredBuffer<GpuInstanceCluster>, SRV t1).
struct alignas(16) GpuInstanceCluster
{
    float boundSphere[4]{0.0f, 0.0f, 0.0f, 0.5f};
    std::uint32_t firstInstance = 0u;
    std::uint32_t instanceCount = 0u;
    std::uint32_t batchIndex = 0u;
    std::uint32_t flags = 0u; // bit0:castShadow, bit1:isOccluder, bit2:skipHiZ
};
static_assert(sizeof(GpuInstanceCluster) == 32, "GpuInstanceCluster must be 32 bytes.");

// 112 bytes per draw batch (StructuredBuffer<GpuDrawBatchDesc>, SRV t2).
struct GpuDrawBatchDesc
{
    std::uint32_t lodCount = 1u;
    std::int32_t forcedLod = -1;
    std::uint32_t minLod = 0u;
    std::uint32_t pad0 = 0u;

    float lodBias = 1.0f;
    float cullDistanceSq = 0.0f;
    float minScreenSize = 0.0f;
    float pad1 = 0.0f;

    float lodThresholds[4]{1.0f, 0.25f, 0.10f, 0.03f};
    std::uint32_t lodArgIndices[4]{0u, 0u, 0u, 0u};
    std::uint32_t lodSubMeshCounts[4]{0u, 0u, 0u, 0u};
    std::uint32_t lodVisibleOffsets[4]{0u, 0u, 0u, 0u};
    std::uint32_t lodVisibleCapacities[4]{0u, 0u, 0u, 0u};
};
static_assert(sizeof(GpuDrawBatchDesc) == 112, "GpuDrawBatchDesc must be 112 bytes.");

// 64 bytes global GPU culling counters (RWByteAddressBuffer, UAV u2).
struct GpuCullStats
{
    std::uint32_t totalClusters = 0u;
    std::uint32_t clustersCulledFrustum = 0u;
    std::uint32_t clustersCulledDistance = 0u;
    std::uint32_t clustersCulledHiZ = 0u;

    std::uint32_t totalInstances = 0u;
    std::uint32_t instancesCulledFrustum = 0u;
    std::uint32_t instancesCulledDistance = 0u;
    std::uint32_t instancesCulledHiZ = 0u;

    std::uint32_t visibleTotal = 0u;
    std::uint32_t visibleByLod[4]{0u, 0u, 0u, 0u};
    std::uint32_t overflowDropped = 0u;
    std::uint32_t pad[2]{0u, 0u};
};
static_assert(sizeof(GpuCullStats) == 64, "GpuCullStats must be 64 bytes.");

struct GpuDrivenBatchInfo
{
    // Only a single-source batch with exact indirect argument readback is attributable to a node.
    NodeId measuredNode = InvalidNodeId;
    std::string meshKey;
    std::uint32_t nodeCount = 0u;
    std::uint32_t inputInstances = 0u;
    std::uint32_t clusterCount = 0u;
    std::uint32_t lodCount = 1u;
    std::uint32_t visibleTotal = 0u;
    std::uint32_t visibleByLod[4]{0u, 0u, 0u, 0u};
    bool isOccluder = false;
    bool castsShadow = true;
    bool receiveShadow = true;
};

struct GpuDrivenFrameStats
{
    bool active = false;
    bool hizActive = false;
    bool depthPrepassActive = false;
    bool freezeCulling = false;
    bool readbackExact = false;
    std::uint32_t hizWidth = 0u;
    std::uint32_t hizHeight = 0u;
    std::uint32_t hizMipCount = 0u;
    std::uint32_t batches = 0u;
    std::uint32_t indirectDraws = 0u;
    GpuCullStats counters{};
    std::vector<GpuDrivenBatchInfo> batchInfos;
};

// Lightweight descriptor of one dynamic model node submitted for GPU-driven auto-batching.
struct GpuDrivenSubMeshDesc
{
    std::int32_t baseVertex = 0;
    std::uint32_t firstIndex = 0u;
    std::uint32_t indexCount = 0u;
    int materialIndex = -1;
};

struct GpuDrivenLodDesc
{
    std::uint32_t firstSubMesh = 0u;
    std::uint32_t subMeshCount = 0u;
    float screenSizeThreshold = 1.0f;
};

struct GpuDrivenMeshBinding
{
    std::string meshKey;
    CGPUGeometryBuffer* geometry = nullptr;
    Vector4f localBoundingSphere{0.0f, 0.0f, 0.0f, 0.5f};
    std::vector<GpuDrivenSubMeshDesc> subMeshes;
    std::vector<GpuDrivenLodDesc> lods;
    bool hasAlphaMask = false;
    const void* opaqueMeshPtr = nullptr; // Owned by SceneDynamicRenderer; valid for current frame.
};

struct GpuDrivenMaterialOverride
{
    bool overrideMaterial = false;
    Vector4f baseColor{0.8f, 0.8f, 0.8f, 1.0f};
    float metallic = 0.0f;
    float roughness = 0.5f;
    Vector3f emissive = Vector3f::ZERO;
    bool receiveShadow = true;
    unsigned lightMask = 0xffff;
};

struct GpuDrivenNodeInput
{
    NodeId nodeId = InvalidNodeId;
    GpuDrivenMeshBinding mesh;
    Matrix4f world = Matrix4f::IDENTITY;
    const InstanceComponent* instances = nullptr; // nullptr => single-instance auto-batched node
    const LODGroupComponent* lodGroup = nullptr;
    const ModelComponent* model = nullptr;
    GpuDrivenMaterialOverride materialOverride;
    bool castShadow = true;
    std::uint64_t geometryRevision = 0u;
};

// Manages GPU-side flat instance/cluster/batch/indirect-args buffers, Morton 3D clustering,
// and compute culling passes (Occluder / Shadow / Main View) with dual-backend parity.
class GpuDrivenScene
{
public:
    static constexpr char ClearShaderId[] = "gpu-cull-clear";
    static constexpr char CullShaderId[] = "gpu-cull";
    static constexpr std::uint32_t kClusterSize = 64u;

    static constexpr std::uint32_t kClusterFlagCastShadow = 1u << 0;
    static constexpr std::uint32_t kClusterFlagIsOccluder = 1u << 1;
    static constexpr std::uint32_t kClusterFlagSkipHiZ    = 1u << 2;

    static constexpr std::uint32_t kCullFlagHiZEnabled    = 1u << 0;
    static constexpr std::uint32_t kCullFlagOccludersOnly = 1u << 1;
    static constexpr std::uint32_t kCullFlagShadowPass    = 1u << 2;
    static constexpr std::uint32_t kCullFlagSkipDistance  = 1u << 3;

    // Pure CPU helpers (also directly exercised by GaUnitTests).
    static std::uint32_t ComputeMortonCode30(float nx, float ny, float nz);
    static void SortAndClusterInstances(std::vector<GpuSceneInstance>& instances,
        std::uint32_t firstInstanceOffset,
        std::uint32_t batchIndex,
        std::uint32_t clusterFlags,
        std::vector<GpuInstanceCluster>& outClusters);
    static GpuSceneInstance TransformInstanceToWorld(const GpuInstanceData& localData,
        const Matrix4f& nodeWorld,
        const Vector4f& localSphere);

    struct BatchRuntime
    {
        std::string meshKey;
        CGPUGeometryBuffer* geometry = nullptr;
        const void* opaqueMeshPtr = nullptr;
        GpuDrivenMaterialOverride materialOverride;
        std::vector<GpuDrivenSubMeshDesc> subMeshes;
        std::vector<GpuDrivenLodDesc> lods;
        GpuDrawBatchDesc desc{};
        std::uint32_t inputInstances = 0u;
        std::uint32_t clusterCount = 0u;
        bool isOccluder = false;
        bool castsShadow = true;
        std::vector<NodeId> sourceNodes;
    };

    bool Initialize(IShaderAssetLibrary& assets, std::string& error);
    void Reset();
    bool IsInitialized() const { return initialized_; }
    bool IsAvailable() const;
    bool HasBatches() const { return !batches_.empty() && totalClusters_ > 0u; }
    bool HasOccluderBatches() const { return hasOccluderClusters_; }
    bool HasShadowBatches() const { return hasShadowClusters_; }
    bool IsFrozenMainActive() const { return GetGpuDrivenSettings().freezeCulling && hasFrozenMainResult_; }

    // Synchronizes GPU instance/cluster/batch buffers from the current frame's extracted dynamic models.
    // Returns quickly with zero GPU upload when inputs are unchanged since the previous frame.
    bool SyncInputs(const std::vector<GpuDrivenNodeInput>& inputs, std::string& error);

    bool IsNodeManaged(NodeId id) const { return managedNodes_.find(id) != managedNodes_.end(); }

    enum class CullPassKind : std::uint8_t
    {
        OccluderPrepass = 0,
        ShadowPass = 1,
        MainView = 2,
    };

    // Executes gpu-cull-clear + gpu-cull outside any active RenderPass (recordInFrame = true).
    bool ExecuteCulling(CullPassKind kind,
        const Matrix4f& viewProj,
        const Vector3f& cameraPos,
        float fovRadians,
        float nearPlane,
        const Texture* hiZPyramid,
        uint32 hiZWidth,
        uint32 hiZHeight,
        uint32 hiZMipCount,
        bool depthPrepassActive,
        std::string& error,
        uint32 depthWidth = 0u,
        uint32 depthHeight = 0u);

    // Reads back GPU cull statistics (sync exact for headless/refresh or 2-frame ring async for interactive).
    void UpdateStatsReadback(bool forceExact);
    static void RequestExactReadbackOnce();
    static bool ConsumeExactReadbackRequest();

    const std::vector<BatchRuntime>& Batches() const { return batches_; }
    const GPUBuffer* IndirectArgsBuffer() const { return indirectArgsBuffer_.get(); }
    const GPUBuffer* ShadowArgsBuffer() const { return IsFrozenMainActive() ? frozenShadowArgs_.get() : indirectArgsBuffer_.get(); }
    const GPUBuffer* ShadowInstancesBuffer() const { return IsFrozenMainActive() ? frozenShadowInstances_.get() : visibleInstancesBuffer_.get(); }
    const GPUBuffer* VisibleInstancesBuffer() const { return visibleInstancesBuffer_.get(); }
    const GpuDrivenFrameStats& GetLastFrameStats() const { return lastStats_; }

private:
    struct alignas(16) ClearCbData
    {
        std::uint32_t argCount = 0u;
        std::uint32_t clearStats = 0u;
        std::uint32_t pad0 = 0u;
        std::uint32_t pad1 = 0u;
    };
    static_assert(sizeof(ClearCbData) == 16, "ClearCbData must be 16 bytes.");

    struct alignas(16) CullCbData
    {
        Matrix4f viewProj = Matrix4f::IDENTITY;
        Vector4f frustumPlanes[6]{};
        Vector4f cameraPosAndTanHalfFov{0.0f, 0.0f, 0.0f, 0.57735f};
        Vector4f hiZInfo{0.0f, 0.0f, 0.0f, 1e-4f};
        Vector4f clipAndBias{0.05f, 1.0f, 2.5f, 0.0f};
        std::uint32_t countsAndFlags[4]{0u, 0u, 0u, 0u};
    };
    static_assert(sizeof(CullCbData) == 224, "CullCbData must be 224 bytes.");

    bool EnsureCapacityBuffers(std::uint32_t instanceCount,
        std::uint32_t clusterCount,
        std::uint32_t batchCount,
        std::uint32_t argCount,
        std::uint32_t visibleSlotCount,
        std::string& error);

    bool initialized_ = false;
    std::uint64_t deviceGeneration_ = 0u;
    std::shared_ptr<const ShaderAsset> clearShaderAsset_;
    std::shared_ptr<const ShaderAsset> cullShaderAsset_;
    std::unique_ptr<GPUShaderObject> clearShader_;
    std::unique_ptr<GPUShaderObject> cullShader_;

    std::array<std::unique_ptr<GPUBuffer>, 3> cbClear_;
    std::array<std::unique_ptr<GPUBuffer>, 3> cbCull_;
    std::array<std::unique_ptr<GPUBuffer>, 2> cullStatsBuffers_;
    std::unique_ptr<Texture> fallbackHiZTexture_;

    std::unique_ptr<GPUBuffer> sceneInstancesBuffer_;
    std::unique_ptr<GPUBuffer> clustersBuffer_;
    std::unique_ptr<GPUBuffer> batchDescsBuffer_;
    std::unique_ptr<GPUBuffer> indirectArgsBuffer_;
    std::unique_ptr<GPUBuffer> visibleInstancesBuffer_;
    // Lazily allocate a second set only while inspecting a frozen main view.
    std::unique_ptr<GPUBuffer> frozenShadowArgs_, frozenShadowInstances_;

    std::uint32_t instanceCapacity_ = 0u;
    std::uint32_t clusterCapacity_ = 0u;
    std::uint32_t batchCapacity_ = 0u;
    std::uint32_t argCapacity_ = 0u;
    std::uint32_t visibleCapacity_ = 0u;
    float visibleQuotaMultiplier_ = 1.0f;

    std::vector<BatchRuntime> batches_;
    std::vector<DrawIndexedIndirectArgs> cpuBaseArgs_;
    std::unordered_set<NodeId> managedNodes_;
    std::uint32_t totalInstances_ = 0u;
    std::uint32_t totalClusters_ = 0u;
    std::uint32_t totalArgs_ = 0u;
    bool hasOccluderClusters_ = false;
    bool hasShadowClusters_ = false;

    std::uint64_t lastSyncHash_ = 0u;
    bool hasSyncedOnce_ = false;
    std::uint64_t statsWriteCursor_ = 0u;
    bool statsWritten_[2]{false, false};
    bool hasFrozenMainResult_ = false;
    bool mainCulledThisFrame_ = false;
    bool mainStatsPendingReadback_ = false;
    GpuDrivenFrameStats lastStats_;
};

} // namespace Aurora
