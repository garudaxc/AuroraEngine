#pragma once

#include "Render/AtmosphereFog.h"
#include "Render/DirectionalShadow.h"
#include "Render/RenderVisualization.h"
#include "Render/SceneRenderExtractor.h"
#include "Render/ShadowRender.h"
#include "Render/StudioEnvironment.h"
#include "Resource/Texture.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aurora
{

class SceneDynamicRenderer
{
public:
    bool Initialize(IShaderAssetLibrary& assets, std::string& error);
    void Reset();
    bool IsInitialized() const { return initialized_; }

    // Ensures GPU meshes/textures exist for all dynamic models in the extracted scene
    // and updates read-only bounds/triangle stats on mutable ModelComponents.
    bool Prepare(ExtractedRenderScene& extracted, std::string& error);

    std::vector<ShadowCasterDraw> CollectShadowCasters(const ExtractedRenderScene& extracted) const;

    bool DrawOpaque(const ExtractedRenderScene& extracted,
        const StudioEnvironment& environment,
        const DirectionalShadowFrame* shadowFrame,
        const FogSettings* fog,
        RenderVisualizationMode vizMode,
        std::string& error);

private:
    struct GpuSubMesh
    {
        std::uint32_t firstIndex = 0;
        std::uint32_t indexCount = 0;
        int materialIndex = -1;
    };

    struct GpuMaterial
    {
        Texture* base = nullptr;
        Texture* normal = nullptr;
        Texture* metallic = nullptr;
        Texture* roughness = nullptr;
        Texture* emissive = nullptr;
        Texture* ao = nullptr;
        Texture* opacity = nullptr;
        float alphaCutoff = 0.0f;
        Vector4f baseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
        float metallicFactor = 0.0f;
        float roughnessFactor = 0.5f;
        Vector3f emissiveFactor = Vector3f::ZERO;
    };

    struct GpuMeshEntry
    {
        std::unique_ptr<CGPUGeometryBuffer> buffer;
        std::vector<std::unique_ptr<Texture>> ownedTextures;
        std::vector<GpuSubMesh> subMeshes;
        std::vector<GpuMaterial> materials;
        AABB bounds;
        std::uint64_t vertexCount = 0;
        std::uint64_t triangleCount = 0;
        std::uint64_t lastUseFrame = 0;
    };

    bool BindProgramHandles(std::string& error);
    std::string BuildPrimitiveKey(const ModelComponent& model) const;
    GpuMeshEntry* GetOrCreatePrimitive(const ModelComponent& model, std::string& error);
    GpuMeshEntry* GetOrCreateGltf(const ModelComponent& model, std::string& error);
    void EvictUnusedMeshes();
    void EnsureDefaults();

    bool initialized_ = false;
    std::uint64_t deviceGeneration_ = 0;
    std::shared_ptr<const ShaderAsset> shaderAsset_;
    CVertexFactory vertexFactory_;
    std::unique_ptr<ShaderProgram> program_;
    ShaderProgram::Parameters view_;
    ShaderProgram::Parameters material_;
    ShaderProgram::Parameters object_;
    DirectionalShadowReceiver shadow_;
    AtmosphereFogReceiver fog_;
    RenderVisualizationReceiver viz_;

    ShaderProgram::Parameter viewProj_;
    ShaderProgram::Parameter lightDir_;
    ShaderProgram::Parameter lightIntensity_;
    ShaderProgram::Parameter lightColor_;
    ShaderProgram::Parameter camPos_;
    ShaderProgram::Parameter world_;
    ShaderProgram::Parameter normalTransform_;

    ShaderProgram::Parameter baseTexture_;
    ShaderProgram::Parameter normalMap_;
    ShaderProgram::Parameter metallicMap_;
    ShaderProgram::Parameter roughnessMap_;
    ShaderProgram::Parameter emissiveMap_;
    ShaderProgram::Parameter aoMap_;
    ShaderProgram::Parameter opacityMap_;
    ShaderProgram::Parameter alphaCutoff_;
    ShaderProgram::Parameter useMaterialFactors_;
    ShaderProgram::Parameter metallicFactor_;
    ShaderProgram::Parameter roughnessFactor_;
    ShaderProgram::Parameter baseColorFactor_;
    ShaderProgram::Parameter emissiveFactor_;
    ShaderProgram::Parameter disableShadowReceive_;
    ShaderProgram::Parameter baseSampler_;

    std::unique_ptr<Texture> whiteTex_;
    std::unique_ptr<Texture> blackTex_;
    std::unique_ptr<Texture> flatNormalTex_;
    std::unordered_map<std::string, GpuMeshEntry> meshCache_;
    std::unordered_map<std::string, std::uint64_t> failedGltfCache_;
    std::uint64_t frameCounter_ = 0;
};

} // namespace Aurora
