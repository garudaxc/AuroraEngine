#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "Render/RHI/RayTracing.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"

#include <cstdint>
#include <memory>
#include <string>

namespace Aurora
{

class RenderTarget;
class Texture;

void RegisterRtaoCVars();

struct RtaoSettings
{
    bool enabled = true;
    float radius = 0.75f;
    float bias = 0.008f;
    float intensity = 1.0f;
    float power = 1.35f;
    int samplesPerPixel = 4;
    bool denoiseEnabled = true;
    int denoisePasses = 2;
    float depthSigma = 0.02f;
    float normalSigma = 64.0f;

    RtaoSettings Sanitized() const;
};

struct RtaoFrame
{
    Texture* aoTexture = nullptr;
    bool active = false;
    float strength = 1.0f;
    Vector2f invTargetSize{1.0f, 1.0f};

    explicit operator bool() const { return active && aoTexture != nullptr; }
};

class RtaoReceiver
{
public:
    void Find(const ShaderProgram& program);
    explicit operator bool() const { return enabled_ && strength_ && texture_; }
    bool Apply(ShaderProgram::Parameters& view, ShaderProgram::Parameters& material,
        const RtaoFrame& frame) const;

private:
    ShaderProgram::Parameter enabled_;
    ShaderProgram::Parameter strength_;
    ShaderProgram::Parameter invTargetSize_;
    ShaderProgram::Parameter texture_;
};

class RtaoPass
{
public:
    static constexpr char TraceShaderId[] = "rtao-trace";
    static constexpr char DenoiseShaderId[] = "rtao-denoise";
    static constexpr char GBufferShaderId[] = "rtao-gbuffer";
    static constexpr char GroundGBufferShaderId[] = "rtao-gbuffer-ground";

    RtaoPass();
    ~RtaoPass();

    bool BeginGBufferPass(unsigned width, unsigned height, std::string& error);
    void EndGBufferPass();

    RtaoFrame Execute(IShaderAssetLibrary& assets, const RayTracingTLAS& tlas,
        const Matrix4f& invViewProjection, unsigned width, unsigned height,
        const RtaoSettings& settings, std::string& error);

    void Reset();

    RenderTarget* NormalTarget() const;
    RenderTarget* DepthTarget() const;

private:
    struct Resources;
    std::unique_ptr<Resources> resources_;
};

} // namespace Aurora
