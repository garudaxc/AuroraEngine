#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/Environment/InfiniteGround.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Render/RHI/Renderer.h"
#include "Scene/CGeometry.h"

#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace Aurora
{
namespace
{

constexpr int GridSubdivisions = 16;
constexpr float GroundHalfExtent = 650.0f;
constexpr float SnapCellSize = 10.0f;
constexpr SamplerDesc GroundSampler{TextureFilter::Linear, TextureAddress::Wrap,
    TextureAddress::Wrap, TextureAddress::Wrap};

} // namespace

struct InfiniteGroundPass::Resources
{
    uint64 deviceGeneration = 0;
    const StudioEnvironment* environment = nullptr;
    CVertexFactory vertexFactory;
    std::unique_ptr<CGPUGeometryBuffer> geometry;
    int32 indexCount = 0;
    std::unique_ptr<Texture> fallbackWhite;

    ShaderProgram program;
    ShaderProgram::Parameters view;
    ShaderProgram::Parameters material;
    ShaderProgram::Parameters object;

    ShaderProgram::Parameter viewProjection;
    ShaderProgram::Parameter lightDirection;
    ShaderProgram::Parameter lightIntensity;
    ShaderProgram::Parameter lightColor;
    ShaderProgram::Parameter cameraPosition;

    ShaderProgram::Parameter world;
    ShaderProgram::Parameter normalTransform;

    ShaderProgram::Parameter primaryColor;
    ShaderProgram::Parameter secondaryColor;
    ShaderProgram::Parameter gridColor;
    ShaderProgram::Parameter gridStrength;
    ShaderProgram::Parameter metallic;
    ShaderProgram::Parameter roughness;
    ShaderProgram::Parameter textureScale;
    ShaderProgram::Parameter textureBlend;
    ShaderProgram::Parameter baseTexture;
    ShaderProgram::Parameter baseSampler;

    DirectionalShadowReceiver shadowReceiver;
    AtmosphereFogReceiver fogReceiver;
    RtaoReceiver rtaoReceiver;
    RtShadowReceiver rtShadowReceiver;
    RenderVisualizationReceiver vizReceiver;
};

InfiniteGroundPass::InfiniteGroundPass() = default;
InfiniteGroundPass::~InfiniteGroundPass() = default;

bool InfiniteGroundPass::Create(IShaderAssetLibrary& assets, const StudioEnvironment& environment,
    std::string& error)
{
    Reset();
    error.clear();

    const uint64 generation = GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0;
    if (!GRenderDevice || generation == 0)
    {
        error = "InfiniteGroundPass requires an active render device.";
        return false;
    }

    auto asset = assets.Load(ShaderId, error);
    if (!asset)
        return false;

    auto next = std::make_unique<Resources>();
    next->deviceGeneration = generation;
    next->vertexFactory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    next->vertexFactory.mStride = sizeof(Vector3f);

    if (!next->program.Create(asset, error))
        return false;
    if (!next->program.Prepare(next->vertexFactory))
    {
        error = "InfiniteGroundPass: incompatible vertex input layout.";
        return false;
    }

    const int vertsPerSide = GridSubdivisions + 1;
    const uint vertexCount = static_cast<uint>(vertsPerSide * vertsPerSide);
    const uint triangleCount = static_cast<uint>(GridSubdivisions * GridSubdivisions * 2);
    CGeometry geom(vertexCount, triangleCount);
    auto* pos = reinterpret_cast<Vector3f*>(geom.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3));
    auto* idx = reinterpret_cast<uint32*>(geom.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT));

    for (int y = 0; y <= GridSubdivisions; ++y)
    {
        const float py = -GroundHalfExtent + (2.0f * GroundHalfExtent) * (static_cast<float>(y) / GridSubdivisions);
        for (int x = 0; x <= GridSubdivisions; ++x)
        {
            const float px = -GroundHalfExtent + (2.0f * GroundHalfExtent) * (static_cast<float>(x) / GridSubdivisions);
            pos[y * vertsPerSide + x] = Vector3f(px, py, 0.0f);
        }
    }

    std::size_t write = 0;
    for (int y = 0; y < GridSubdivisions; ++y)
    {
        for (int x = 0; x < GridSubdivisions; ++x)
        {
            const uint32 v00 = static_cast<uint32>(y * vertsPerSide + x);
            const uint32 v10 = v00 + 1;
            const uint32 v01 = v00 + static_cast<uint32>(vertsPerSide);
            const uint32 v11 = v01 + 1;
            // Counter-clockwise when viewed from +Z (right-handed Z-up)
            idx[write++] = v00;
            idx[write++] = v10;
            idx[write++] = v11;
            idx[write++] = v00;
            idx[write++] = v11;
            idx[write++] = v01;
        }
    }

    next->indexCount = static_cast<int32>(write);
    next->geometry = GRenderDevice->CreateGeometryBuffer(&geom, &next->vertexFactory, GeometryBufferDesc{true, false});
    if (!next->geometry)
    {
        error = "InfiniteGroundPass: failed to create ground geometry buffer.";
        return false;
    }

    Texture::Desc texDesc{};
    texDesc.nWidth = texDesc.nHeight = texDesc.nDepth = texDesc.nMipLevels = 1;
    texDesc.nFormat = Surface::FMT_R8G8B8A8_SRGB;
    constexpr std::array<uint8_t, 4> white{255, 255, 255, 255};
    next->fallbackWhite = GRenderDevice->CreateTexture2D(texDesc, {white.data(), 4, 4});
    if (!next->fallbackWhite)
    {
        error = "InfiniteGroundPass: failed to create fallback texture.";
        return false;
    }

    next->view = next->program.MakeParameters(ShaderScope::View);
    next->material = next->program.MakeParameters(ShaderScope::Material);
    next->object = next->program.MakeParameters(ShaderScope::Draw);
    next->environment = &environment;
    if (!environment.BindLighting(next->program, next->view, next->material, error))
        return false;

    next->viewProjection = next->program.Find(ShaderScope::View, "ViewProjection");
    next->lightDirection = next->program.Find(ShaderScope::View, "LightDirection");
    next->lightIntensity = next->program.Find(ShaderScope::View, "LightIntensity");
    next->lightColor = next->program.Find(ShaderScope::View, "LightColor");
    next->cameraPosition = next->program.Find(ShaderScope::View, "CameraPosition");

    next->world = next->program.Find(ShaderScope::Draw, "World");
    next->normalTransform = next->program.Find(ShaderScope::Draw, "NormalTransform");

    next->primaryColor = next->program.Find(ShaderScope::Material, "GroundPrimaryColor");
    next->secondaryColor = next->program.Find(ShaderScope::Material, "GroundSecondaryColor");
    next->gridColor = next->program.Find(ShaderScope::Material, "GroundGridColor");
    next->gridStrength = next->program.Find(ShaderScope::Material, "GroundGridStrength");
    next->metallic = next->program.Find(ShaderScope::Material, "GroundMetallic");
    next->roughness = next->program.Find(ShaderScope::Material, "GroundRoughness");
    next->textureScale = next->program.Find(ShaderScope::Material, "GroundTextureScale");
    next->textureBlend = next->program.Find(ShaderScope::Material, "GroundTextureBlend");
    next->baseTexture = next->program.FindShaderResource(ShaderValueType::Texture2D, "BaseTexture");
    next->baseSampler = next->program.FindShaderResource(ShaderValueType::Sampler, "BaseSampler");

    next->shadowReceiver.Find(next->program);
    next->fogReceiver.Find(next->program);
    next->rtaoReceiver.Find(next->program);
    next->rtShadowReceiver.Find(next->program);
    next->vizReceiver.Find(next->program);

    if (next->baseSampler)
        next->material.SetSampler(next->baseSampler, &GroundSampler);
    if (next->baseTexture)
        next->material.SetTexture(next->baseTexture, next->fallbackWhite.get());

    resources_ = std::move(next);
    return true;
}

