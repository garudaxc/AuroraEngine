#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "Render/RHI/RayTracing.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"

#include <memory>
#include <string>

namespace Aurora
{

class Texture;

void RegisterRtShadowCVars();

struct RtShadowSettings
{
    bool enabled = true;
    float lightAngularRadiusDeg = 1.5f;
    float bias = 0.006f;
    float maxDistance = 80.0f;
    int samplesPerPixel = 4;
    bool denoiseEnabled = true;
    int denoisePasses = 2;
    float depthSigma = 0.015f;
    float normalSigma = 64.0f;

    RtShadowSettings Sanitized() const;
};

struct RtShadowFrame
{
    Texture* shadowTexture = nullptr;
    bool active = false;
    Vector2f invTargetSize{1.0f, 1.0f};

    explicit operator bool() const { return active && shadowTexture != nullptr; }
};

class RtShadowReceiver
{
public:
    void Find(const ShaderProgram& program);
    explicit operator bool() const { return enabled_ && texture_; }
    bool Apply(ShaderProgram::Parameters& view, ShaderProgram::Parameters& material,
        const RtShadowFrame& frame) const;

private:
    ShaderProgram::Parameter enabled_;
    ShaderProgram::Parameter invTargetSize_;
    ShaderProgram::Parameter texture_;
};

class RtShadowPass
{
public:
    static constexpr char TraceShaderId[] = "rt-shadow-trace";
    static constexpr char DenoiseShaderId[] = "rt-shadow-denoise";

    RtShadowPass();
    ~RtShadowPass();

    RtShadowFrame Execute(IShaderAssetLibrary& assets, const RayTracingTLAS& tlas,
        const Texture& depthTarget, const Texture& normalTarget,
        const Matrix4f& invViewProjection, const Vector3f& directionToLight,
        unsigned width, unsigned height, const RtShadowSettings& settings, std::string& error);

    void Reset();

private:
    struct Resources;
    std::unique_ptr<Resources> resources_;
};

} // namespace Aurora
