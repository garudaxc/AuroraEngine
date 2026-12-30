#include "Core/stdheader.h"
#include "Render/Characters/SceneSkinnedPass.h"
#include "Core/Log.h"
#include "Render/Environment/StudioEnvironment.h"

namespace Aurora
{
bool SceneSkinnedPass::Create(IShaderAssetLibrary& assets, SkinnedModel& model, StudioEnvironment& environment,
    InfiniteGroundPass& ground, std::string& error)
{
    assets_ = &assets;
    ground_ = &ground;
    environment_ = &environment;
    geometry_ = model.GeometryBuffer();
    skinningShader_ = assets.Load(SkinningPass::ShaderId, error);
    if (!skinningShader_) return false;
    pbrShader_ = assets.Load("forward-pbr", error);
    if (!pbrShader_) return false;
    auto prog = std::make_unique<ShaderProgram>();
    if (!prog->Create(pbrShader_, error))
        return false;

    if (!prog->Prepare(model.VertexFactory()))
    {
        error = "Character forward-pbr shader layout mismatch.";
        return false;
    }

    charView_ = prog->MakeParameters(ShaderScope::View);
    charMaterial_ = prog->MakeParameters(ShaderScope::Material);
    charObject_ = prog->MakeParameters(ShaderScope::Draw);
    if (!environment.BindLighting(*prog, charView_, charMaterial_, error))
        return false;

    pViewProj_ = prog->Find(ShaderScope::View, "ViewProjection");
    pLightDir_ = prog->Find(ShaderScope::View, "LightDirection");
    pLightInt_ = prog->Find(ShaderScope::View, "LightIntensity");
    pLightCol_ = prog->Find(ShaderScope::View, "LightColor");
    pCamPos_ = prog->Find(ShaderScope::View, "CameraPosition");
    pWorld_ = prog->Find(ShaderScope::Draw, "World");
    pNormal_ = prog->Find(ShaderScope::Draw, "NormalTransform");
    pbrHandles_.Find(*prog);
    charShadow_.Find(*prog);
    charFog_.Find(*prog);
    charRtao_.Find(*prog);
    charRtShadow_.Find(*prog);
    charViz_.Find(*prog);

    pbrProgram_ = std::move(prog);
    if (GRenderDevice->SupportsRayTracing() && ground)
        TryInitRayTracing(model);
    return true;
}

void SceneSkinnedPass::TryInitRayTracing(SkinnedModel& model)
{
    std::string error;
    auto gbufAsset = assets_->Load(RtaoPass::GBufferShaderId, error);
    auto groundGbufAsset = assets_->Load(RtaoPass::GroundGBufferShaderId, error);
    if (!gbufAsset || !groundGbufAsset)
    {
        rtError_ = error.empty() ? "RTAO G-Buffer shaders missing." : error;
        if (GLog)
            GLog->Warning("RTAO disabled: %s", rtError_.c_str());
        return;
    }

    auto gbufProg = std::make_unique<ShaderProgram>();
    if (!gbufProg->Create(gbufAsset, error) || !gbufProg->Prepare(model.VertexFactory()))
    {
        rtError_ = error.empty() ? "Failed to create rtao-gbuffer program." : error;
        if (GLog)
            GLog->Warning("RTAO disabled: %s", rtError_.c_str());
        return;
    }
    gbufView_ = gbufProg->MakeParameters(ShaderScope::View);
    gbufMaterial_ = gbufProg->MakeParameters(ShaderScope::Material);
    gbufObject_ = gbufProg->MakeParameters(ShaderScope::Draw);
    gbufViewProj_ = gbufProg->Find(ShaderScope::View, "ViewProjection");
    gbufWorld_ = gbufProg->Find(ShaderScope::Draw, "World");
    gbufNormal_ = gbufProg->Find(ShaderScope::Draw, "NormalTransform");
    gbufHandles_.Find(*gbufProg);

    auto groundGbufProg = std::make_unique<ShaderProgram>();
    CVertexFactory groundVf;
    groundVf.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    groundVf.mStride = sizeof(Vector3f);
    if (!groundGbufProg->Create(groundGbufAsset, error) || !groundGbufProg->Prepare(groundVf))
    {
        rtError_ = error.empty() ? "Failed to create rtao-gbuffer-ground program." : error;
        if (GLog)
            GLog->Warning("RTAO disabled: %s", rtError_.c_str());
        return;
    }
    groundGbufView_ = groundGbufProg->MakeParameters(ShaderScope::View);
    groundGbufMaterial_ = groundGbufProg->MakeParameters(ShaderScope::Material);
    groundGbufObject_ = groundGbufProg->MakeParameters(ShaderScope::Draw);
    groundGbufViewProj_ = groundGbufProg->Find(ShaderScope::View, "ViewProjection");
    groundGbufWorld_ = groundGbufProg->Find(ShaderScope::Draw, "World");

    RayTracingGeometryDesc charDesc{};
    charDesc.geometry = model.GeometryBuffer();
    charDesc.vertexStride = model.VertexFactory().GetStride();
    charDesc.positionOffset = 0;
    charDesc.vertexCount = model.VertexCount();
    charDesc.firstIndex = 0;
    charDesc.indexCount = model.TotalIndexCount();
    charDesc.opaque = true;
    charDesc.allowUpdate = true;
    charBlas_ = GRenderDevice->CreateRayTracingBLAS(charDesc);

    const auto* groundGeom = ground_->GeometryBuffer();
    RayTracingGeometryDesc groundDesc{};
    groundDesc.geometry = groundGeom;
    groundDesc.vertexStride = sizeof(Vector3f);
    groundDesc.positionOffset = 0;
    groundDesc.vertexCount = groundGeom ? groundGeom->GetVertexCount() : 0;
    groundDesc.firstIndex = 0;
    groundDesc.indexCount = static_cast<uint32>(ground_->IndexCount());
    groundDesc.opaque = true;
    groundDesc.allowUpdate = false;
    groundBlas_ = GRenderDevice->CreateRayTracingBLAS(groundDesc);

    sceneTlas_ = GRenderDevice->CreateRayTracingTLAS(2);
    if (!charBlas_ || !groundBlas_ || !sceneTlas_)
    {
        charBlas_.reset();
        groundBlas_.reset();
        sceneTlas_.reset();
        rtError_ = "Failed to build Vulkan ray tracing acceleration structures.";
        if (GLog)
            GLog->Warning("RTAO disabled: %s", rtError_.c_str());
        return;
    }

    gbufferProgram_ = std::move(gbufProg);
    groundGBufferProgram_ = std::move(groundGbufProg);
    rtError_.clear();
}

bool SceneSkinnedPass::Prepare(const SceneSkin& skin, std::string& error)
{
    return skin.model.UpdateSkinning(skinningPass_, skinningShader_, skin.joints, error);
}

void SceneSkinnedPass::Trace(const SceneSkin& skin, const ExtractedRenderScene& extracted,
    const PostProcessComponent& pp, unsigned width, unsigned height,
    RtaoFrame& rtaoFrame, RtShadowFrame& rtShadowFrame, FrameResult& result)
{
    const bool wantRtao = pp.rtao_.enabled;
    const bool wantRtShadow = pp.shadowMode_ == SceneShadowMode::RayTraced && extracted.primaryLightCastsShadow;
    if (!wantRtao && !wantRtShadow) return;
    if (!RayTracingReady())
    {
        const std::string reason = rtError_.empty() ? "ray_tracing_unavailable" : rtError_;
        if (wantRtao) result.aoFallback = reason;
        if (wantRtShadow) result.shadowFallback = reason;
        return;
    }
    auto& device = *GRenderDevice;
    const auto& eye = extracted.camera.eye;
    const auto& viewProj = extracted.camera.viewProj;
    const auto& sun = extracted.primaryLight;
    Matrix4f invViewProj;
    MatrixInverse(invViewProj, viewProj);
    std::string rtErr;
    RayTracingGeometryDesc charRefit{};
    charRefit.geometry = skin.model.GeometryBuffer();
    charRefit.vertexStride = skin.model.VertexFactory().GetStride();
    charRefit.positionOffset = 0;
    charRefit.vertexCount = skin.model.VertexCount();
    charRefit.firstIndex = 0;
    charRefit.indexCount = skin.model.TotalIndexCount();
    charRefit.opaque = true;
    charRefit.allowUpdate = true;

    const Matrix4f groundWorld = InfiniteGroundPass::ComputeWorldMatrix(eye);
    const std::array<RayTracingInstanceDesc, 2> instances{{
        {charBlas_.get(), skin.world, 0u, 0xFFu, true},
        {groundBlas_.get(), groundWorld, 1u, 0xFFu, true},
    }};

    if (device.UpdateRayTracingBLAS(*charBlas_, charRefit, true) &&
        device.UpdateRayTracingTLAS(*sceneTlas_, instances.data(),
            static_cast<uint32>(instances.size()), true) &&
        rtaoPass_.BeginGBufferPass(width, height, rtErr))
    {
        device.SetRasterizerState(RasterizerDesc{true, CullMode::Back, FillMode::Solid});
        const bool gbufGroundOk = ground_->DrawGBuffer(*groundGBufferProgram_,
                groundGbufView_, groundGbufMaterial_, groundGbufObject_,
                groundGbufViewProj_, groundGbufWorld_, viewProj, eye);
        if (gbufViewProj_)
            gbufView_.Set(gbufViewProj_, viewProj);
        const bool gbufCharOk = skin.model.DrawGBuffer(*gbufferProgram_,
            gbufView_, gbufMaterial_, gbufObject_,
            gbufHandles_, gbufWorld_, gbufNormal_, skin.world);
        rtaoPass_.EndGBufferPass();

        if (gbufGroundOk && gbufCharOk)
        {
            if (wantRtao)
            {
                std::string rtaoErr;
                rtaoFrame = rtaoPass_.Execute(*assets_, *sceneTlas_, invViewProj,
                    width, height, pp.rtao_, rtaoErr);
                if (!rtaoFrame) result.aoFallback = rtaoErr;
            }

            if (wantRtShadow && rtaoPass_.DepthTarget() && rtaoPass_.NormalTarget())
            {
                std::string rtShadowErr;
                rtShadowFrame = rtShadowPass_.Execute(*assets_, *sceneTlas_,
                    *rtaoPass_.DepthTarget(), *rtaoPass_.NormalTarget(),
                    invViewProj, sun.directionToLight, width, height, pp.rtShadow_, rtShadowErr);
                if (!rtShadowFrame) result.shadowFallback = rtShadowErr;
            }
        }
    }
    result.rtao = static_cast<bool>(rtaoFrame);
    result.rtShadow = static_cast<bool>(rtShadowFrame);
    if (rtErr.empty()) rtErr = "ray_tracing_dispatch_failed";
    if (wantRtao && !result.rtao && result.aoFallback.empty()) result.aoFallback = rtErr;
    if (wantRtShadow && !result.rtShadow && result.shadowFallback.empty()) result.shadowFallback = rtErr;
}

bool SceneSkinnedPass::Draw(const SceneSkin& skin, const ModelComponent& model, const ExtractedRenderScene& extracted,
    const DirectionalShadowFrame& shadowFrame, const RtaoFrame& rtaoFrame, const RtShadowFrame& rtShadowFrame,
    RenderVisualizationMode vizMode, std::string& error)
{
    if (!environment_->BindLighting(*pbrProgram_, charView_, charMaterial_, error)) return false;
    const auto& viewProj = extracted.camera.viewProj;
    const auto& eye = extracted.camera.eye;
    const auto& sun = extracted.primaryLight;
    const auto fog = extracted.environment ? extracted.environment->fog_ : FogSettings{};
    if (pViewProj_) charView_.Set(pViewProj_, viewProj);
    if (pLightDir_) charView_.Set(pLightDir_, sun.directionToLight);
    if (pLightInt_) charView_.Set(pLightInt_, sun.intensity);
    if (pLightCol_) charView_.Set(pLightCol_, sun.color);
    if (pCamPos_) charView_.Set(pCamPos_, eye);
    if (!extracted.lighting.Bind(*pbrProgram_, charView_, charMaterial_, extracted.lightRig,
            model.lightMask_, model.receiveShadow_))
    {
        error = "Failed to bind analytic and clustered lighting.";
        return false;
    }
    charShadow_.Apply(charView_, charMaterial_, shadowFrame);
    charFog_.Apply(charView_, fog);
    charRtao_.Apply(charView_, charMaterial_, rtaoFrame);
    charRtShadow_.Apply(charView_, charMaterial_, rtShadowFrame);
    charViz_.Apply(charView_, vizMode);

    if (skin.model.Draw(*pbrProgram_, charView_, charMaterial_, charObject_, pbrHandles_,
            pWorld_, pNormal_, skin.world))
        return true;
    error = "Skinned PBR draw failed.";
    return false;
}
} // namespace Aurora