void InfiniteGroundPass::Reset()
{
    resources_.reset();
}

Matrix4f InfiniteGroundPass::ComputeWorldMatrix(const Vector3f& cameraPosition)
{
    const float snapX = std::floor(cameraPosition.x / SnapCellSize) * SnapCellSize;
    const float snapY = std::floor(cameraPosition.y / SnapCellSize) * SnapCellSize;
    return Matrix4f::Translate(Vector3f(snapX, snapY, 0.0f));
}

CGPUGeometryBuffer* InfiniteGroundPass::GeometryBuffer() const
{
    return resources_ ? resources_->geometry.get() : nullptr;
}

int32 InfiniteGroundPass::IndexCount() const
{
    return resources_ ? resources_->indexCount : 0;
}

bool InfiniteGroundPass::Draw(const InfiniteGroundSettings& settings, const Matrix4f& viewProjection,
    const Vector3f& cameraPosition, const Vector3f& lightDirection, const Vector3f& lightColor,
    float lightIntensity, const DirectionalShadowFrame& shadow, const FogSettings& fog, std::string& error)
{
    return Draw(settings, viewProjection, cameraPosition, lightDirection, lightColor, lightIntensity,
        shadow, fog, RtaoFrame{}, RenderVisualizationMode::Lit, error);
}

