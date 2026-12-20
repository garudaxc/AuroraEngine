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
    const AnalyticLight& keyLight, const LightRig& rig)
{
    if (viewProj) view.Set(viewProj, vp);
    if (lightDir) view.Set(lightDir, keyLight.directionToLight);
    if (lightIntensity) view.Set(lightIntensity, keyLight.intensity);
    if (lightColor) view.Set(lightColor, keyLight.color);
    if (camPos) view.Set(camPos, cam);
    if (world) object.Set(world, Matrix4f::IDENTITY);
    if (normalTransform) object.Set(normalTransform, Matrix4f::IDENTITY);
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
    if (!RebuildEnvironment(hdrPath.empty() ? EnvironmentMode::Studio : EnvironmentMode::Hdri, hdrPath, error))
        return false;

    shadowCasterShader_ = assets_->Load(DirectionalShadowPass::CasterShaderId, error);
    if (!shadowCasterShader_)
        return false;

    if (!skinShader_.Load(*assets_, "digital-human-skin", error) ||
        !teethShader_.Load(*assets_, "digital-human-teeth", error) ||
        !eyeInnerShader_.Load(*assets_, "digital-human-eye-inner", error) ||
        !eyeCorneaShader_.Load(*assets_, "digital-human-eye-cornea", error) ||
        !eyeWetnessShader_.Load(*assets_, "digital-human-eye-wetness", error) ||
        !hairCoreShader_.Load(*assets_, "digital-human-hair-core", error) ||
        !hairFringeShader_.Load(*assets_, "digital-human-hair-fringe", error))
        return false;

    std::string postErr;
    if (!postProcess_.Create(*assets_, postErr) && GLog)
        GLog->Warning("DigitalHuman FXAA unavailable: %s", postErr.c_str());

    return true;
}

void DigitalHumanRenderer::Reset()
{
    postProcess_.Reset();
    hdrScene_.Reset();
    shadowPass_.Reset();
    skinSssLut_.Reset();
    environment_.Reset();
    shadowCasterShader_.reset();
    assets_.reset();
}

