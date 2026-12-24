#include "DigitalHumanRenderer.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/Renderer.h"

namespace DigitalHuman
{
namespace
{
using namespace Aurora;

constexpr SamplerDesc AnisoWrapSampler{TextureFilter::Linear, TextureAddress::Wrap,
    TextureAddress::Wrap, TextureAddress::Wrap, 8};
constexpr SamplerDesc AnisoClampSampler{TextureFilter::Linear, TextureAddress::Clamp,
    TextureAddress::Clamp, TextureAddress::Clamp, 8};

void BindTex(ShaderProgram::Parameters& params, const ShaderProgram& program, const char* name, Texture* tex)
{
    if (const auto handle = program.FindShaderResource(ShaderValueType::Texture2D, name))
        params.SetTexture(handle, tex);
}

void BindSamp(ShaderProgram::Parameters& params, const ShaderProgram& program, const char* name, const SamplerDesc* desc)
{
    if (const auto handle = program.FindShaderResource(ShaderValueType::Sampler, name))
        params.SetSampler(handle, desc);
}

void SetFloat(ShaderProgram::Parameters& params, const ShaderProgram& program, const char* name, float value)
{
    if (const auto handle = program.Find(ShaderScope::Material, name))
        params.Set(handle, value);
}

void SetVec3(ShaderProgram::Parameters& params, const ShaderProgram& program, const char* name, const Vector3f& value)
{
    if (const auto handle = program.Find(ShaderScope::Material, name))
        params.Set(handle, value);
}

} // namespace

DigitalHumanRenderer::DigitalHumanRenderer()
    : shadowPass_(2048u)
{
}

DigitalHumanRenderer::~DigitalHumanRenderer() = default;

bool DigitalHumanRenderer::PassShader::Load(IShaderAssetLibrary& assets, const char* id, std::string& error)
{
    auto asset = assets.Load(id, error);
    if (!asset)
    {
        if (error.empty())
            error = std::string("Missing shader asset: ") + id;
        return false;
    }
    if (!program.Create(asset, error))
        return false;

    view = program.MakeParameters(ShaderScope::View);
    material = program.MakeParameters(ShaderScope::Material);
    object = program.MakeParameters(ShaderScope::Draw);
    shadow.Find(program);

    viewProj = program.Find(ShaderScope::View, "ViewProjection");
    lightDir = program.Find(ShaderScope::View, "LightDirection");
    lightIntensity = program.Find(ShaderScope::View, "LightIntensity");
    lightColor = program.Find(ShaderScope::View, "LightColor");
    camPos = program.Find(ShaderScope::View, "CameraPosition");
    world = program.Find(ShaderScope::Draw, "World");
    normalTransform = program.Find(ShaderScope::Draw, "NormalTransform");
    return true;
}

void DigitalHumanRenderer::PassShader::BindCommonView(const Matrix4f& vp, const Vector3f& cam,
    const AnalyticLight& keyLight, const LightRig& rig, const Matrix4f& worldMat, const Matrix4f& normalMat)
{
    if (viewProj) view.Set(viewProj, vp);
    if (lightDir) view.Set(lightDir, keyLight.directionToLight);
    if (lightIntensity) view.Set(lightIntensity, keyLight.intensity);
    if (lightColor) view.Set(lightColor, keyLight.color);
    if (camPos) view.Set(camPos, cam);
    if (world) object.Set(world, worldMat);
    if (normalTransform) object.Set(normalTransform, normalMat);
    rig.Bind(program, view);
}

bool DigitalHumanRenderer::Initialize(std::shared_ptr<IShaderAssetLibrary> assets,
    const std::filesystem::path& hdrPath, std::string& error)
{
    error.clear();
    Reset();
    assets_ = std::move(assets);
    if (!assets_)
    {
        error = "Shader asset library is null.";
        return false;
    }

    if (!skinSssLut_.Create(error))
        return false;

    currentHdrPath_ = hdrPath;
    if (!RebuildEnvironment(hdrPath.empty() ? SceneEnvironmentMode::Studio : SceneEnvironmentMode::Hdri, hdrPath, error))
        return false;

    shadowCasterShader_ = assets_->Load(DirectionalShadowPass::CasterShaderId, error);
    if (!shadowCasterShader_)
        return false;
    std::string instShadowErr;
    instancedShadowCasterShader_ = assets_->Load(DirectionalShadowPass::InstancedCasterShaderId, instShadowErr);

    if (!skinShader_.Load(*assets_, "digital-human-skin", error) ||
        !teethShader_.Load(*assets_, "digital-human-teeth", error) ||
        !eyeInnerShader_.Load(*assets_, "digital-human-eye-inner", error) ||
        !eyeCorneaShader_.Load(*assets_, "digital-human-eye-cornea", error) ||
        !eyeWetnessShader_.Load(*assets_, "digital-human-eye-wetness", error) ||
        !hairCoreShader_.Load(*assets_, "digital-human-hair-core", error) ||
        !hairFringeShader_.Load(*assets_, "digital-human-hair-fringe", error))
        return false;

    std::string dynErr;
    if (!dynamicRenderer_.Initialize(*assets_, dynErr) && GLog)
        GLog->Warning("DigitalHuman SceneDynamicRenderer unavailable: %s", dynErr.c_str());

    std::string postErr;
    if (!postProcess_.Create(*assets_, postErr) && GLog)
        GLog->Warning("DigitalHuman FXAA unavailable: %s", postErr.c_str());

    return true;
}

void DigitalHumanRenderer::Reset()
{
    skinShader_.Reset();
    teethShader_.Reset();
    eyeInnerShader_.Reset();
    eyeCorneaShader_.Reset();
    eyeWetnessShader_.Reset();
    hairCoreShader_.Reset();
    hairFringeShader_.Reset();
    dynamicRenderer_.Reset();
    postProcess_.Reset();
    hdrScene_.Reset();
    shadowPass_.Reset();
    skinSssLut_.Reset();
    environment_.Reset();
    shadowCasterShader_.reset();
    instancedShadowCasterShader_.reset();
    assets_.reset();
}

bool DigitalHumanRenderer::RebuildEnvironment(SceneEnvironmentMode mode,
    const std::filesystem::path& hdrPath, std::string& error)
{
    error.clear();
    bool ok = false;
    if (mode == SceneEnvironmentMode::Hdri && !hdrPath.empty() && std::filesystem::exists(hdrPath))
    {
        ok = environment_.CreateFromHdr(hdrPath, error);
        if (!ok && GLog)
            GLog->Warning("HDRI load failed (%s); falling back to procedural studio.", error.c_str());
    }
    if (!ok)
    {
        const auto preset = (mode == SceneEnvironmentMode::OutdoorDay)
            ? EnvironmentPreset::OutdoorDay
            : EnvironmentPreset::Studio;
        if (!environment_.Create(preset, error))
            return false;
    }
    hdrScene_.Reset();
    if (!hdrScene_.Create(*assets_, environment_.Radiance(), error))
        return false;
    currentEnvMode_ = mode;
    currentHdrPath_ = hdrPath;
    return true;
}

bool DigitalHumanRenderer::RenderFrame(unsigned width, unsigned height,
    const DigitalHumanModel& model,
    const DigitalHumanMaterialComponent& matParams,
    ExtractedRenderScene& extracted,
    std::string& error)
{
    GA_PROFILE_SCOPE_CAT("DigitalHumanRenderer::RenderFrame", ProfileCategory::Render);
    error.clear();
    if (!GRenderDevice || !model.IsLoaded() || width == 0 || height == 0 || !extracted.hasCamera)
        return true;

    if (extracted.environment)
    {
        const std::filesystem::path desiredHdr = extracted.environment->hdrPath_.empty()
            ? currentHdrPath_
            : std::filesystem::u8path(extracted.environment->hdrPath_);
        const bool dirty = extracted.mutableEnvironment && extracted.mutableEnvironment->ConsumeEnvironmentDirty();
        if (dirty || extracted.environment->mode_ != currentEnvMode_ || desiredHdr != currentHdrPath_)
        {
            if (!RebuildEnvironment(extracted.environment->mode_, desiredHdr, error))
                return false;
        }
    }

    if (dynamicRenderer_.IsInitialized())
    {
        std::string dynErr;
        dynamicRenderer_.Prepare(extracted, dynErr);
    }

    const LightRig& rig = extracted.lightRig;
    const AnalyticLight& key = extracted.hasPrimaryLight ? extracted.primaryLight : AnalyticLight{};
    const PostProcessComponent defaultPp;
    const PostProcessComponent& pp = extracted.postProcess ? *extracted.postProcess : defaultPp;
    const bool shadowsEnabled = pp.shadowMode_ != SceneShadowMode::Off && extracted.primaryLightCastsShadow;

    const Matrix4f subjectWorld = matParams.Owner() ? matParams.Owner()->WorldMatrix() : Matrix4f::IDENTITY;
    Matrix4f subjectNormal = Matrix4f::IDENTITY;
    {
        Matrix4f invWorld = Matrix4f::ZERO;
        MatrixInverse(invWorld, subjectWorld);
        bool isZero = true;
        for (int i = 0; i < 16; ++i)
        {
            if (invWorld.m[i] != 0.0f)
            {
                isZero = false;
                break;
            }
        }
        if (!isZero)
        {
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    subjectNormal.m[r * 4 + c] = invWorld.m[c * 4 + r];
        }
    }

    // 1. Tight-fitted 2048x2048 portrait shadow map (+ dynamic casters).
    DirectionalShadowFrame shadowFrame{};
    if (shadowsEnabled && shadowCasterShader_)
    {
        std::vector<ShadowCasterDraw> casters = model.BuildShadowCasters();
        for (auto& c : casters)
            c.world = subjectWorld;
        if (dynamicRenderer_.IsInitialized())
        {
            const auto dynCasters = dynamicRenderer_.CollectShadowCasters(extracted);
            casters.insert(casters.end(), dynCasters.begin(), dynCasters.end());
        }
        if (!casters.empty())
        {
            AABB bounds;
            std::vector<Vector3f> corners;
            model.Bounds().GetVertexPos(corners);
            for (const auto& p : corners)
                bounds.Merge(p * subjectWorld);
            bounds.Merge(extracted.sceneBounds);
            std::string shErr;
            shadowFrame = shadowPass_.Render(shadowCasterShader_, bounds,
                key.directionToLight, casters.data(), casters.size(), shErr, extracted.shadowTexelSnapping,
                instancedShadowCasterShader_);
            if (!shErr.empty() && GLog)
                GLog->Warning("Portrait shadow pass: %s", shErr.c_str());
        }
    }

    const Matrix4f& vp = extracted.camera.viewProj;
    const Matrix4f& clipToSky = extracted.camera.clipToSky;
    const Vector3f& eye = extracted.camera.eye;
    const float debugModeVal = static_cast<float>(matParams.debugView_);

    auto drawSceneContents = [&]() {
        // ---- Opaque Sub-Stage ----
        GRenderDevice->SetBlendState(BlendDesc{});
        GRenderDevice->SetDepthStencilState(DepthStencilDesc{true, true, CompareFunc::Less, false});
        GRenderDevice->SetRasterizerState(RasterizerDesc{true, CullMode::Back, FillMode::Solid});

        auto logDrawFail = [&](const char* pass, const std::string& itemName) {
            if (GLog)
                GLog->Error("DigitalHuman draw failed in %s for '%s'", pass, itemName.c_str());
        };

        // Skin
        if (!model.SkinDraws().empty())
        {
            skinShader_.BindCommonView(vp, eye, key, rig, subjectWorld, subjectNormal);
            std::string bindErr;
            if (!environment_.BindLighting(skinShader_.program, skinShader_.view, skinShader_.material, bindErr) && GLog)
                GLog->Error("Skin BindLighting failed: %s", bindErr.c_str());
            skinShader_.shadow.Apply(skinShader_.view, skinShader_.material, shadowFrame);
            BindTex(skinShader_.material, skinShader_.program, "SkinSssLut", skinSssLut_.Lut());
            BindSamp(skinShader_.material, skinShader_.program, "BaseSampler", &AnisoWrapSampler);
            for (const auto& item : model.SkinDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                const auto& p = mat.params;
                BindTex(skinShader_.material, skinShader_.program, "BaseTexture", mat.base);
                BindTex(skinShader_.material, skinShader_.program, "NormalMap", mat.normal);
                BindTex(skinShader_.material, skinShader_.program, "RoughnessMap", mat.roughness);
                BindTex(skinShader_.material, skinShader_.program, "AmbientOcclusionMap", mat.ao);
                BindTex(skinShader_.material, skinShader_.program, "DetailNormalMap", mat.detailNormal);
                BindTex(skinShader_.material, skinShader_.program, "ThicknessMap", mat.thickness);
                BindTex(skinShader_.material, skinShader_.program, "CavityMap", mat.cavity);
                SetFloat(skinShader_.material, skinShader_.program, "SssStrength", p.sssStrength * matParams.sssStrength_);
                SetFloat(skinShader_.material, skinShader_.program, "CurvatureScale", p.curvatureScale);
                SetFloat(skinShader_.material, skinShader_.program, "OilLobeWeight", matParams.oilLobeWeight_);
                SetFloat(skinShader_.material, skinShader_.program, "OilRoughnessScale", p.oilRoughnessScale);
                SetFloat(skinShader_.material, skinShader_.program, "TransmissionStrength", matParams.transmissionStrength_);
                SetFloat(skinShader_.material, skinShader_.program, "SheenStrength", matParams.sheenStrength_);
                SetFloat(skinShader_.material, skinShader_.program, "SheenRoughness", p.sheenRoughness);
                SetFloat(skinShader_.material, skinShader_.program, "DetailNormalScale", matParams.detailNormalScale_);
                SetFloat(skinShader_.material, skinShader_.program, "DetailTiling", p.detailTiling);
                SetFloat(skinShader_.material, skinShader_.program, "RoughnessMultiplier", matParams.roughnessMultiplier_);
                SetFloat(skinShader_.material, skinShader_.program, "DebugViewMode", debugModeVal);
                SetVec3(skinShader_.material, skinShader_.program, "BaseTint", Vector3f(1.0f, 1.0f, 1.0f));
                if (!skinShader_.program.Draw(model.MakeDrawOp(item), skinShader_.view, skinShader_.material, skinShader_.object))
                    logDrawFail("skin", item.name);
            }
        }

        // Teeth / Oral
        if (!model.OralDraws().empty())
        {
            teethShader_.BindCommonView(vp, eye, key, rig, subjectWorld, subjectNormal);
            std::string bindErr;
            environment_.BindLighting(teethShader_.program, teethShader_.view, teethShader_.material, bindErr);
            teethShader_.shadow.Apply(teethShader_.view, teethShader_.material, shadowFrame);
            BindSamp(teethShader_.material, teethShader_.program, "BaseSampler", &AnisoClampSampler);
            for (const auto& item : model.OralDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                BindTex(teethShader_.material, teethShader_.program, "BaseTexture", mat.base);
                BindTex(teethShader_.material, teethShader_.program, "AmbientOcclusionMap", mat.ao);
                teethShader_.program.Draw(model.MakeDrawOp(item), teethShader_.view, teethShader_.material, teethShader_.object);
            }
        }

        // Inner Eye
        if (!model.EyeInnerDraws().empty())
        {
            eyeInnerShader_.BindCommonView(vp, eye, key, rig, subjectWorld, subjectNormal);
            std::string bindErr;
            environment_.BindLighting(eyeInnerShader_.program, eyeInnerShader_.view, eyeInnerShader_.material, bindErr);
            eyeInnerShader_.shadow.Apply(eyeInnerShader_.view, eyeInnerShader_.material, shadowFrame);
            BindSamp(eyeInnerShader_.material, eyeInnerShader_.program, "BaseSampler", &AnisoClampSampler);
            for (const auto& item : model.EyeInnerDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                const auto& p = mat.params;
                BindTex(eyeInnerShader_.material, eyeInnerShader_.program, "BaseTexture", mat.base);
                BindTex(eyeInnerShader_.material, eyeInnerShader_.program, "NormalMap", mat.normal);
                BindTex(eyeInnerShader_.material, eyeInnerShader_.program, "IrisHeightMap", mat.irisHeight);
                BindTex(eyeInnerShader_.material, eyeInnerShader_.program, "EyelidAoMap", mat.eyelidAo);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "RefractionDepth", matParams.refractionDepth_);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "PupilScale", matParams.pupilScale_);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "IrisRadius", p.irisRadius);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "CausticsStrength", matParams.causticsStrength_);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "ScleraSssWrap", 0.35f);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "IrisBrightness", p.irisBrightness);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "EyelidShadowStrength", p.eyelidShadowStrength);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "DebugViewMode", debugModeVal);
                eyeInnerShader_.program.Draw(model.MakeDrawOp(item), eyeInnerShader_.view, eyeInnerShader_.material, eyeInnerShader_.object);
            }
        }

        // Dynamic scene primitives / glTF props
        if (dynamicRenderer_.IsInitialized() && !extracted.dynamicModels.empty())
        {
            std::string dynErr;
            dynamicRenderer_.DrawOpaque(extracted, environment_, &shadowFrame,
                extracted.environment ? &extracted.environment->fog_ : nullptr,
                pp.visualizationMode_, dynErr);
        }

        // Hair Core (Pass 1)
        if (!model.HairCoreDraws().empty())
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            hairCoreShader_.BindCommonView(vp, eye, key, rig, subjectWorld, subjectNormal);
            std::string bindErr;
            environment_.BindLighting(hairCoreShader_.program, hairCoreShader_.view, hairCoreShader_.material, bindErr);
            hairCoreShader_.shadow.Apply(hairCoreShader_.view, hairCoreShader_.material, shadowFrame);
            BindSamp(hairCoreShader_.material, hairCoreShader_.program, "BaseSampler", &AnisoClampSampler);
            for (const auto& item : model.HairCoreDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                const auto& p = mat.params;
                BindTex(hairCoreShader_.material, hairCoreShader_.program, "BaseTexture", mat.base);
                BindTex(hairCoreShader_.material, hairCoreShader_.program, "HairData0", mat.hairData0);
                BindTex(hairCoreShader_.material, hairCoreShader_.program, "HairFlowMap", mat.hairFlow);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "AlphaCutoff", matParams.hairAlphaCutoff_);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "ShiftR", p.shiftR);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "ShiftTRT", p.shiftTRT);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "PrimaryPower", p.primaryPower);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "SecondaryPower", p.secondaryPower);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "SpecularStrength", matParams.hairSpecular_);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "TransmissionStrength", matParams.hairTransmission_);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "DebugViewMode", debugModeVal);
                SetVec3(hairCoreShader_.material, hairCoreShader_.program, "HairTint", Vector3f(1.0f, 1.0f, 1.0f));
                hairCoreShader_.program.Draw(model.MakeDrawOp(item), hairCoreShader_.view, hairCoreShader_.material, hairCoreShader_.object);
            }
        }

        // ---- Translucent Sub-Stage ----
        BlendDesc premulBlend{};
        premulBlend.blendEnable = true;
        premulBlend.srcBlend = BlendFactor::One;
        premulBlend.destBlend = BlendFactor::InvSrcAlpha;
        premulBlend.blendOp = BlendOp::Add;
        premulBlend.writeMask = 0x0F;

        GRenderDevice->SetBlendState(premulBlend);
        GRenderDevice->SetDepthStencilState(DepthStencilDesc{true, false, CompareFunc::LessEqual, false});

        // Cornea
        if (!model.EyeCorneaDraws().empty())
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{true, CullMode::Back, FillMode::Solid});
            eyeCorneaShader_.BindCommonView(vp, eye, key, rig, subjectWorld, subjectNormal);
            std::string bindErr;
            environment_.BindLighting(eyeCorneaShader_.program, eyeCorneaShader_.view, eyeCorneaShader_.material, bindErr);
            for (const auto& item : model.EyeCorneaDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                SetFloat(eyeCorneaShader_.material, eyeCorneaShader_.program, "Roughness", mat.params.roughness);
                SetFloat(eyeCorneaShader_.material, eyeCorneaShader_.program, "ReflectionStrength", mat.params.reflectionStrength);
                SetFloat(eyeCorneaShader_.material, eyeCorneaShader_.program, "CatchlightStrength", matParams.corneaCatchlight_);
                eyeCorneaShader_.program.Draw(model.MakeDrawOp(item), eyeCorneaShader_.view, eyeCorneaShader_.material, eyeCorneaShader_.object);
            }
        }

        // Eye tear-line wetness
        if (!model.EyeWetnessDraws().empty())
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            eyeWetnessShader_.BindCommonView(vp, eye, key, rig, subjectWorld, subjectNormal);
            std::string bindErr;
            environment_.BindLighting(eyeWetnessShader_.program, eyeWetnessShader_.view, eyeWetnessShader_.material, bindErr);
            for (const auto& item : model.EyeWetnessDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                SetFloat(eyeWetnessShader_.material, eyeWetnessShader_.program, "Roughness", mat.params.roughness);
                SetFloat(eyeWetnessShader_.material, eyeWetnessShader_.program, "Opacity", mat.params.opacity);
                SetFloat(eyeWetnessShader_.material, eyeWetnessShader_.program, "Intensity", mat.params.intensity);
                eyeWetnessShader_.program.Draw(model.MakeDrawOp(item), eyeWetnessShader_.view, eyeWetnessShader_.material, eyeWetnessShader_.object);
            }
        }

        // Lashes & Brows
        if (!model.LashesDraws().empty() && matParams.debugView_ == DebugViewMode::Lit)
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            hairFringeShader_.BindCommonView(vp, eye, key, rig, subjectWorld, subjectNormal);
            std::string bindErr;
            environment_.BindLighting(hairFringeShader_.program, hairFringeShader_.view, hairFringeShader_.material, bindErr);
            hairFringeShader_.shadow.Apply(hairFringeShader_.view, hairFringeShader_.material, shadowFrame);
            BindSamp(hairFringeShader_.material, hairFringeShader_.program, "BaseSampler", &AnisoClampSampler);
            for (const auto& item : model.LashesDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                BindTex(hairFringeShader_.material, hairFringeShader_.program, "BaseTexture", mat.base);
                BindTex(hairFringeShader_.material, hairFringeShader_.program, "HairData0", mat.hairData0);
                BindTex(hairFringeShader_.material, hairFringeShader_.program, "HairFlowMap", mat.hairFlow);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "AlphaCutoff", 0.99f);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "ShiftR", mat.params.shiftR);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "ShiftTRT", mat.params.shiftTRT);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "PrimaryPower", 48.0f);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "SecondaryPower", 16.0f);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "SpecularStrength", mat.params.specularStrength);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "TransmissionStrength", 0.2f);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "DebugViewMode", debugModeVal);
                SetVec3(hairFringeShader_.material, hairFringeShader_.program, "HairTint", Vector3f(0.45f, 0.35f, 0.30f));
                hairFringeShader_.program.Draw(model.MakeDrawOp(item), hairFringeShader_.view, hairFringeShader_.material, hairFringeShader_.object);
            }
        }

        // Hair Fringe (Pass 2)
        if (!model.HairFringeDraws().empty() && matParams.hairFringeTwoPass_ && matParams.debugView_ == DebugViewMode::Lit)
        {
            hairFringeShader_.BindCommonView(vp, eye, key, rig, subjectWorld, subjectNormal);
            std::string bindErr;
            environment_.BindLighting(hairFringeShader_.program, hairFringeShader_.view, hairFringeShader_.material, bindErr);
            hairFringeShader_.shadow.Apply(hairFringeShader_.view, hairFringeShader_.material, shadowFrame);
            BindSamp(hairFringeShader_.material, hairFringeShader_.program, "BaseSampler", &AnisoClampSampler);
            const CullMode passes[2] = {CullMode::Front, CullMode::Back};
            for (CullMode cull : passes)
            {
                GRenderDevice->SetRasterizerState(RasterizerDesc{true, cull, FillMode::Solid});
                for (const auto& item : model.HairFringeDraws())
                {
                    const auto& mat = model.GetMaterial(item.materialIndex);
                    const auto& p = mat.params;
                    BindTex(hairFringeShader_.material, hairFringeShader_.program, "BaseTexture", mat.base);
                    BindTex(hairFringeShader_.material, hairFringeShader_.program, "HairData0", mat.hairData0);
                    BindTex(hairFringeShader_.material, hairFringeShader_.program, "HairFlowMap", mat.hairFlow);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "AlphaCutoff", matParams.hairAlphaCutoff_);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "ShiftR", p.shiftR);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "ShiftTRT", p.shiftTRT);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "PrimaryPower", p.primaryPower);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "SecondaryPower", p.secondaryPower);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "SpecularStrength", matParams.hairSpecular_);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "TransmissionStrength", matParams.hairTransmission_);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "DebugViewMode", debugModeVal);
                    SetVec3(hairFringeShader_.material, hairFringeShader_.program, "HairTint", Vector3f(1.0f, 1.0f, 1.0f));
                    hairFringeShader_.program.Draw(model.MakeDrawOp(item), hairFringeShader_.view, hairFringeShader_.material, hairFringeShader_.object);
                }
            }
        }

        GRenderDevice->SetBlendState(BlendDesc{});
        GRenderDevice->SetDepthStencilState(DepthStencilDesc{});
        GRenderDevice->SetRasterizerState(RasterizerDesc{});
    };

    const Color clear(extracted.camera.clearColor.x, extracted.camera.clearColor.y,
        extracted.camera.clearColor.z, 1.0f);
    GRenderDevice->SetViewport(0, 0, width, height);
    GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, clear, 1.0f);

    const bool showSky = !extracted.environment || extracted.environment->showSky_;
    const Matrix4f* skyPtr = showSky ? &clipToSky : nullptr;
    if (pp.fxaaEnabled_ && postProcess_)
    {
        const PostProcess::Viewport vpRect{0u, 0u, width, height};
        std::string fxErr;
        const bool ok = postProcess_.TryDrawFxaa(width, height, vpRect, clear, [&]() {
            hdrScene_.Draw(width, height, skyPtr, pp.exposureEv_, pp.bloom_, drawSceneContents, error);
        }, fxErr);
        if (ok)
            return error.empty();
    }

    return hdrScene_.Draw(width, height, skyPtr, pp.exposureEv_, pp.bloom_, drawSceneContents, error);
}

} // namespace DigitalHuman
