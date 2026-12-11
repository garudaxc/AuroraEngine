#pragma once

#include "FbxPreview.h"
#include "FbxPreviewSession.h"

#include "DX11/DirectionalShadowDX11.h"
#include "DX11/FrameReadbackDX11.h"
#include "DX11/HdrSceneDX11.h"
#include "DX11/ShaderAssetsDX11.h"
#include "DX11/ShaderProgramDX11.h"
#include "DX11/SkinningPassDX11.h"
#include "DX11/StudioEnvironmentDX11.h"
#include "Math/Color.h"
#include "Math/Matrix.h"
#include "Render/PostProcess.h"
#include "Scene/AABB.h"
#include "Scene/Camera.h"

#include <Windows.h>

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
    Aurora::ShaderProgramDX11 program;
    Aurora::ShaderProgramDX11::Parameters view;
    Aurora::ShaderProgramDX11::Parameters material;
    Aurora::ShaderProgramDX11::Parameters object;
    Aurora::Vector4f defaultColor{0.32f, 0.32f, 0.32f, 1.0f};
    float defaultMetallic = 0.0f;
    float defaultRoughness = 0.5f;
    Aurora::ShaderProgramDX11::Parameter projection, direction, intensity, lightColor, baseColor, pattern, texture;
    Aurora::ShaderProgramDX11::Parameter cameraPosition, metallic, roughness, pbrMaps, pbrChannels;
    Aurora::ShaderProgramDX11::Parameter normalMap, metallicMap, roughnessMap;
    Aurora::ShaderProgramDX11::Parameter opacityMap, emissiveMap, aoMap, alphaCutoff;
    Aurora::ShaderProgramDX11::Parameter world, normalTransform;
    Aurora::DirectionalShadowReceiverDX11 shadow;
    bool linearHdr = false;

    bool Create(const std::shared_ptr<const Aurora::ShaderAssetDX11>& asset, const char* pass,
        const Aurora::CVertexFactory& factory, const Aurora::StudioEnvironmentDX11& environment, std::string& error);
    void SetView(const PreviewDrawView& frame, const PreviewShaders& settings);
    bool SupportsRoutedTextures() const { return opacityMap && emissiveMap && alphaCutoff; }
    bool SupportsNormalMaps() const { return normalMap && (SupportsRoutedTextures() || pbrMaps); }
    void SetPbrMaps(const PreviewModel& model, const DrawRange& range, const Material* source,
        Aurora::Texture* baseImage, bool normalMapsEnabled);
    bool SetRoutedTextures(const PreviewRoutedDraw& draw, Aurora::Texture* flatNormal);
    void SetSurface(const Aurora::Vector4f& color, float displayPattern, Aurora::Texture* image);

private:
    template<class T>
    static bool Assign(Aurora::ShaderProgramDX11::Parameters& params,
        const Aurora::ShaderProgramDX11::Parameter& parameter, const T& value)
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
    bool Initialize(PreviewShaders& settings, const PreviewStyle& style, bool interactive,
        const Aurora::CVertexFactory& meshFactory, std::string& error);
    void Shutdown();

    bool SelectMaterialPreset(int preset, const Aurora::CVertexFactory& meshFactory, std::string& error);
    void ResetModelState();
    void ClearDirections();

    PreviewFrameResult RenderFrame(PreviewSession& session, Aurora::Camera& camera, const PreviewRenderRequest& request,
        std::string& errorOut);

    bool HasHdrScene() const { return static_cast<bool>(hdrScene_); }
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
    void DrawWith(PreviewProgram& shader, const Aurora::RenderOperator& op, std::string& errorOut);
    void DrawTriangles(PreviewProgram& shader, const PreviewSession& session, const PreviewModel& model,
        std::size_t first, std::size_t count, std::string& errorOut);
    Aurora::RenderOperator ModelTriangles(const PreviewSession& session, const PreviewModel& model,
        std::size_t first, std::size_t count) const;
    void ExecuteSkinning(PreviewSession& session, const PreviewModel& model, bool interactive, std::string& errorOut);
    Aurora::DirectionalShadowFrameDX11 RenderShadows(const PreviewSession& session, const PreviewModel& model,
        const PreviewDrawView& view, const PreviewShaders& settings, bool routed);
    PreviewProgram& SurfaceProgram(const PreviewStyle& style, bool interactive) const;
    void DrawModel(const PreviewSession& session, const PreviewModel& model, const PreviewDrawView& view,
        PreviewProgram& shader, const PreviewRenderRequest& request, std::string& errorOut);
    bool DrawWithFxaa(const PreviewRenderRequest& request, const std::function<void()>& drawScene);
    void UploadDirections(const PreviewModel& model, std::size_t nodeIndex, const UvSet* set);
    void DrawDirections(const PreviewModel& model, const PreviewDrawView& view, const PreviewRenderRequest& request,
        std::string& errorOut);

    Aurora::ShaderAssetsDX11 assets_;
    Aurora::StudioEnvironmentDX11 environment_;
    Aurora::HdrSceneDX11 hdrScene_;
    Aurora::PostProcess postProcess_;
    Aurora::uint64 fxaaDeviceGeneration_ = 0;
    std::string fxaaError_;
    Aurora::SkinningPassDX11 skinningPass_;
    std::shared_ptr<const Aurora::ShaderAssetDX11> skinningShader_;
    std::string skinningError_;
    Aurora::DirectionalShadowPassDX11 shadowPass_;
    std::shared_ptr<const Aurora::ShaderAssetDX11> shadowCaster_;
    std::shared_ptr<const Aurora::ShaderAssetDX11> maskedShadowCaster_;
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
    int materialPreset_ = 2;
    Aurora::CVertexFactory directionFactory_;
    std::unique_ptr<Aurora::CGPUGeometryBuffer> directionGeometry_;
    std::optional<std::tuple<std::size_t, std::optional<std::size_t>, std::uint64_t>> directionSelection_;
    Aurora::int32 directionCount_ = 0;
    std::string directionError_;
};

HRESULT SavePreviewPng(Aurora::Dx11Frame& image, const std::filesystem::path& output);

} // namespace FbxViewer