bool DigitalHumanRenderer::RebuildEnvironment(EnvironmentMode mode,
    const std::filesystem::path& hdrPath, std::string& error)
{
    error.clear();
    bool ok = false;
    if (mode == EnvironmentMode::Hdri && !hdrPath.empty() && std::filesystem::exists(hdrPath))
    {
        ok = environment_.CreateFromHdr(hdrPath, error);
        if (!ok && GLog)
            GLog->Warning("HDRI load failed (%s); falling back to procedural studio.", error.c_str());
    }
    if (!ok)
    {
        const auto preset = (mode == EnvironmentMode::Outdoor)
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

bool DigitalHumanRenderer::RenderFrame(unsigned width, unsigned height, const DigitalHumanModel& model,
    const PortraitCamera& camera, const DigitalHumanSettings& settings, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("DigitalHumanRenderer::RenderFrame", ProfileCategory::Render);
    error.clear();
    if (!GRenderDevice || !model.IsLoaded() || width == 0 || height == 0)
        return true;

    if (settings.envMode != currentEnvMode_)
    {
        if (!RebuildEnvironment(settings.envMode, currentHdrPath_, error))
            return false;
    }

    const LightRig rig = LightRig::MakePortraitPreset(settings.lightPreset);
    const AnalyticLight& key = rig.KeyLight();

    // 1. Tight-fitted 2048x2048 portrait shadow map.
    DirectionalShadowFrame shadowFrame{};
    if (settings.shadowsEnabled && shadowCasterShader_)
    {
        const auto casters = model.BuildShadowCasters();
        if (!casters.empty())
        {
            std::string shErr;
            shadowFrame = shadowPass_.Render(shadowCasterShader_, model.Bounds(),
                key.directionToLight, casters.data(), casters.size(), shErr, true);
            if (!shErr.empty() && GLog)
                GLog->Warning("Portrait shadow pass: %s", shErr.c_str());
        }
    }

    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    const Matrix4f view = camera.ViewMatrix();
    const Matrix4f proj = camera.ProjectionMatrix(aspect);
    Matrix4f vp;
    MatrixMultiply(vp, view, proj);
    const Matrix4f clipToSky = camera.ClipToSkyMatrix(aspect);
    const Vector3f eye = camera.EyePosition();
    const float debugModeVal = static_cast<float>(settings.debugView);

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
            skinShader_.BindCommonView(vp, eye, key, rig);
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
                SetFloat(skinShader_.material, skinShader_.program, "SssStrength", p.sssStrength * settings.sssStrength);
                SetFloat(skinShader_.material, skinShader_.program, "CurvatureScale", p.curvatureScale);
                SetFloat(skinShader_.material, skinShader_.program, "OilLobeWeight", settings.oilLobeWeight);
                SetFloat(skinShader_.material, skinShader_.program, "OilRoughnessScale", p.oilRoughnessScale);
                SetFloat(skinShader_.material, skinShader_.program, "TransmissionStrength", settings.transmissionStrength);
                SetFloat(skinShader_.material, skinShader_.program, "SheenStrength", settings.sheenStrength);
                SetFloat(skinShader_.material, skinShader_.program, "SheenRoughness", p.sheenRoughness);
                SetFloat(skinShader_.material, skinShader_.program, "DetailNormalScale", settings.detailNormalScale);
                SetFloat(skinShader_.material, skinShader_.program, "DetailTiling", p.detailTiling);
                SetFloat(skinShader_.material, skinShader_.program, "RoughnessMultiplier", settings.roughnessMultiplier);
                SetFloat(skinShader_.material, skinShader_.program, "DebugViewMode", debugModeVal);
                SetVec3(skinShader_.material, skinShader_.program, "BaseTint", Vector3f(1.0f, 1.0f, 1.0f));
                if (!skinShader_.program.Draw(model.MakeDrawOp(item), skinShader_.view, skinShader_.material, skinShader_.object))
                    logDrawFail("skin", item.name);
            }
        }

        // Teeth / Oral
        if (!model.OralDraws().empty())
        {
            teethShader_.BindCommonView(vp, eye, key, rig);
            environment_.BindLighting(teethShader_.program, teethShader_.view, teethShader_.material, error);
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

        // Inner Eye (Sclera + Parallax Refracted Iris)
        if (!model.EyeInnerDraws().empty())
        {
            eyeInnerShader_.BindCommonView(vp, eye, key, rig);
            environment_.BindLighting(eyeInnerShader_.program, eyeInnerShader_.view, eyeInnerShader_.material, error);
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
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "RefractionDepth", settings.refractionDepth);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "PupilScale", settings.pupilScale);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "IrisRadius", p.irisRadius);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "CausticsStrength", settings.causticsStrength);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "ScleraSssWrap", 0.35f);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "IrisBrightness", p.irisBrightness);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "EyelidShadowStrength", p.eyelidShadowStrength);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "DebugViewMode", debugModeVal);
                eyeInnerShader_.program.Draw(model.MakeDrawOp(item), eyeInnerShader_.view, eyeInnerShader_.material, eyeInnerShader_.object);
            }
        }

        // Hair Core (Pass 1: alpha-test opaque depth write)
        if (!model.HairCoreDraws().empty())
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            hairCoreShader_.BindCommonView(vp, eye, key, rig);
            environment_.BindLighting(hairCoreShader_.program, hairCoreShader_.view, hairCoreShader_.material, error);
            hairCoreShader_.shadow.Apply(hairCoreShader_.view, hairCoreShader_.material, shadowFrame);
            BindSamp(hairCoreShader_.material, hairCoreShader_.program, "BaseSampler", &AnisoClampSampler);
            for (const auto& item : model.HairCoreDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                const auto& p = mat.params;
                BindTex(hairCoreShader_.material, hairCoreShader_.program, "BaseTexture", mat.base);
                BindTex(hairCoreShader_.material, hairCoreShader_.program, "HairData0", mat.hairData0);
                BindTex(hairCoreShader_.material, hairCoreShader_.program, "HairFlowMap", mat.hairFlow);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "AlphaCutoff", settings.hairAlphaCutoff);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "ShiftR", p.shiftR);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "ShiftTRT", p.shiftTRT);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "PrimaryPower", p.primaryPower);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "SecondaryPower", p.secondaryPower);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "SpecularStrength", settings.hairSpecular);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "TransmissionStrength", settings.hairTransmission);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "DebugViewMode", debugModeVal);
                SetVec3(hairCoreShader_.material, hairCoreShader_.program, "HairTint", Vector3f(1.0f, 1.0f, 1.0f));
                hairCoreShader_.program.Draw(model.MakeDrawOp(item), hairCoreShader_.view, hairCoreShader_.material, hairCoreShader_.object);
            }
        }

        // ---- Translucent Sub-Stage (Premultiplied Alpha, DepthWrite OFF) ----
        BlendDesc premulBlend{};
        premulBlend.blendEnable = true;
        premulBlend.srcBlend = BlendFactor::One;
        premulBlend.destBlend = BlendFactor::InvSrcAlpha;
        premulBlend.blendOp = BlendOp::Add;
        premulBlend.writeMask = 0x0F;

        GRenderDevice->SetBlendState(premulBlend);
        GRenderDevice->SetDepthStencilState(DepthStencilDesc{true, false, CompareFunc::LessEqual, false});

        // Cornea clearcoat dome
        if (!model.EyeCorneaDraws().empty())
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{true, CullMode::Back, FillMode::Solid});
            eyeCorneaShader_.BindCommonView(vp, eye, key, rig);
            environment_.BindLighting(eyeCorneaShader_.program, eyeCorneaShader_.view, eyeCorneaShader_.material, error);
            for (const auto& item : model.EyeCorneaDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                SetFloat(eyeCorneaShader_.material, eyeCorneaShader_.program, "Roughness", mat.params.roughness);
                SetFloat(eyeCorneaShader_.material, eyeCorneaShader_.program, "ReflectionStrength", mat.params.reflectionStrength);
                SetFloat(eyeCorneaShader_.material, eyeCorneaShader_.program, "CatchlightStrength", settings.corneaCatchlight);
                eyeCorneaShader_.program.Draw(model.MakeDrawOp(item), eyeCorneaShader_.view, eyeCorneaShader_.material, eyeCorneaShader_.object);
            }
        }

        // Eye tear-line wetness
        if (!model.EyeWetnessDraws().empty())
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            eyeWetnessShader_.BindCommonView(vp, eye, key, rig);
            environment_.BindLighting(eyeWetnessShader_.program, eyeWetnessShader_.view, eyeWetnessShader_.material, error);
            for (const auto& item : model.EyeWetnessDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                SetFloat(eyeWetnessShader_.material, eyeWetnessShader_.program, "Roughness", mat.params.roughness);
                SetFloat(eyeWetnessShader_.material, eyeWetnessShader_.program, "Opacity", mat.params.opacity);
                SetFloat(eyeWetnessShader_.material, eyeWetnessShader_.program, "Intensity", mat.params.intensity);
                eyeWetnessShader_.program.Draw(model.MakeDrawOp(item), eyeWetnessShader_.view, eyeWetnessShader_.material, eyeWetnessShader_.object);
            }
        }

        // Lashes & Brows (alpha blend)
        if (!model.LashesDraws().empty() && settings.debugView == DebugViewMode::Lit)
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            hairFringeShader_.BindCommonView(vp, eye, key, rig);
            environment_.BindLighting(hairFringeShader_.program, hairFringeShader_.view, hairFringeShader_.material, error);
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

        // Hair Fringe (Pass 2: back faces first, then front faces)
        if (!model.HairFringeDraws().empty() && settings.hairFringeTwoPass && settings.debugView == DebugViewMode::Lit)
        {
            hairFringeShader_.BindCommonView(vp, eye, key, rig);
            environment_.BindLighting(hairFringeShader_.program, hairFringeShader_.view, hairFringeShader_.material, error);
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
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "AlphaCutoff", settings.hairAlphaCutoff);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "ShiftR", p.shiftR);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "ShiftTRT", p.shiftTRT);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "PrimaryPower", p.primaryPower);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "SecondaryPower", p.secondaryPower);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "SpecularStrength", settings.hairSpecular);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "TransmissionStrength", settings.hairTransmission);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "DebugViewMode", debugModeVal);
                    SetVec3(hairFringeShader_.material, hairFringeShader_.program, "HairTint", Vector3f(1.0f, 1.0f, 1.0f));
                    hairFringeShader_.program.Draw(model.MakeDrawOp(item), hairFringeShader_.view, hairFringeShader_.material, hairFringeShader_.object);
                }
            }
        }

        // Restore default opaque states.
        GRenderDevice->SetBlendState(BlendDesc{});
        GRenderDevice->SetDepthStencilState(DepthStencilDesc{});
        GRenderDevice->SetRasterizerState(RasterizerDesc{});
    };

    GRenderDevice->SetViewport(0, 0, width, height);
    GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
        Color(0.03f, 0.03f, 0.04f, 1.0f), 1.0f);

    BloomSettings bloom = settings.bloom;
    bloom.enabled = settings.bloomEnabled;
    if (settings.fxaaEnabled && postProcess_)
    {
        const PostProcess::Viewport vpRect{0u, 0u, width, height};
        std::string fxErr;
        const bool ok = postProcess_.TryDrawFxaa(width, height, vpRect, Color(0.03f, 0.03f, 0.04f, 1.0f), [&]() {
            hdrScene_.Draw(width, height, &clipToSky, settings.exposureEv, bloom, drawSceneContents, error);
        }, fxErr);
        if (ok)
            return error.empty();
    }

    return hdrScene_.Draw(width, height, &clipToSky, settings.exposureEv, bloom, drawSceneContents, error);
}

} // namespace DigitalHuman
