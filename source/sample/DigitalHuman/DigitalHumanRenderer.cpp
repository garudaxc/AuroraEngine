#include "DigitalHumanRenderer.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/RHI/Renderer.h"
#include "Shader/ShaderPackPaths.h"
#include "System/Platform.h"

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

DigitalHumanRenderer::DigitalHumanRenderer() = default;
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
    const AnalyticLight& keyLight, const Matrix4f& worldMat, const Matrix4f& normalMat)
{
    if (viewProj) view.Set(viewProj, vp);
    if (lightDir) view.Set(lightDir, keyLight.directionToLight);
    if (lightIntensity) view.Set(lightIntensity, keyLight.intensity);
    if (lightColor) view.Set(lightColor, keyLight.color);
    if (camPos) view.Set(camPos, cam);
    if (world) object.Set(world, worldMat);
    if (normalTransform) object.Set(normalTransform, normalMat);
}

bool DigitalHumanRenderer::Initialize(std::shared_ptr<IShaderAssetLibrary> assets,
    Scene& scene, std::string& error, bool enableHeadRig)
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

    RendererConfig config;
    config.shadowSize = 2048;
    config.terrain = config.ground = config.hiZ = false;
    config.useVisualizationCVar = false;
    config.customEnvironmentForwardPlus = true;
    config.texturePack = FindShaderPack(GetExecutableDirectory(), "texturegen", true);
    config.buildEnvironment = [](StudioEnvironment& env, const ExtractedRenderScene& frame, std::string& err) {
        const auto* e = frame.environment;
        if (e && e->mode_ == SceneEnvironmentMode::Hdri && !e->hdrPath_.empty())
        {
            return env.CreateFromHdr(std::filesystem::u8path(e->hdrPath_), err,
                std::filesystem::u8path(e->diffuseHdrPath_), e->diffuseGain_, e->radianceGain_);
        }
        return env.Create(e && e->mode_ == SceneEnvironmentMode::OutdoorDay ?
            EnvironmentPreset::OutdoorDay : EnvironmentPreset::Studio, err);
    };
    if (!renderer_.Initialize(*assets_, scene, error, config)) return false;

    if (!skinShader_.Load(*assets_, "digital-human-skin", error) ||
        !teethShader_.Load(*assets_, "digital-human-teeth", error) ||
        !eyeInnerShader_.Load(*assets_, "digital-human-eye-inner", error) ||
        !eyeCorneaShader_.Load(*assets_, "digital-human-eye-cornea", error) ||
        !eyeWetnessShader_.Load(*assets_, "digital-human-eye-wetness", error) ||
        !hairCoreShader_.Load(*assets_, "digital-human-hair-core", error) ||
        !hairFringeShader_.Load(*assets_, "digital-human-hair-fringe", error))
        return false;

    if (enableHeadRig)
    {
        auto* mat = scene.FindFirstComponent<DigitalHumanMaterialComponent>();
        if (!mat || !mat->Owner())
        {
            error = "Missing portrait subject for head rig.";
            return false;
        }
        for (auto* child : mat->Owner()->Children())
        {
            auto* suit = child->GetComponent<ModelComponent>();
            if (!suit || child->Name() != "Costume") continue;
            auto rig = std::make_unique<PortraitCostume>();
            rig->shader = assets_->Load(SkinningPass::ShaderId, error);
            if (!rig->shader || !costumeShader_.Load(*assets_, "forward-pbr", error) ||
                !rig->Load(std::filesystem::u8path(suit->assetPath_), error)) return false;
            // Submit through the portrait pass to share the deformed vertex
            // buffer between the colour pass and all studio shadow maps.
            suit->source_ = ModelSource::External;
            const auto* mesh = rig->geometry->GeometryBuffer();
            suit->SetStats(rig->bounds, mesh->GetVertexCount(), mesh->GetIndexCount() / 3,
                rig->subMeshes.size(), rig->materials.size(), true);
            costumeNode_ = child->Id();
            costume_ = std::move(rig);
            break;
        }
    }
    return true;
}

