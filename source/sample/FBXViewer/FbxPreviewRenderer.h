#pragma once

#include "FbxPreview.h"
#include "FbxPreviewSession.h"

#include "Math/Color.h"
#include "Math/Matrix.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/Pipeline/SceneRenderer.h"
#include "Render/Pipeline/SceneDynamicRenderer.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Render/Characters/SkinningPass.h"
#include "Render/Environment/StudioEnvironment.h"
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
    Aurora::ShaderProgram::Parameter normalMap, ormMap, emissiveMap;
    Aurora::ShaderProgram::Parameter alphaCutoff, normalScale, occlusionStrength;
    Aurora::ShaderProgram::Parameter world, normalTransform;
    Aurora::DirectionalShadowReceiver shadow;
    bool linearHdr = false;

    bool Create(const std::shared_ptr<const Aurora::ShaderAsset>& asset, const char* pass,
        const Aurora::CVertexFactory& factory, const Aurora::StudioEnvironment& environment, std::string& error);
    void SetView(const PreviewDrawView& frame, const PreviewShaders& settings);
    bool SupportsRoutedTextures() const { return ormMap && emissiveMap && alphaCutoff; }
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
};

class PreviewRenderer
{
public:
    bool Initialize(Aurora::Scene& scene, PreviewShaders& settings, const PreviewStyle& style, bool interactive,
        const Aurora::CVertexFactory& meshFactory, std::string& error);
    void Shutdown();

    bool SelectMaterialPreset(int preset, const Aurora::CVertexFactory& meshFactory, std::string& error);
    void ResetModelState();
    void ClearDirections();

    PreviewFrameResult RenderFrame(PreviewSession& session, Aurora::Scene& scene,
        const PreviewRenderRequest& request, Aurora::SceneFrameObserver* observer, std::string& errorOut);

    bool HasHdrScene() const { return renderer_.HdrAvailable(); }
    Aurora::SceneRenderer& Renderer() { return renderer_; }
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
    PreviewProgram& SurfaceProgram(const PreviewStyle& style, bool interactive) const;
    void DrawModel(const PreviewSession& session, const PreviewModel& model, const PreviewDrawView& view,
        PreviewProgram& shader, const PreviewRenderRequest& request, const Aurora::DirectionalShadowFrame& shadow,
        std::string& errorOut);
    void UploadDirections(const PreviewModel& model, std::size_t nodeIndex, const UvSet* set);
    void DrawDirections(const PreviewModel& model, const PreviewDrawView& view, const PreviewRenderRequest& request,
        std::string& errorOut);

    std::unique_ptr<Aurora::IShaderAssetLibrary> assets_;
    Aurora::SceneRenderer renderer_;
    std::string fxaaError_;
    Aurora::SkinningPass skinningPass_;
    std::shared_ptr<const Aurora::ShaderAsset> skinningShader_;
    std::string skinningError_;
    std::unique_ptr<Aurora::Texture> flatNormal_;
    std::uint64_t flatNormalGeneration_ = 0;
    std::string shadowError_;
    std::unordered_map<std::string, std::unique_ptr<PreviewProgram>> programs_;
    PreviewProgram* solid_ = nullptr;
    PreviewProgram* vertexColor_ = nullptr;
    PreviewProgram* wireOverlay_ = nullptr;
    PreviewProgram* currentMaterial_ = nullptr;
    PreviewProgram* checkerMaterial_ = nullptr;
    PreviewProgram* directions_ = nullptr;
    bool shaderDrawFailed_ = false;
    bool supportsWireframe_ = true;
    int materialPreset_ = 2;
    Aurora::CVertexFactory directionFactory_;
    std::unique_ptr<Aurora::CGPUGeometryBuffer> directionGeometry_;
    std::optional<std::tuple<std::size_t, std::optional<std::size_t>, std::uint64_t>> directionSelection_;
    Aurora::int32 directionCount_ = 0;
    std::string directionError_;
};

} // namespace FbxViewer
