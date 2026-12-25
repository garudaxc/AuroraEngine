#pragma once

#include "FbxPreview.h"
#include "FbxPreviewSession.h"

#include "Math/Color.h"
#include "Math/Matrix.h"
#include "Render/DirectionalShadow.h"
#include "Render/FrameReadback.h"
#include "Render/HdrScene.h"
#include "Render/PostProcess.h"
#include "Render/SceneDynamicRenderer.h"
#include "Render/SceneRenderExtractor.h"
#include "Render/SkinningPass.h"
#include "Render/StudioEnvironment.h"
#include "Scene/AABB.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>

namespace FbxViewer
{

inline constexpr const char* MaterialPresetNames[] = {"Unlit", "Lit", "PBR"};
inline constexpr const char* MaterialPresetShaders[] = {"preview-unlit", "preview-lit", "forward-pbr"};

struct PreviewDrawView
{
    Aurora::Matrix4f world;
    Aurora::AABB bounds;
    Aurora::Matrix4f viewProjection;
    Aurora::Vector3f eye;
};

struct PreviewProgram
{
    Aurora::ShaderProgram program;
    Aurora::ShaderProgram::Parameters view;
    Aurora::ShaderProgram::Parameters material;
    Aurora::ShaderProgram::Parameters object;
    Aurora::Vector4f defaultColor{0.32f, 0.32f, 0.32f, 1.0f};
    float defaultMetallic = 0.0f;
    float defaultRoughness = 0.5f;
    Aurora::ShaderProgram::Parameter projection, direction, intensity, lightColor, baseColor, pattern, texture;
    Aurora::ShaderProgram::Parameter cameraPosition, metallic, roughness, pbrMaps, pbrChannels;
    Aurora::ShaderProgram::Parameter normalMap, metallicMap, roughnessMap;
    Aurora::ShaderProgram::Parameter opacityMap, emissiveMap, aoMap, alphaCutoff;
    Aurora::ShaderProgram::Parameter world, normalTransform;
    Aurora::DirectionalShadowReceiver shadow;
    bool linearHdr = false;

    bool Create(const std::shared_ptr<const Aurora::ShaderAsset>& asset, const char* pass,
        const Aurora::CVertexFactory& factory, const Aurora::StudioEnvironment& environment, std::string& error);
    void SetView(const PreviewDrawView& frame, const PreviewShaders& settings);
    bool SupportsRoutedTextures() const { return opacityMap && emissiveMap && alphaCutoff; }
    bool SupportsNormalMaps() const { return normalMap && (SupportsRoutedTextures() || pbrMaps); }
    void SetPbrMaps(const PreviewModel& model, const DrawRange& range, const Material* source,
        Aurora::Texture* baseImage, bool normalMapsEnabled);
    bool SetRoutedTextures(const PreviewRoutedDraw& draw, Aurora::Texture* flatNormal);
    void SetSurface(const Aurora::Vector4f& color, float displayPattern, Aurora::Texture* image);

private:
    template<class T>
    static bool Assign(Aurora::ShaderProgram::Parameters& params,
        const Aurora::ShaderProgram::Parameter& parameter, const T& value)
    {
        return !parameter || params.Set(parameter, value);
    }
};

struct PreviewRenderRequest
{
    int sidebar = 0;
    Aurora::uint width = 0;
    Aurora::uint height = 0;
    Aurora::uint viewHeight = 0;
    Aurora::Color clearColor;
    PreviewStyle style{};
    const PreviewShaders& settings;
    bool interactive = false;
    bool shadowsEnabled = false;
    bool normalMapsEnabled = true;
    bool showSkeleton = false;
    bool fitSkeleton = false;
    bool showNormals = false;
    bool showTangentSpace = false;
    std::optional<std::size_t> selectedNodeIndex;
    std::size_t selectedUvIndex = 0;
};

struct PreviewFrameResult
{
    bool rendered = false;
    Aurora::Matrix4f view = Aurora::Matrix4f::IDENTITY;
    PreviewDrawView drawView{};
    std::uint32_t modelDraws = 0;
    bool shadowMap = false;
    bool hdr = false;
};

class PreviewRenderer
{
public:
    bool Initialize(PreviewShaders& settings, const PreviewStyle& style, bool interactive,
        const Aurora::CVertexFactory& meshFactory, std::string& error);
    void Shutdown();

    bool SelectMaterialPreset(int preset, const Aurora::CVertexFactory& meshFactory, std::string& error);
    void ResetModelState();
    void ClearDirections();

    PreviewFrameResult RenderFrame(PreviewSession& session, Aurora::ExtractedRenderScene& extracted,
        const PreviewRenderRequest& request, std::string& errorOut);