void DigitalHumanRenderer::Reset()
{
    costume_.reset();
    costumeNode_ = InvalidNodeId;
    costumeShader_.Reset();
    headTransform_ = Matrix4f::IDENTITY;
    skinShader_.Reset();
    teethShader_.Reset();
    eyeInnerShader_.Reset();
    eyeCorneaShader_.Reset();
    eyeWetnessShader_.Reset();
    hairCoreShader_.Reset();
    hairFringeShader_.Reset();
    renderer_.Reset();
    skinSssLut_.Reset();
    assets_.reset();
}

bool DigitalHumanRenderer::RenderFrame(Scene& scene, const SceneViewRequest& view,
    const DigitalHumanModel& model, const DigitalHumanMaterialComponent& matParams, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("DigitalHumanRenderer::RenderFrame", ProfileCategory::Render);
    error.clear();
    if (!model.IsLoaded() || !matParams.Owner())
    {
        error = "Portrait geometry or material owner unavailable.";
        return false;
    }
    const auto* node = matParams.Owner();
    const auto* component = node->GetComponent<ModelComponent>();
    const bool visible = component && node->IsActiveInHierarchy() && component->IsEnabled() && component->visible_;
    const Matrix4f subjectWorld = headTransform_ * node->WorldMatrix();
    const auto* costumeNode = costume_ ? scene.FindById(costumeNode_) : nullptr;
    const auto* suit = costumeNode ? costumeNode->GetComponent<ModelComponent>() : nullptr;
    const bool drawSuit = suit && suit->visible_ && suit->IsEnabled() && costumeNode->IsActiveInHierarchy();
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

    SceneDrawSource source;
    source.node.nodeId = node->Id();
    source.node.pathType = "digital_human";
    source.node.ready = true;
    source.node.castsShadow = visible && component->castShadow_;
    source.node.receivesShadow = visible && component->receiveShadow_;
    std::vector<Vector3f> corners;
    model.Bounds().GetVertexPos(corners);
    for (const auto& p : corners) source.node.worldBounds.Merge(p * subjectWorld);
    if (source.node.castsShadow)
    {
        source.casters = model.BuildShadowCasters(matParams.hairAlphaCutoff_);
        for (auto& caster : source.casters)
        {
            caster.world = subjectWorld;
            caster.shadowMask = component->shadowMask_;
        }
    }

    if (drawSuit)
    {
        if (!costume_->Pose(headTransform_, error)) return false;
        const auto& world = costumeNode->WorldMatrix();
        corners.clear();
        costume_->bounds.GetVertexPos(corners);
        for (const auto& p : corners) source.node.worldBounds.Merge(p * world);
        if (suit->castShadow_)
        {
            for (const auto& sub : costume_->subMeshes)
            {
                ShadowCasterDraw caster{costume_->DrawOp(sub), world};
                caster.shadowMask = suit->shadowMask_;
                source.casters.push_back(caster);
            }
        }
    }

    const float debugModeVal = static_cast<float>(matParams.debugView_);
    const auto bind = [&](const SceneDrawContext& context, PassShader& shader, bool costume = false) {
        const auto& frame = context.scene;
        const auto* receiver = costume ? suit : component;
        shader.BindCommonView(frame.camera.viewProj, frame.camera.eye, frame.primaryLight,
            costume ? costumeNode->WorldMatrix() : subjectWorld,
            costume ? costumeNode->WorldNormalMatrix() : subjectNormal);
        if (!frame.lighting.Bind(shader.program, shader.view, shader.material, frame.lightRig,
                receiver->lightMask_, receiver->receiveShadow_))
        {
            context.error = "Could not bind Forward+ resources for portrait shading.";
            return false;
        }
        if (!context.environment.BindLighting(shader.program, shader.view, shader.material, context.error))
            return false;
        if (shader.shadow)
            shader.shadow.Apply(shader.view, shader.material,
                receiver->receiveShadow_ ? context.shadow : DirectionalShadowFrame{});
        return true;
    };
    const auto draw = [&](const SceneDrawContext& context, PassShader& shader, const auto& item) {
        if (shader.program.Draw(model.MakeDrawOp(item), shader.view, shader.material, shader.object))
            return true;
        context.error = "Could not draw portrait submesh " + item.name;
        return false;
    };

    source.beforeDynamic = [&](const SceneDrawContext& context) {
        if (drawSuit)
        {
            auto& shader = costumeShader_;
            if (!bind(context, shader, true)) return false;
            auto& params = shader.material;
            auto& program = shader.program;
            static constexpr SamplerDesc wrap{TextureFilter::Linear, TextureAddress::Wrap,
                TextureAddress::Wrap, TextureAddress::Wrap, 4};
            BindSamp(params, program, "BaseSampler", &wrap);
            SetFloat(params, program, "UseMaterialFactors", 1.0f);
            const auto base = program.Find(ShaderScope::Material, "BaseColorFactor");
            const auto emission = program.Find(ShaderScope::Material, "EmissiveFactor");
            const auto& textures = costume_->textures;
            for (const auto& sub : costume_->subMeshes)
            {
                const auto& m = costume_->materials[sub.materialIndex];
                const auto& b = m.baseColorFactor;
                const auto& e = m.emissiveFactor;
                if (base) params.Set(base, Vector4f(b[0], b[1], b[2], b[3]));
                if (emission) params.Set(emission, Vector4f(e[0], e[1], e[2], 1.0f));
                SetFloat(params, program, "NormalScale", m.normalScale);
                SetFloat(params, program, "OcclusionStrength", m.occlusionStrength);
                SetFloat(params, program, "MetallicFactor", m.metallicFactor);
                SetFloat(params, program, "RoughnessFactor", m.roughnessFactor);
                BindTex(params, program, "BaseTexture", textures[m.baseColorImage].get());
                BindTex(params, program, "NormalMap", textures[m.normalImage].get());
                BindTex(params, program, "OrmMap", textures[m.metallicRoughnessImage].get());
                // Non-emissive materials have a zero multiplier and still require a bound texture.
                BindTex(params, program, "EmissiveMap", textures[m.emissiveImage >= 0 ?
                    m.emissiveImage : m.baseColorImage].get());
                GRenderDevice->SetRasterizerState({true, m.doubleSided ? CullMode::None : CullMode::Back, FillMode::Solid});
                if (!program.Draw(costume_->DrawOp(sub), shader.view, params, shader.object))
                {
                    context.error = "Could not draw portrait costume: " + m.name;
                    return false;
                }
            }
            GRenderDevice->SetRasterizerState({true, CullMode::Back, FillMode::Solid});
        }
        if (!visible) return true;
        // Skin
        if (!model.SkinDraws().empty())
        {
            if (!bind(context, skinShader_)) return false;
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
                SetFloat(skinShader_.material, skinShader_.program, "DiffusionMip", p.diffusionMip);
                SetFloat(skinShader_.material, skinShader_.program, "PackedDetail",
                    p.packedDetail ? 1.0f : 0.0f);
                SetFloat(skinShader_.material, skinShader_.program, "DetailTiling", p.detailTiling);
                SetFloat(skinShader_.material, skinShader_.program, "RoughnessMultiplier", matParams.roughnessMultiplier_);
                SetFloat(skinShader_.material, skinShader_.program, "DebugViewMode", debugModeVal);
                SetVec3(skinShader_.material, skinShader_.program, "BaseTint", Vector3f(1.0f, 1.0f, 1.0f));
                if (!draw(context, skinShader_, item)) return false;
            }
        }

        // Teeth / Oral
        if (!model.OralDraws().empty())
        {
            if (!bind(context, teethShader_)) return false;
            BindSamp(teethShader_.material, teethShader_.program, "BaseSampler", &AnisoClampSampler);
            for (const auto& item : model.OralDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                BindTex(teethShader_.material, teethShader_.program, "BaseTexture", mat.base);
                BindTex(teethShader_.material, teethShader_.program, "AmbientOcclusionMap", mat.ao);
                if (!draw(context, teethShader_, item)) return false;
            }
        }

        // Inner Eye
        if (!model.EyeInnerDraws().empty())
        {
            if (!bind(context, eyeInnerShader_)) return false;
            BindSamp(eyeInnerShader_.material, eyeInnerShader_.program, "BaseSampler", &AnisoClampSampler);
            for (const auto& item : model.EyeInnerDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                const auto& p = mat.params;
                BindTex(eyeInnerShader_.material, eyeInnerShader_.program, "BaseTexture", mat.base);
                BindTex(eyeInnerShader_.material, eyeInnerShader_.program, "NormalMap", mat.normal);
                BindTex(eyeInnerShader_.material, eyeInnerShader_.program, "IrisHeightMap", mat.irisHeight);
                BindTex(eyeInnerShader_.material, eyeInnerShader_.program, "EyelidAoMap", mat.eyelidAo);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "IntegratedCornea",
                    model.EyeCorneaDraws().empty() ? matParams.corneaCatchlight_ : 0.0f);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "EyeRoughness", p.roughness);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "EyeReflection", p.reflectionStrength);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "RefractionDepth", matParams.refractionDepth_);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "PupilScale", matParams.pupilScale_);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "IrisRadius", p.irisRadius);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "CausticsStrength", matParams.causticsStrength_);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "ScleraSssWrap", 0.35f);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "IrisBrightness", p.irisBrightness);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "EyelidShadowStrength", p.eyelidShadowStrength);
                SetFloat(eyeInnerShader_.material, eyeInnerShader_.program, "DebugViewMode", debugModeVal);
                if (!draw(context, eyeInnerShader_, item)) return false;
            }
        }
        return true;
    };

    source.afterDynamic = [&](const SceneDrawContext& context) {
        if (!visible) return true;
        // Hair Core (Pass 1)
        if (!model.HairCoreDraws().empty())
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            if (!bind(context, hairCoreShader_)) return false;
            BindSamp(hairCoreShader_.material, hairCoreShader_.program, "BaseSampler", &AnisoClampSampler);
            for (const auto& item : model.HairCoreDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                const auto& p = mat.params;
                BindTex(hairCoreShader_.material, hairCoreShader_.program, "BaseTexture", mat.base);
                BindTex(hairCoreShader_.material, hairCoreShader_.program, "HairData0", mat.hairData0);
                BindTex(hairCoreShader_.material, hairCoreShader_.program, "HairFlowMap", mat.hairFlow);
                BindTex(hairCoreShader_.material, hairCoreShader_.program, "NormalMap", mat.normal);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "AlphaCutoff", matParams.hairAlphaCutoff_);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "ShiftR", p.shiftR);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "ShiftTRT", p.shiftTRT);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "PrimaryPower", p.primaryPower);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "SecondaryPower", p.secondaryPower);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "SpecularStrength", matParams.hairSpecular_);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "TransmissionStrength", matParams.hairTransmission_);
                SetFloat(hairCoreShader_.material, hairCoreShader_.program, "DebugViewMode", debugModeVal);
                SetVec3(hairCoreShader_.material, hairCoreShader_.program, "HairTint", Vector3f(1.0f, 1.0f, 1.0f));
                if (!draw(context, hairCoreShader_, item)) return false;
            }
        }
        return true;
    };

    source.transparent = [&](const SceneDrawContext& context) {
        if (!visible) return true;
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
            if (!bind(context, eyeCorneaShader_)) return false;
            for (const auto& item : model.EyeCorneaDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                SetFloat(eyeCorneaShader_.material, eyeCorneaShader_.program, "Roughness", mat.params.roughness);
                SetFloat(eyeCorneaShader_.material, eyeCorneaShader_.program, "ReflectionStrength", mat.params.reflectionStrength);
                SetFloat(eyeCorneaShader_.material, eyeCorneaShader_.program, "CatchlightStrength", matParams.corneaCatchlight_);
                if (!draw(context, eyeCorneaShader_, item)) return false;
            }
        }

        // Eye tear-line wetness
        if (!model.EyeWetnessDraws().empty())
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            if (!bind(context, eyeWetnessShader_)) return false;
            for (const auto& item : model.EyeWetnessDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                SetFloat(eyeWetnessShader_.material, eyeWetnessShader_.program, "Roughness", mat.params.roughness);
                SetFloat(eyeWetnessShader_.material, eyeWetnessShader_.program, "Opacity", mat.params.opacity);
                SetFloat(eyeWetnessShader_.material, eyeWetnessShader_.program, "Intensity", mat.params.intensity);
                if (!draw(context, eyeWetnessShader_, item)) return false;
            }
        }

        // Lashes & Brows
        if (!model.LashesDraws().empty() && matParams.debugView_ == DebugViewMode::Lit)
        {
            GRenderDevice->SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            if (!bind(context, hairFringeShader_)) return false;
            BindSamp(hairFringeShader_.material, hairFringeShader_.program, "BaseSampler", &AnisoClampSampler);
            for (const auto& item : model.LashesDraws())
            {
                const auto& mat = model.GetMaterial(item.materialIndex);
                BindTex(hairFringeShader_.material, hairFringeShader_.program, "BaseTexture", mat.base);
                BindTex(hairFringeShader_.material, hairFringeShader_.program, "HairData0", mat.hairData0);
                BindTex(hairFringeShader_.material, hairFringeShader_.program, "HairFlowMap", mat.hairFlow);
                BindTex(hairFringeShader_.material, hairFringeShader_.program, "NormalMap", mat.normal);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "CoveragePower", 1.0f);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "AlphaCutoff", 1.01f);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "ShiftR", mat.params.shiftR);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "ShiftTRT", mat.params.shiftTRT);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "PrimaryPower", 48.0f);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "SecondaryPower", 16.0f);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "SpecularStrength", mat.params.specularStrength);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "TransmissionStrength", 0.2f);
                SetFloat(hairFringeShader_.material, hairFringeShader_.program, "DebugViewMode", debugModeVal);
                SetVec3(hairFringeShader_.material, hairFringeShader_.program, "HairTint", Vector3f(0.45f, 0.35f, 0.30f));
                if (!draw(context, hairFringeShader_, item)) return false;
            }
        }

        // Hair Fringe (Pass 2)
        if (!model.HairFringeDraws().empty() && matParams.hairFringeTwoPass_ && matParams.debugView_ == DebugViewMode::Lit)
        {
            if (!bind(context, hairFringeShader_)) return false;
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
                    BindTex(hairFringeShader_.material, hairFringeShader_.program, "NormalMap", mat.normal);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "CoveragePower", p.coveragePower);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "AlphaCutoff", matParams.hairAlphaCutoff_);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "ShiftR", p.shiftR);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "ShiftTRT", p.shiftTRT);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "PrimaryPower", p.primaryPower);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "SecondaryPower", p.secondaryPower);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "SpecularStrength", matParams.hairSpecular_);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "TransmissionStrength", matParams.hairTransmission_);
                    SetFloat(hairFringeShader_.material, hairFringeShader_.program, "DebugViewMode", debugModeVal);
                    SetVec3(hairFringeShader_.material, hairFringeShader_.program, "HairTint", Vector3f(1.0f, 1.0f, 1.0f));
                    if (!draw(context, hairFringeShader_, item)) return false;
                }
            }
        }
        return true;
    };

    auto request = view;
    if (const auto* camera = scene.FindPrimaryCamera())
    {
        const auto& color = camera->clearColor_;
        request.clearColor = Color(color.x, color.y, color.z, 1.0f);
    }
    const auto result = renderer_.Render(scene, request, nullptr, &source);
    if (result.status == FrameStatus::Skipped) return true;
    if (!result) error = result.stage + ": " + result.error;
    return static_cast<bool>(result);
}

} // namespace DigitalHuman
