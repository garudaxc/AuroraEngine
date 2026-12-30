#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "Render/Environment/AtmosphereFog.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/Diagnostics/RenderVisualization.h"
#include "Render/Lighting/RtaoPass.h"
#include "Render/Lighting/RtShadowPass.h"
#include "Render/Environment/StudioEnvironment.h"
#include "Resource/Texture.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"

#include <memory>
#include <string>

namespace Aurora
{

class CGPUGeometryBuffer;
struct ExtractedRenderScene;

struct InfiniteGroundSettings
{
    Vector4f primaryColor{0.36f, 0.39f, 0.42f, 1.0f};
    Vector4f secondaryColor{0.30f, 0.33f, 0.36f, 1.0f};
    Vector4f gridColor{0.15f, 0.19f, 0.23f, 1.0f};
    float gridStrength = 0.75f;
    float metallic = 0.0f;
    float roughness = 0.85f;
    float textureScale = 0.125f;
    float textureBlend = 0.0f;
    Texture* proceduralTexture = nullptr;
};

class InfiniteGroundPass
{
public:
    static constexpr char ShaderId[] = "infinite-ground";

    InfiniteGroundPass();
    ~InfiniteGroundPass();

    bool Create(IShaderAssetLibrary& assets, const StudioEnvironment& environment, std::string& error);
    void Reset();
    explicit operator bool() const { return resources_ != nullptr; }

    bool Draw(const InfiniteGroundSettings& settings, const Matrix4f& viewProjection,
        const Vector3f& cameraPosition, const Vector3f& lightDirection, const Vector3f& lightColor,
        float lightIntensity, const DirectionalShadowFrame& shadow, const FogSettings& fog,
        std::string& error);
    bool Draw(const InfiniteGroundSettings& settings, const Matrix4f& viewProjection,
        const Vector3f& cameraPosition, const Vector3f& lightDirection, const Vector3f& lightColor,
        float lightIntensity, const DirectionalShadowFrame& shadow, const FogSettings& fog,
        const RtaoFrame& rtao, RenderVisualizationMode visualization, std::string& error);
    bool Draw(const InfiniteGroundSettings& settings, const Matrix4f& viewProjection,
        const Vector3f& cameraPosition, const Vector3f& lightDirection, const Vector3f& lightColor,
        float lightIntensity, const DirectionalShadowFrame& shadow, const FogSettings& fog,
        const RtaoFrame& rtao, const RtShadowFrame& rtShadow, RenderVisualizationMode visualization,
        std::string& error, const ExtractedRenderScene* scene = nullptr);
    bool DrawGBuffer(ShaderProgram& gbufferProgram, ShaderProgram::Parameters& viewParams,
        ShaderProgram::Parameters& materialParams, ShaderProgram::Parameters& objectParams,
        const ShaderProgram::Parameter& viewProjParam, const ShaderProgram::Parameter& worldParam,
        const Matrix4f& viewProjection, const Vector3f& cameraPosition) const;

    CGPUGeometryBuffer* GeometryBuffer() const;
    int32 IndexCount() const;
    static Matrix4f ComputeWorldMatrix(const Vector3f& cameraPosition);

private:
    struct Resources;
    std::unique_ptr<Resources> resources_;
};

} // namespace Aurora
