#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "Render/Environment/AtmosphereFog.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/Textures/ManagedTexture.h"
#include "Render/Diagnostics/RenderVisualization.h"
#include "Render/Lighting/RtaoPass.h"
#include "Render/Lighting/RtShadowPass.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Render/Environment/StudioEnvironment.h"
#include "Render/Terrain/TerrainGenerator.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aurora
{

struct alignas(16) GpuTerrainPatchInstance
{
    float originAndSize[4]{0.0f, 0.0f, 16.0f, 0.0f}; // xy = patchMinXY, z = sizeX, w = lodLevel
    float morphParams[4]{0.0f, 1.0f, 16.0f, 0.0f};   // x = morphStart, y = morphEnd, z = sizeY
};
static_assert(sizeof(GpuTerrainPatchInstance) == 32, "GpuTerrainPatchInstance must remain 32 bytes.");

// Static complete quadtree over a power-of-two terrain heightfield supporting 3D frustum culling
// and continuous distance-based CDLOD selection with guaranteed adjacent LOD delta <= 1.
class TerrainQuadtree
{
public:
    void Build(const TerrainCpuField& field, uint32 patchGridSize);
    void Clear();
    bool IsBuilt() const { return !nodes_.empty(); }

    uint32 MaxLodLevel() const { return maxLodLevel_; }
    uint32 LeafGridDim() const { return leafGridDim_; }
    uint32 NodeCount() const { return static_cast<uint32>(nodes_.size()); }

    void SelectPatches(const Matrix4f& viewProj,
        const Vector3f& cameraPos,
        float lodDistanceScale,
        float morphStartRatio,
        uint32 minLodLevel,
        std::vector<GpuTerrainPatchInstance>& outPatches,
        std::vector<uint32>* outLodHistogram = nullptr) const;

    // Selects coarse patches overlapping a directional shadow orthographic frustum (no camera-distance bias).
    void SelectShadowPatches(const Matrix4f& lightWorldToClip,
        uint32 targetShadowLod,
        std::vector<GpuTerrainPatchInstance>& outPatches) const;

private:
    struct Plane
    {
        float a = 0.0f, b = 0.0f, c = 0.0f, d = 0.0f;
    };

    struct Node
    {
        float minX = 0.0f, minY = 0.0f;
        float sizeX = 0.0f, sizeY = 0.0f;
        float minZ = 0.0f, maxZ = 0.0f;
        uint32 lodLevel = 0;
        int children[4]{-1, -1, -1, -1};
    };

    static void ExtractFrustumPlanes(const Matrix4f& vp, Plane outPlanes[6]);
    static bool AabbIntersectsFrustum(const Node& n, const Plane planes[6]);
    static float DistanceSqPointToNode(const Vector3f& p, const Node& n);

    void SelectRecursive(int nodeIdx,
        const Plane planes[6],
        const Vector3f& cameraPos,
        const std::vector<float>& lodRanges,
        float morphStartRatio,
        uint32 minLodLevel,
        std::vector<GpuTerrainPatchInstance>& outPatches,
        std::vector<uint32>* outLodHistogram) const;

    void SelectShadowRecursive(int nodeIdx,
        const Plane planes[6],
        uint32 targetLod,
        std::vector<GpuTerrainPatchInstance>& outPatches) const;

    std::vector<Node> nodes_;
    int rootIndex_ = -1;
    uint32 leafGridDim_ = 0;
    uint32 maxLodLevel_ = 0;
    float leafWorldSize_ = 16.0f;
};

struct TerrainRenderStats
{
    std::uint32_t terrainCount = 0;
    std::uint32_t visiblePatches = 0;
    std::uint64_t renderedTriangles = 0;
    std::uint64_t vramBytes = 0;
    std::uint64_t uncompressedEquivalentBytes = 0;
    std::string buildState = "none";
    float buildProgress = 0.0f;
};

class TerrainRenderer
{
public:
    static constexpr char ForwardShaderId[] = "terrain-cdlod";
    static constexpr char ShadowCasterShaderId[] = "terrain-shadow-caster";
    static constexpr char RtaoGBufferShaderId[] = "rtao-gbuffer-terrain";

    bool Initialize(IShaderAssetLibrary& assets, std::string& error);
    void Reset();
    bool IsInitialized() const { return initialized_; }

    // Prepares/polls async terrain builds & GPU uploads. Set syncBuild=true for deterministic single-frame completion.
    bool Prepare(ExtractedRenderScene& extracted, bool syncBuild, std::string& error,
        bool staging = false);

    bool FlushAll(std::string& error);

    // Build a synchronous edit without touching the live entry. Commit only after the scene edit succeeds.
    bool PrepareEdit(TerrainComponent& candidate, const Vector3f& worldPos,
        std::shared_ptr<const TerrainCpuField>& field,
        std::function<void(NodeId, TerrainComponent&)>& commit, std::string& error);

    bool DrawDepth(const ExtractedRenderScene& extracted, std::string& error);

    bool DrawOpaque(const ExtractedRenderScene& extracted,
        const StudioEnvironment& environment,
        const DirectionalShadowFrame* shadowFrame,
        const FogSettings* fog,
        const RtaoFrame* rtaoFrame,
        const RtShadowFrame* rtShadowFrame,
        RenderVisualizationMode vizMode,
        std::string& error,
        bool depthPrepassed = false);

    bool DrawShadow(const ExtractedRenderScene& extracted,
        const Matrix4f& lightWorldToClip,
        std::string& error, unsigned cascade = 0, float worldTexel = 0.0f);

    bool DrawGBuffer(const ExtractedRenderScene& extracted, std::string& error);

    // Returns the latest synchronized CPU heightfield for physics or Agent queries.
    std::shared_ptr<const TerrainCpuField> GetCpuField(NodeId nodeId) const;
    // Reject a stale field after scene restore or a world-space transform change.
    std::shared_ptr<const TerrainCpuField> GetCpuField(const SceneNode& node) const;
    TerrainRenderStats GetLastFrameStats() const { return lastStats_; }

private:
    struct TerrainGpuEntry
    {
        std::uint64_t requestedRevision = 0;
        std::uint64_t heightUploadedRevision = 0;
        std::uint64_t lastUseFrame = 0;
        std::uint64_t depthPreparedFrame = 0;
        TerrainRecipe recipe;
        std::shared_ptr<const TerrainCpuField> cpuField;
        struct PendingField { std::shared_ptr<const TerrainCpuField> value; };
        std::shared_ptr<PendingField> pendingCpuField;
        TerrainQuadtree quadtree;

        ManagedTexture heightTex;
        ManagedTexture splatTex;
        ManagedTexture macroTex;
        ManagedTextureArray albedoArray;
        ManagedTextureArray normalArray;
        ManagedTextureArray ormArray;
        ManagedTextureArray heightArray;
        bool layersRequested = false;

        std::unique_ptr<GPUBuffer> patchInstanceBuffer;
        std::uint32_t patchBufferCapacity = 0;
        // Each level has a separate instance stream for the lifetime of the frame.
        std::array<std::unique_ptr<GPUBuffer>, 4> shadowPatchInstanceBuffer;
        std::array<std::uint32_t, 4> shadowPatchBufferCapacity{};
        std::vector<GpuTerrainPatchInstance> visiblePatches;
        std::vector<GpuTerrainPatchInstance> shadowPatches;
    };

    struct ForwardProgramState
    {
        std::unique_ptr<ShaderProgram> program;
        ShaderProgram::Parameters view;
        ShaderProgram::Parameters material;
        ShaderProgram::Parameters object;
        DirectionalShadowReceiver shadow;
        AtmosphereFogReceiver fog;
        RtaoReceiver rtao;
        RtShadowReceiver rtShadow;
        RenderVisualizationReceiver viz;

        ShaderProgram::Parameter viewProj;
        ShaderProgram::Parameter lightDir;
        ShaderProgram::Parameter lightIntensity;
        ShaderProgram::Parameter lightColor;
        ShaderProgram::Parameter camPos;

        ShaderProgram::Parameter minXYSizeXY;
        ShaderProgram::Parameter heightParams;
        ShaderProgram::Parameter texelParams;
        ShaderProgram::Parameter morphCamera;

        ShaderProgram::Parameter layerTileScales;
        ShaderProgram::Parameter layerHeightContrasts;
        ShaderProgram::Parameter layerTriplanarMask;
        ShaderProgram::Parameter triplanarSlopeParams;
        ShaderProgram::Parameter macroParams;

        ShaderProgram::Parameter heightmapTex;
        ShaderProgram::Parameter splatmapTex;
        ShaderProgram::Parameter albedoArrayTex;
        ShaderProgram::Parameter normalArrayTex;
        ShaderProgram::Parameter ormArrayTex;
        ShaderProgram::Parameter heightArrayTex;
        ShaderProgram::Parameter macroTex;
        ShaderProgram::Parameter clampSampler;
        ShaderProgram::Parameter wrapSampler;

        bool Bind(const std::shared_ptr<const ShaderAsset>& asset, std::string& error);
        void Reset();
    };

    struct ShadowProgramState
    {
        std::unique_ptr<ShaderProgram> program;
        ShaderProgram::Parameters view;
        ShaderProgram::Parameters material;
        ShaderProgram::Parameters object;

        ShaderProgram::Parameter shadowViewProj;
        ShaderProgram::Parameter minXYSizeXY;
        ShaderProgram::Parameter heightParams;
        ShaderProgram::Parameter texelParams;
        ShaderProgram::Parameter morphCamera;
        ShaderProgram::Parameter heightmapTex;
        ShaderProgram::Parameter clampSampler;

        bool Bind(const std::shared_ptr<const ShaderAsset>& asset, std::string& error);
        void Reset();
    };

    struct GBufferProgramState
    {
        std::unique_ptr<ShaderProgram> program;
        ShaderProgram::Parameters view;
        ShaderProgram::Parameters material;
        ShaderProgram::Parameters object;

        ShaderProgram::Parameter viewProj;
        ShaderProgram::Parameter minXYSizeXY;
        ShaderProgram::Parameter heightParams;
        ShaderProgram::Parameter texelParams;
        ShaderProgram::Parameter morphCamera;
        ShaderProgram::Parameter heightmapTex;
        ShaderProgram::Parameter clampSampler;

        bool Bind(const std::shared_ptr<const ShaderAsset>& asset, std::string& error);
        void Reset();
    };

    struct PatchMesh
    {
        uint32 gridSize = 0;
        std::unique_ptr<CGPUGeometryBuffer> geometry;
        uint32 indexCount = 0;
    };

    void EnsureFallbackTextures();
    PatchMesh* GetOrCreatePatchMesh(uint32 gridSize);
    bool EnsurePatchInstanceBuffer(std::unique_ptr<GPUBuffer>& buffer,
        std::uint32_t& capacity,
        const std::vector<GpuTerrainPatchInstance>& patches);
    void KickHeightBuild(TerrainGpuEntry& entry);
    void KickSplatAndLayerBuilds(TerrainGpuEntry& entry);
    void PublishHeight(TerrainGpuEntry& entry);
    bool WaitForBuild(TerrainGpuEntry& entry, std::string& error);
    void UpdateEntryComponentStats(TerrainComponent& comp, const TerrainGpuEntry& entry) const;
    void EvictUnusedEntries();

    bool initialized_ = false;
    std::uint64_t deviceGeneration_ = 0;
    std::uint64_t frameCounter_ = 0;

    std::shared_ptr<const ShaderAsset> forwardAsset_;
    std::shared_ptr<const ShaderAsset> shadowAsset_;
    std::shared_ptr<const ShaderAsset> gbufferAsset_;
    CVertexFactory vertexFactory_;
    ForwardProgramState forward_;
    std::unique_ptr<ForwardProgramState> compact_;
    ShadowProgramState shadow_;
    GBufferProgramState gbuffer_;

    std::unique_ptr<Texture> fallbackHeightTex_;
    std::unique_ptr<Texture> fallbackSplatTex_;
    std::unique_ptr<Texture> fallbackMacroTex_;
    std::unique_ptr<Texture> fallbackAlbedoArray_;
    std::unique_ptr<Texture> fallbackNormalArray_;
    std::unique_ptr<Texture> fallbackOrmArray_;
    std::unique_ptr<Texture> fallbackHeightArray_;

    std::unordered_map<uint32, PatchMesh> patchMeshes_;
    std::unordered_map<NodeId, std::shared_ptr<TerrainGpuEntry>> entries_;
    TerrainRenderStats lastStats_;
};

} // namespace Aurora