    bool HasHdrScene() const { return static_cast<bool>(hdrScene_); }
    Aurora::SceneDynamicRenderer& DynamicRenderer() { return dynamicRenderer_; }
    bool SupportsWireframe() const { return supportsWireframe_; }
    bool SupportsNormalMaps() const { return currentMaterial_ && currentMaterial_->SupportsNormalMaps(); }
    bool HasPbrMaps() const { return currentMaterial_ && (currentMaterial_->SupportsRoutedTextures() || currentMaterial_->pbrMaps); }
    bool SupportsRoutedTextures() const { return currentMaterial_ && currentMaterial_->SupportsRoutedTextures(); }
    int MaterialPreset() const { return materialPreset_; }
    bool ShaderDrawFailed() const { return shaderDrawFailed_; }
    const std::string& FxaaError() const { return fxaaError_; }
    const std::string& ShadowError() const { return shadowError_; }
    const std::string& SkinningError() const { return skinningError_; }
    const std::string& DirectionError() const { return directionError_; }

private:
    PreviewProgram* LoadProgram(const std::string& id, const char* pass, const Aurora::CVertexFactory& factory,
        std::string& error);
    void ReportDrawFailure(const std::string& error, std::string& errorOut);
    bool DrawWith(PreviewProgram& shader, const Aurora::RenderOperator& op, std::string& errorOut);
    void DrawTriangles(PreviewProgram& shader, const PreviewSession& session, const PreviewModel& model,
        std::size_t first, std::size_t count, std::string& errorOut);
    Aurora::RenderOperator ModelTriangles(const PreviewSession& session, const PreviewModel& model,
        std::size_t first, std::size_t count) const;
    void ExecuteSkinning(PreviewSession& session, const PreviewModel& model, bool interactive, std::string& errorOut);
    Aurora::DirectionalShadowFrame RenderShadows(const PreviewSession& session, const PreviewModel& model,
        const PreviewDrawView& view, const PreviewShaders& settings, bool routed);
    PreviewProgram& SurfaceProgram(const PreviewStyle& style, bool interactive) const;
    void DrawModel(const PreviewSession& session, const PreviewModel& model, const PreviewDrawView& view,
        PreviewProgram& shader, const PreviewRenderRequest& request, std::string& errorOut);
    bool DrawWithFxaa(const PreviewRenderRequest& request, const std::function<void()>& drawScene);
    void UploadDirections(const PreviewModel& model, std::size_t nodeIndex, const UvSet* set);
    void DrawDirections(const PreviewModel& model, const PreviewDrawView& view, const PreviewRenderRequest& request,
        std::string& errorOut);

    std::unique_ptr<Aurora::IShaderAssetLibrary> assets_;
    Aurora::StudioEnvironment environment_;
    Aurora::HdrScene hdrScene_;
    Aurora::PostProcess postProcess_;
    Aurora::SceneDynamicRenderer dynamicRenderer_;
    Aurora::uint64 fxaaDeviceGeneration_ = 0;
    std::string fxaaError_;
    Aurora::SkinningPass skinningPass_;
    std::shared_ptr<const Aurora::ShaderAsset> skinningShader_;
    std::string skinningError_;
    Aurora::DirectionalShadowPass shadowPass_;
    std::shared_ptr<const Aurora::ShaderAsset> shadowCaster_;
    std::shared_ptr<const Aurora::ShaderAsset> maskedShadowCaster_;
    std::unique_ptr<Aurora::Texture> flatNormal_;
    std::uint64_t flatNormalGeneration_ = 0;
    bool shadowAssetLoadAttempted_ = false;
    std::string shadowAssetLoadError_;
    std::string shadowError_;
    std::unordered_map<std::string, std::unique_ptr<PreviewProgram>> programs_;
    PreviewProgram* solid_ = nullptr;
    PreviewProgram* vertexColor_ = nullptr;
    PreviewProgram* wireOverlay_ = nullptr;
    PreviewProgram* currentMaterial_ = nullptr;
    PreviewProgram* checkerMaterial_ = nullptr;
    PreviewProgram* directions_ = nullptr;
    bool shaderDrawFailed_ = false;
    std::uint32_t modelDraws_ = 0;
    bool modelShadowMap_ = false;
    bool supportsWireframe_ = true;
    int materialPreset_ = 2;
    Aurora::CVertexFactory directionFactory_;
    std::unique_ptr<Aurora::CGPUGeometryBuffer> directionGeometry_;
    std::optional<std::tuple<std::size_t, std::optional<std::size_t>, std::uint64_t>> directionSelection_;
    Aurora::int32 directionCount_ = 0;
    std::string directionError_;
};

} // namespace FbxViewer