bool InfiniteGroundPass::Draw(const InfiniteGroundSettings& settings, const Matrix4f& viewProjection,
    const Vector3f& cameraPosition, const Vector3f& lightDirection, const Vector3f& lightColor,
    float lightIntensity, const DirectionalShadowFrame& shadow, const FogSettings& fog,
    const RtaoFrame& rtao, RenderVisualizationMode visualization, std::string& error)
{
    return Draw(settings, viewProjection, cameraPosition, lightDirection, lightColor, lightIntensity,
        shadow, fog, rtao, RtShadowFrame{}, visualization, error);
}

bool InfiniteGroundPass::Draw(const InfiniteGroundSettings& settings, const Matrix4f& viewProjection,
    const Vector3f& cameraPosition, const Vector3f& lightDirection, const Vector3f& lightColor,
    float lightIntensity, const DirectionalShadowFrame& shadow, const FogSettings& fog,
    const RtaoFrame& rtao, const RtShadowFrame& rtShadow, RenderVisualizationMode visualization,
    std::string& error, const ExtractedRenderScene* scene)
{
    GA_PROFILE_SCOPE_CAT("InfiniteGroundPass::Draw", ProfileCategory::Render);
    error.clear();
    if (!resources_ || !GRenderDevice ||
        resources_->deviceGeneration != GRenderDevice->GetDeviceGeneration())
    {
        error = "InfiniteGroundPass is not initialized for the current render device.";
        return false;
    }

    auto& r = *resources_;
    const Matrix4f world = ComputeWorldMatrix(cameraPosition);

    if (!r.environment->BindLighting(r.program, r.view, r.material, error)) return false;
    if (r.viewProjection) r.view.Set(r.viewProjection, viewProjection);
    if (r.lightDirection) r.view.Set(r.lightDirection, lightDirection);
    if (r.lightIntensity) r.view.Set(r.lightIntensity, lightIntensity);
    if (r.lightColor) r.view.Set(r.lightColor, lightColor);
    if (r.cameraPosition) r.view.Set(r.cameraPosition, cameraPosition);
    r.shadowReceiver.Apply(r.view, r.material, shadow);
    if (scene && !scene->lighting.Bind(r.program, r.view, r.material, scene->lightRig))
    {
        error = "Failed to bind ground lighting.";
        return false;
    }
    r.fogReceiver.Apply(r.view, fog);
    r.rtaoReceiver.Apply(r.view, r.material, rtao);
    r.rtShadowReceiver.Apply(r.view, r.material, rtShadow);
    r.vizReceiver.Apply(r.view, visualization);

    if (r.world) r.object.Set(r.world, world);
    if (r.normalTransform) r.object.Set(r.normalTransform, Matrix4f::IDENTITY);

    if (r.primaryColor) r.material.Set(r.primaryColor, settings.primaryColor);
    if (r.secondaryColor) r.material.Set(r.secondaryColor, settings.secondaryColor);
    if (r.gridColor) r.material.Set(r.gridColor, settings.gridColor);
    if (r.gridStrength) r.material.Set(r.gridStrength, settings.gridStrength);
    if (r.metallic) r.material.Set(r.metallic, settings.metallic);
    if (r.roughness) r.material.Set(r.roughness, settings.roughness);
    if (r.textureScale) r.material.Set(r.textureScale, settings.textureScale);
    if (r.textureBlend) r.material.Set(r.textureBlend, settings.proceduralTexture ? settings.textureBlend : 0.0f);
    if (r.baseTexture) r.material.SetTexture(r.baseTexture, settings.proceduralTexture ? settings.proceduralTexture : r.fallbackWhite.get());

    const RenderOperator op(r.geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, r.indexCount, &r.vertexFactory);
    if (!r.program.Draw(op, r.view, r.material, r.object))
    {
        error = "InfiniteGroundPass draw failed.";
        return false;
    }
    return true;
}

bool InfiniteGroundPass::DrawGBuffer(ShaderProgram& gbufferProgram, ShaderProgram::Parameters& viewParams,
    ShaderProgram::Parameters& materialParams, ShaderProgram::Parameters& objectParams,
    const ShaderProgram::Parameter& viewProjParam, const ShaderProgram::Parameter& worldParam,
    const Matrix4f& viewProjection, const Vector3f& cameraPosition) const
{
    if (!resources_ || !GRenderDevice ||
        resources_->deviceGeneration != GRenderDevice->GetDeviceGeneration())
        return false;

    auto& r = *resources_;
    const Matrix4f world = ComputeWorldMatrix(cameraPosition);
    if (viewProjParam) viewParams.Set(viewProjParam, viewProjection);
    if (worldParam) objectParams.Set(worldParam, world);
    const RenderOperator op(r.geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, r.indexCount, &r.vertexFactory);
    return gbufferProgram.Draw(op, viewParams, materialParams, objectParams);
}

} // namespace Aurora
