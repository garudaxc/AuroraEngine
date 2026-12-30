#pragma once

#include "Render/Environment/AtmosphereFog.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/Visibility/GpuDrivenScene.h"
#include "Render/Textures/GpuTextureCache.h"
#include "Render/TextureGen/SurfaceBaker.h"
#include "Render/MeshGen/GlbExporter.h"
#include "Render/MeshGen/ProceduralMaterial.h"
#include "Render/Diagnostics/RenderVisualization.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Render/Lighting/ShadowRender.h"
#include "Render/Environment/StudioEnvironment.h"
#include "Resource/Texture.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aurora
{

class TextureGenerator;
struct ReflectionView;

class SceneDynamicRenderer
{
public:
    bool Initialize(IShaderAssetLibrary& assets, std::string& error);
    void Reset();
    bool IsInitialized() const { return initialized_; }

    // Links a shared TextureGenerator or shaderpack path for procedural PBR material generation.
    void SetTextureGenerator(TextureGenerator* external);
    TextureGenerator* ResolveTextureGenerator();
    void SetTexturePackPath(const std::filesystem::path& packPath);
    void SetSurfaceLibrary(const std::filesystem::path& root);
    bool HasTextureGenerator() const;
    TextureGen::SurfaceBaker* ResolveSurfaceBaker();
    nlohmann::json SurfaceStats() const;
    bool SurfaceTool(const nlohmann::json& request, nlohmann::json& result, std::string& error);
    bool PreviewTexture(const nlohmann::json& request, nlohmann::json& result, std::string& error);
    GpuTextureCache& TextureCache() { return textureCache_; }
    const GpuTextureCache& TextureCache() const { return textureCache_; }
    GpuTextureCacheStats GetTextureMemoryStats() const;

    static std::uint32_t SelectLodForThresholds(float screenSize, int forcedLod, const std::vector<float>& thresholds);

    // Bakes TextureGen channels of a ProceduralMaterialSet into CPU RGBA8 images for GLB export.
    bool BakeProceduralMaterialImages(const MeshGen::ProceduralMaterialSet& materials,
        std::unordered_map<std::string, MeshGen::BakedMaterialImages>& outImages,
        std::string& error);

    // Used only on an isolated, unculled scene snapshot. Its material requests
    // share the live scheduler so the two scenes cannot double the frame budget.
    struct Warmup
    {
        SceneDynamicRenderer& live;
        std::size_t models = 0, surfaces = 0, readySurfaces = 0;
        std::uint64_t frameGeometryUpload = 0;
        bool ready = false;
    };
    // Vertex and index payloads, including every LOD, once per shared buffer.
    std::uint64_t ResidentGeometryBytes() const;
    bool CheckMaterials(const ModelComponent& model, const ProceduralAssetLibrary& assets,
        std::string& error) const;

    // Ensures GPU meshes/textures exist for all dynamic models in the extracted scene,
    // updates read-only bounds/triangle stats, and synchronizes GPU-driven auto-batches.
    bool Prepare(ExtractedRenderScene& extracted, std::string& error,
        std::vector<ExtractedModelDraw>* shadowOnly = nullptr,
        std::vector<ExtractedModelDraw>* reflected = nullptr,
        Warmup* warmup = nullptr);
    bool PrepareReflections(IShaderAssetLibrary& assets, std::string& error);

    std::vector<ShadowCasterDraw> CollectShadowCasters(const ExtractedRenderScene& extracted,
        const std::vector<ExtractedModelDraw>* extraShadowOnly = nullptr);

    // GPU-driven & Depth Pre-pass hooks (all ExecuteGpuCulling calls must run outside active RenderPasses).
    bool HasGpuDrivenBatches() const { return gpuDriven_.IsAvailable() && gpuDriven_.HasBatches(); }
    GpuDrivenScene& GpuDriven() { return gpuDriven_; }
    const GpuDrivenScene& GpuDriven() const { return gpuDriven_; }

    bool ExecuteGpuCulling(GpuDrivenScene::CullPassKind kind,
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

    // Draws large opaque static occluders and GPU-driven occluder instance clusters into the active Depth Pre-pass.
    bool DrawDepthOccluders(const ExtractedRenderScene& extracted, std::string& error);

    // Draws GPU-driven shadow-casting batches via DrawIndexedInstancedIndirect inside DirectionalShadowPass.
    bool DrawGpuShadowCasters(const Matrix4f& lightWorldToClip, std::string& error);

    void UpdateGpuStatsReadback(bool forceExact);

    bool DrawOpaque(const ExtractedRenderScene& extracted,
        const StudioEnvironment& environment,
        const DirectionalShadowFrame* shadowFrame,
        const FogSettings* fog,
        RenderVisualizationMode vizMode,
        std::string& error, const ReflectionView* reflection = nullptr, bool capture = false);

private:
    struct GpuSubMesh
    {
        std::int32_t baseVertex = 0;
        std::uint32_t firstIndex = 0;
        std::uint32_t indexCount = 0;
        int materialIndex = -1;
    };

    struct GpuLodLevel
    {
        std::uint32_t firstSubMesh = 0;
        std::uint32_t subMeshCount = 0;
        float screenSizeThreshold = 1.0f;
    };

    struct GpuMaterial
    {
        std::shared_ptr<const TextureGen::BakedSurface> baked;
        Vector4f paint{1,1,1,0};
        Vector4f effects{0,0,0,0};
        Texture* base = nullptr;
        Texture* normal = nullptr;
        Texture* orm = nullptr;
        Texture* emissive = nullptr;
        bool published = false;
        float alphaCutoff = 0.0f;
        float normalScale = 1.0f;
        float occlusionStrength = 1.0f;
        bool doubleSided = false;
        Vector4f baseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
        float metallicFactor = 0.0f;
        float roughnessFactor = 0.5f;
        Vector3f emissiveFactor = Vector3f::ZERO;
    };

    struct SlotBinding
    {
        std::string slot, name, variant, error;
        GpuMaterial next;
        std::shared_ptr<TextureGen::SurfaceTicket> request;
        uint64_t applied = UINT64_MAX;
        std::vector<size_t> indices;
    };
    struct GpuMeshEntry
    {
        std::shared_ptr<CGPUGeometryBuffer> buffer;
        std::vector<SlotBinding> bindings;
        std::string geometryKey;
        uint64_t geometryToken = 0;
        uint64_t geometryBytes = 0;
        bool vertexMasks = false;
        std::vector<std::string> slotNames;
        nlohmann::json fileMaterials;
        std::vector<std::unique_ptr<Texture>> ownedTextures;
        std::vector<std::shared_ptr<Texture>> sharedTextures;
        std::vector<GpuSubMesh> subMeshes;
        std::vector<GpuLodLevel> lods;
        std::vector<GpuMaterial> materials;
        std::shared_ptr<const MaterialTextureStatus> textureStatus;
        AABB bounds;
        Vector4f boundingSphere{0.0f, 0.0f, 0.0f, 0.5f};
        std::uint64_t materialRevision = 0;
        std::uint64_t vertexCount = 0;
        std::uint64_t triangleCount = 0;
        std::uint64_t lastUseFrame = 0;
    };

    struct GpuInstanceEntry
    {
        std::unique_ptr<GPUBuffer> buffer;
        std::uint64_t generationRevision = 0;
        std::uint32_t instanceCount = 0;
        std::uint64_t lastUseFrame = 0;
    };

    struct PbrVariants
    {
        std::shared_ptr<const ShaderAsset> solid, compact, compactSolid;
    };

    struct PbrProgramState
    {
        std::unique_ptr<ShaderProgram> program;
        ShaderProgram::Parameters view;
        ShaderProgram::Parameters material;
        ShaderProgram::Parameters object;
        DirectionalShadowReceiver shadow;
        AtmosphereFogReceiver fog;
        RenderVisualizationReceiver viz;

        ShaderProgram::Parameter viewProj;
        ShaderProgram::Parameter lightDir;
        ShaderProgram::Parameter lightIntensity;
        ShaderProgram::Parameter lightColor;
        ShaderProgram::Parameter camPos;
        ShaderProgram::Parameter world;
        ShaderProgram::Parameter normalTransform;
        ShaderProgram::Parameter markingLodScale;

        ShaderProgram::Parameter baseTexture;
        ShaderProgram::Parameter normalMap;
        ShaderProgram::Parameter ormMap;
        ShaderProgram::Parameter emissiveMap;
        ShaderProgram::Parameter alphaCutoff;
        ShaderProgram::Parameter useMaterialFactors;
        ShaderProgram::Parameter mobileSolidMaterial;
        ShaderProgram::Parameter metallicFactor;
        ShaderProgram::Parameter roughnessFactor;
        ShaderProgram::Parameter baseColorFactor;
        ShaderProgram::Parameter emissiveFactor;
        ShaderProgram::Parameter disableShadowReceive, lightReceiver;
        ShaderProgram::Parameter normalScale;
        ShaderProgram::Parameter occlusionStrength;
        ShaderProgram::Parameter drawLodLevel, paintTint, geometryEffects;
        ShaderProgram::Parameter baseSampler;

        std::unique_ptr<PbrProgramState> solid, compact;
        const char* bucket = "regular";
        bool Bind(const std::shared_ptr<const ShaderAsset>& asset, std::string& error,
            const PbrVariants* variants = nullptr);
        PbrProgramState& SelectLighting(bool dedicated)
        {
            return dedicated && compact ? *compact : *this;
        }
        void SetMarkingLodScale(float scale);
        void SetTransform(const Matrix4f& transform, const Matrix4f& normal);
        void Reset();
    };

    static const GpuMaterial* CutoutMaterial(const GpuMeshEntry& entry,
        const GpuSubMesh& submesh, bool overrideMaterial);

    bool BindProgramHandles(std::string& error);
    bool BindCommonViewState(PbrProgramState& state,
        const ExtractedRenderScene& extracted,
        const StudioEnvironment& environment,
        const DirectionalShadowFrame* shadowFrame,
        const FogSettings* fog,
        RenderVisualizationMode vizMode,
        std::string& error);
    PbrProgramState& BindSubMaterial(PbrProgramState& state, const GpuMeshEntry& entry, const GpuSubMesh& subMesh,
        const GpuDrivenMaterialOverride& factors, uint32_t lod, bool& isNoCull, bool& useOverride);
    void DrawModelEntry(PbrProgramState& state,
        const ExtractedModelDraw& draw,
        const GpuMeshEntry& entry,
        std::uint32_t lodIndex,
        const GPUBuffer* instanceBuffer,
        std::uint32_t instanceCount,
        CVertexFactory& factory);
    std::uint32_t SelectModelLod(const ExtractedCamera& camera, const ExtractedModelDraw& draw,
        const GpuMeshEntry& entry) const;
    std::string BuildPrimitiveKey(const ModelComponent& model, const ProceduralAssetLibrary* assets) const;
    std::string BuildProceduralKey(const ModelComponent& model, const ProceduralAssetLibrary* assets) const;
    void ResetOwnedTextureGenerator();
    bool ReuseGeometry(const std::string& key, GpuMeshEntry& entry);
    void UpdateSurfaceBindings(GpuMeshEntry& entry);
    bool BuildProceduralGpuMaterials(GpuMeshEntry& entry,
        const std::vector<std::string>& slotNames,
        const MeshGen::ProceduralMaterialSet& matSet,
        std::string& error);
    GpuMeshEntry* GetOrCreatePrimitive(const ModelComponent& model, const ProceduralAssetLibrary* assets, std::string& error);
    GpuMeshEntry* GetOrCreateGltf(const ModelComponent& model, std::string& error);
    GpuMeshEntry* GetOrCreateProcedural(const ModelComponent& model, const ProceduralAssetLibrary* assets, std::string& error);
    GpuMeshEntry* GetOrCreateCatalogAsset(const ModelComponent& model, std::string& error);
    GpuInstanceEntry* UpdateInstanceBuffer(NodeId nodeId, const InstanceComponent& instances);
    std::string ResolveMeshKey(const ModelComponent& model, const ProceduralAssetLibrary* assets) const;
    bool SyncGpuDriven(const ExtractedRenderScene& extracted, std::string& error);
    void EvictUnusedMeshes();
    void EnsureDefaults();

    bool initialized_ = false;
    std::uint64_t deviceGeneration_ = 0;
    std::shared_ptr<const ShaderAsset> shaderAsset_;
    std::shared_ptr<const ShaderAsset> instancedShaderAsset_;
    PbrVariants standardVariants_, instancedVariants_;
    PbrVariants maskedVariants_, maskedInstancedVariants_;
    std::shared_ptr<const ShaderAsset> depthShaderAsset_;
    std::shared_ptr<const ShaderAsset> depthInstancedShaderAsset_;
    std::shared_ptr<const ShaderAsset> cutoutShaderAsset_, cutoutInstancedShaderAsset_;
    std::shared_ptr<const ShaderAsset> maskedShaderAsset_, maskedInstancedShaderAsset_;
    PbrProgramState masked_, maskedInstanced_;
    CVertexFactory maskedFactory_, maskedInstancedFactory_;
    CVertexFactory vertexFactory_;
    CVertexFactory instancedVertexFactory_;
    PbrProgramState standard_;
    PbrProgramState reflective_;
    PbrProgramState instanced_;
    ShadowDepthProgram depthStandard_, depthInstanced_, cutout_, cutoutInstanced_;
    GpuDrivenScene gpuDriven_;

    std::shared_ptr<TextureGen::SurfaceBaker> surfaceBaker_;
    bool advancedForWarmup_ = false;
    void RecordGeometryUpload(GpuMeshEntry& entry, std::size_t vertices, std::size_t indices);
    uint64_t geometryBuilds_ = 0, vertexUploadBytes_ = 0, geometryUploadBytes_ = 0;
    TextureGenerator* externalTextureGen_ = nullptr;
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
    std::unique_ptr<TextureGenerator> ownedTextureGen_;
#endif
    std::filesystem::path texturePackPath_;
    std::filesystem::path surfaceLibrary_;
    bool textureGenWarned_ = false;

    std::unique_ptr<Texture> whiteTex_;
    std::unique_ptr<Texture> blackTex_;
    std::unique_ptr<Texture> flatNormalTex_;
    GpuTextureCache textureCache_;
    std::unordered_map<std::string, GpuMeshEntry> meshCache_;
    std::unordered_map<std::string, std::uint64_t> failedGltfCache_;
    std::unordered_map<std::string, std::uint64_t> failedProceduralCache_;
    std::unordered_map<std::string, std::uint64_t> failedCatalogCache_;
    std::unordered_map<NodeId, GpuInstanceEntry> instanceCache_;
    std::uint64_t frameCounter_ = 0;
};

} // namespace Aurora
