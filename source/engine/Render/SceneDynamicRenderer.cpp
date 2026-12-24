#include "Render/SceneDynamicRenderer.h"
#include "Core/Profiler.h"
#include "Render/ProceduralMesh.h"
#include "Render/Renderer.h"
#include "Resource/GltfStaticScene.h"
#include "Scene/CGeometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <sstream>

namespace Aurora
{
namespace
{

constexpr SamplerDesc kWrapSampler{TextureFilter::Linear, TextureAddress::Wrap,
    TextureAddress::Wrap, TextureAddress::Wrap, 4};

float SrgbToLinear(float c)
{
    c = std::clamp(c, 0.0f, 1.0f);
    return c <= 0.04045f ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float SrgbToLinearHdr(float c)
{
    if (!std::isfinite(c) || c <= 0.0f)
        return 0.0f;
    return c <= 1.0f ? SrgbToLinear(c) : c;
}

std::uint16_t FloatToHalf(float value)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const int exp = static_cast<int>((bits >> 23) & 0xFFu) - 127 + 15;
    const std::uint32_t mant = bits & 0x7FFFFFu;
    if (exp <= 0)
        return static_cast<std::uint16_t>(sign);
    if (exp >= 31)
        return static_cast<std::uint16_t>(sign | 0x7C00u);
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exp) << 10) | (mant >> 13));
}

std::unique_ptr<Texture> UploadRgba8(int w, int h, const std::uint8_t* rgba, bool srgb)
{
    Texture::Desc desc{};
    desc.nWidth = static_cast<uint>(w);
    desc.nHeight = static_cast<uint>(h);
    desc.nDepth = 1;
    desc.nMipLevels = 1;
    desc.nFormat = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
    const std::size_t rowBytes = static_cast<std::size_t>(w) * 4;
    return GRenderDevice->CreateTexture2D(desc, {rgba, rowBytes * static_cast<std::size_t>(h), static_cast<uint>(rowBytes)});
}

std::unique_ptr<Texture> UploadSingleRgba8(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a, bool srgb)
{
    const std::array<std::uint8_t, 4> px{r, g, b, a};
    return UploadRgba8(1, 1, px.data(), srgb);
}

std::unique_ptr<Texture> UploadNormalHalf(int w, int h, const std::uint8_t* rgba, float normalScale)
{
    const std::size_t count = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<std::uint16_t> pixels(count * 4);
    for (std::size_t i = 0; i < count; ++i)
    {
        float nx = (rgba[i * 4 + 0] / 255.0f) * 2.0f - 1.0f;
        float ny = (rgba[i * 4 + 1] / 255.0f) * 2.0f - 1.0f;
        float nz = (rgba[i * 4 + 2] / 255.0f) * 2.0f - 1.0f;
        nx *= normalScale;
        ny *= normalScale;
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len > 1e-6f)
        {
            nx /= len;
            ny /= len;
            nz /= len;
        }
        else
        {
            nx = 0.0f;
            ny = 0.0f;
            nz = 1.0f;
        }
        pixels[i * 4 + 0] = FloatToHalf(nx);
        pixels[i * 4 + 1] = FloatToHalf(ny);
        pixels[i * 4 + 2] = FloatToHalf(nz);
        pixels[i * 4 + 3] = FloatToHalf(1.0f);
    }
    Texture::Desc desc{};
    desc.nWidth = static_cast<uint>(w);
    desc.nHeight = static_cast<uint>(h);
    desc.nDepth = 1;
    desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_A16B16G16R16F;
    const std::size_t rowBytes = static_cast<std::size_t>(w) * 4 * sizeof(std::uint16_t);
    return GRenderDevice->CreateTexture2D(desc, {pixels.data(), rowBytes * static_cast<std::size_t>(h), static_cast<uint>(rowBytes)});
}

std::unique_ptr<Texture> UploadFlatNormal()
{
    const std::array<std::uint16_t, 4> px{
        FloatToHalf(0.0f), FloatToHalf(0.0f), FloatToHalf(1.0f), FloatToHalf(1.0f)};
    Texture::Desc desc{};
    desc.nWidth = 1;
    desc.nHeight = 1;
    desc.nDepth = 1;
    desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_A16B16G16R16F;
    return GRenderDevice->CreateTexture2D(desc, {px.data(), sizeof(px), sizeof(px)});
}

std::unique_ptr<CGPUGeometryBuffer> BuildGpuBuffer(const std::vector<GltfStaticVertex>& vertices,
    const std::vector<std::uint32_t>& indices, CVertexFactory& factory)
{
    if (vertices.empty() || indices.empty())
        return nullptr;

    CGeometry geometry(static_cast<uint>(vertices.size()), static_cast<uint>(indices.size() / 3));
    auto* pos = geometry.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3);
    auto* nrm = geometry.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3);
    auto* tan = geometry.AddStream(Vertex::USAGE_TANGENT, Vertex::TYPE_FLOAT4);
    auto* uv0 = geometry.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2);
    auto* idx = geometry.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT);
    for (std::size_t i = 0; i < vertices.size(); ++i)
    {
        const auto& v = vertices[i];
        std::memcpy(pos + i * sizeof(v.position), v.position.data(), sizeof(v.position));
        std::memcpy(nrm + i * sizeof(v.normal), v.normal.data(), sizeof(v.normal));
        std::memcpy(tan + i * sizeof(v.tangent), v.tangent.data(), sizeof(v.tangent));
        std::memcpy(uv0 + i * sizeof(v.uv0), v.uv0.data(), sizeof(v.uv0));
    }
    std::memcpy(idx, indices.data(), indices.size() * sizeof(std::uint32_t));
    return GRenderDevice->CreateGeometryBuffer(&geometry, &factory, GeometryBufferDesc{});
}

} // namespace

bool SceneDynamicRenderer::BindProgramHandles(std::string& error)
{
    if (!shaderAsset_)
    {
        error = "SceneDynamicRenderer: missing shader asset.";
        return false;
    }
    program_ = std::make_unique<ShaderProgram>();
    if (!program_->Create(shaderAsset_, error))
    {
        program_.reset();
        return false;
    }

    vertexFactory_ = {};
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TANGENT, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0});
    vertexFactory_.mStride = sizeof(GltfStaticVertex);

    view_ = program_->MakeParameters(ShaderScope::View);
    material_ = program_->MakeParameters(ShaderScope::Material);
    object_ = program_->MakeParameters(ShaderScope::Draw);
    shadow_.Find(*program_);
    fog_.Find(*program_);
    viz_.Find(*program_);

    viewProj_ = program_->Find(ShaderScope::View, "ViewProjection");
    lightDir_ = program_->Find(ShaderScope::View, "LightDirection");
    lightIntensity_ = program_->Find(ShaderScope::View, "LightIntensity");
    lightColor_ = program_->Find(ShaderScope::View, "LightColor");
    camPos_ = program_->Find(ShaderScope::View, "CameraPosition");
    world_ = program_->Find(ShaderScope::Draw, "World");
    normalTransform_ = program_->Find(ShaderScope::Draw, "NormalTransform");

    baseTexture_ = program_->FindShaderResource(ShaderValueType::Texture2D, "BaseTexture");
    normalMap_ = program_->FindShaderResource(ShaderValueType::Texture2D, "NormalMap");
    metallicMap_ = program_->FindShaderResource(ShaderValueType::Texture2D, "MetallicMap");
    roughnessMap_ = program_->FindShaderResource(ShaderValueType::Texture2D, "RoughnessMap");
    emissiveMap_ = program_->FindShaderResource(ShaderValueType::Texture2D, "EmissiveMap");
    aoMap_ = program_->FindShaderResource(ShaderValueType::Texture2D, "AmbientOcclusionMap");
    opacityMap_ = program_->FindShaderResource(ShaderValueType::Texture2D, "OpacityMap");
    alphaCutoff_ = program_->Find(ShaderScope::Material, "AlphaCutoff");
    useMaterialFactors_ = program_->Find(ShaderScope::Material, "UseMaterialFactors");
    metallicFactor_ = program_->Find(ShaderScope::Material, "MetallicFactor");
    roughnessFactor_ = program_->Find(ShaderScope::Material, "RoughnessFactor");
    baseColorFactor_ = program_->Find(ShaderScope::Material, "BaseColorFactor");
    emissiveFactor_ = program_->Find(ShaderScope::Material, "EmissiveFactor");
    disableShadowReceive_ = program_->Find(ShaderScope::Material, "DisableShadowReceive");
    baseSampler_ = program_->FindShaderResource(ShaderValueType::Sampler, "BaseSampler");

    deviceGeneration_ = GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0;
    return true;
}

bool SceneDynamicRenderer::Initialize(IShaderAssetLibrary& assets, std::string& error)
{
    error.clear();
    Reset();

    auto shader = assets.Load("forward-pbr", error);
    if (!shader)
    {
        if (error.empty())
            error = "SceneDynamicRenderer: missing 'forward-pbr' shader.";
        return false;
    }
    shaderAsset_ = std::move(shader);
    if (!BindProgramHandles(error))
    {
        shaderAsset_.reset();
        return false;
    }
    initialized_ = true;
    return true;
}

void SceneDynamicRenderer::Reset()
{
    meshCache_.clear();
    failedGltfCache_.clear();
    whiteTex_.reset();
    blackTex_.reset();
    flatNormalTex_.reset();
    program_.reset();
    shaderAsset_.reset();
    initialized_ = false;
    deviceGeneration_ = 0;
}

void SceneDynamicRenderer::EnsureDefaults()
{
    if (!GRenderDevice)
        return;
    const std::uint64_t gen = GRenderDevice->GetDeviceGeneration();
    if (gen != deviceGeneration_)
    {
        meshCache_.clear();
        failedGltfCache_.clear();
        whiteTex_.reset();
        blackTex_.reset();
        flatNormalTex_.reset();
        std::string rebuildErr;
        if (shaderAsset_)
            BindProgramHandles(rebuildErr);
        deviceGeneration_ = gen;
    }
    if (!whiteTex_)
        whiteTex_ = UploadSingleRgba8(255, 255, 255, 255, false);
    if (!blackTex_)
        blackTex_ = UploadSingleRgba8(0, 0, 0, 255, false);
    if (!flatNormalTex_)
        flatNormalTex_ = UploadFlatNormal();
}

void SceneDynamicRenderer::EvictUnusedMeshes()
{
    constexpr std::uint64_t kMaxIdleFrames = 120;
    for (auto it = meshCache_.begin(); it != meshCache_.end(); )
    {
        if (frameCounter_ > it->second.lastUseFrame &&
            (frameCounter_ - it->second.lastUseFrame) > kMaxIdleFrames)
        {
            it = meshCache_.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

std::string SceneDynamicRenderer::BuildPrimitiveKey(const ModelComponent& model) const
{
    std::ostringstream ss;
    ss << "prim:" << static_cast<int>(model.primitiveKind_) << ':'
       << model.primitiveSize_.x << ',' << model.primitiveSize_.y << ',' << model.primitiveSize_.z
       << ':' << model.primitiveSegments_;
    return ss.str();
}

SceneDynamicRenderer::GpuMeshEntry* SceneDynamicRenderer::GetOrCreatePrimitive(
    const ModelComponent& model, std::string& error)
{
    const std::string key = BuildPrimitiveKey(model);
    if (const auto it = meshCache_.find(key); it != meshCache_.end())
    {
        it->second.lastUseFrame = frameCounter_;
        return &it->second;
    }

    const ProceduralMeshData data = GenerateProceduralMesh(
        model.primitiveKind_, model.primitiveSize_, model.primitiveSegments_);
    auto buffer = BuildGpuBuffer(data.vertices, data.indices, vertexFactory_);
    if (!buffer)
    {
        error = "Failed to build GPU buffer for primitive mesh.";
        return nullptr;
    }

    GpuMeshEntry entry;
    entry.buffer = std::move(buffer);
    entry.bounds = data.bounds;
    entry.vertexCount = data.vertices.size();
    entry.triangleCount = data.indices.size() / 3;
    entry.subMeshes.push_back(GpuSubMesh{0, static_cast<std::uint32_t>(data.indices.size()), -1});
    entry.lastUseFrame = frameCounter_;
    auto [it, _] = meshCache_.emplace(key, std::move(entry));
    return &it->second;
}

SceneDynamicRenderer::GpuMeshEntry* SceneDynamicRenderer::GetOrCreateGltf(
    const ModelComponent& model, std::string& error)
{
    if (model.assetPath_.empty())
        return nullptr;
    const std::string key = "gltf:" + model.assetPath_;
    if (const auto it = meshCache_.find(key); it != meshCache_.end())
    {
        it->second.lastUseFrame = frameCounter_;
        return &it->second;
    }
    if (const auto fit = failedGltfCache_.find(key); fit != failedGltfCache_.end() && fit->second == model.geometryRevision_)
        return nullptr;

    GltfStaticScene scene;
    if (!LoadGltfStaticScene(std::filesystem::u8path(model.assetPath_), scene, error))
    {
        failedGltfCache_[key] = model.geometryRevision_;
        return nullptr;
    }

    // Align glTF UV origin with pbr.ps.hlsl's TextureUv(uv) = (uv.x, 1.0 - uv.y), matching GltfSceneLoader.
    for (auto& v : scene.vertices)
        v.uv0[1] = 1.0f - v.uv0[1];

    auto buffer = BuildGpuBuffer(scene.vertices, scene.indices, vertexFactory_);
    if (!buffer)
    {
        error = "Failed to build GPU buffer for glTF model: " + model.assetPath_;
        failedGltfCache_[key] = model.geometryRevision_;
        return nullptr;
    }
    failedGltfCache_.erase(key);

    GpuMeshEntry entry;
    entry.buffer = std::move(buffer);
    entry.bounds = scene.bounds;
    entry.vertexCount = scene.vertices.size();
    entry.triangleCount = scene.indices.size() / 3;
    entry.lastUseFrame = frameCounter_;

    std::vector<Texture*> srgbImages(scene.images.size(), nullptr);
    std::vector<Texture*> linImages(scene.images.size(), nullptr);
    auto getImg = [&](int idx, bool srgb) -> Texture* {
        if (idx < 0 || static_cast<std::size_t>(idx) >= scene.images.size())
            return nullptr;
        auto& slot = srgb ? srgbImages[idx] : linImages[idx];
        if (slot)
            return slot;
        const auto& img = scene.images[idx];
        if (img.width <= 0 || img.height <= 0 || img.rgba.empty())
            return nullptr;
        auto tex = UploadRgba8(img.width, img.height, img.rgba.data(), srgb);
        if (!tex)
            return nullptr;
        slot = tex.get();
        entry.ownedTextures.push_back(std::move(tex));
        return slot;
    };

    entry.materials.reserve(scene.materials.size());
    for (const auto& mat : scene.materials)
    {
        GpuMaterial gm;
        gm.baseColorFactor = Vector4f(mat.baseColorFactor[0], mat.baseColorFactor[1],
            mat.baseColorFactor[2], mat.baseColorFactor[3]);
        gm.metallicFactor = mat.metallicFactor;
        gm.roughnessFactor = mat.roughnessFactor;
        gm.emissiveFactor = Vector3f(mat.emissiveFactor[0], mat.emissiveFactor[1], mat.emissiveFactor[2]);
        gm.alphaCutoff = mat.alphaMode == GltfAlphaMode::Mask ? mat.alphaCutoff : 0.0f;
        gm.base = getImg(mat.baseColorImage, true);
        if (mat.alphaMode == GltfAlphaMode::Mask &&
            mat.baseColorImage >= 0 && static_cast<std::size_t>(mat.baseColorImage) < scene.images.size())
        {
            const auto& img = scene.images[mat.baseColorImage];
            if (img.width > 0 && img.height > 0 && !img.rgba.empty())
            {
                const std::size_t pixels = static_cast<std::size_t>(img.width) * img.height;
                std::vector<std::uint8_t> op(pixels * 4, 255);
                for (std::size_t i = 0; i < pixels; ++i)
                {
                    const float a = (img.rgba[i * 4 + 3] / 255.0f) * mat.baseColorFactor[3];
                    const auto b = static_cast<std::uint8_t>(std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f));
                    op[i * 4 + 0] = op[i * 4 + 1] = op[i * 4 + 2] = b;
                }
                if (auto tex = UploadRgba8(img.width, img.height, op.data(), false))
                {
                    gm.opacity = tex.get();
                    entry.ownedTextures.push_back(std::move(tex));
                }
            }
        }
        if (mat.normalImage >= 0 && static_cast<std::size_t>(mat.normalImage) < scene.images.size())
        {
            const auto& img = scene.images[mat.normalImage];
            if (img.width > 0 && img.height > 0 && !img.rgba.empty())
            {
                auto tex = UploadNormalHalf(img.width, img.height, img.rgba.data(), mat.normalScale);
                if (tex)
                {
                    gm.normal = tex.get();
                    entry.ownedTextures.push_back(std::move(tex));
                }
            }
        }
        // glTF packs occlusion=R, roughness=G, metallic=B into metallicRoughnessImage.
        if (mat.metallicRoughnessImage >= 0 && static_cast<std::size_t>(mat.metallicRoughnessImage) < scene.images.size())
        {
            const auto& img = scene.images[mat.metallicRoughnessImage];
            if (img.width > 0 && img.height > 0 && !img.rgba.empty())
            {
                const std::size_t pixels = static_cast<std::size_t>(img.width) * img.height;
                std::vector<std::uint8_t> metal(pixels * 4, 255);
                std::vector<std::uint8_t> rough(pixels * 4, 255);
                for (std::size_t i = 0; i < pixels; ++i)
                {
                    const std::uint8_t rVal = img.rgba[i * 4 + 1];
                    const std::uint8_t mVal = img.rgba[i * 4 + 2];
                    metal[i * 4 + 0] = metal[i * 4 + 1] = metal[i * 4 + 2] = mVal;
                    rough[i * 4 + 0] = rough[i * 4 + 1] = rough[i * 4 + 2] = rVal;
                }
                if (auto tex = UploadRgba8(img.width, img.height, metal.data(), false))
                {
                    gm.metallic = tex.get();
                    entry.ownedTextures.push_back(std::move(tex));
                }
                if (auto tex = UploadRgba8(img.width, img.height, rough.data(), false))
                {
                    gm.roughness = tex.get();
                    entry.ownedTextures.push_back(std::move(tex));
                }
            }
        }
        gm.ao = getImg(mat.occlusionImage, false);
        gm.emissive = getImg(mat.emissiveImage, true);
        entry.materials.push_back(gm);
    }

    for (const auto& sm : scene.subMeshes)
        entry.subMeshes.push_back(GpuSubMesh{sm.firstIndex, sm.indexCount, sm.materialIndex});

    auto [it, _] = meshCache_.emplace(key, std::move(entry));
    return &it->second;
}

bool SceneDynamicRenderer::Prepare(ExtractedRenderScene& extracted, std::string& error)
{
    if (!initialized_ || !GRenderDevice || extracted.dynamicModels.empty())
        return true;

    EnsureDefaults();
    ++frameCounter_;
    bool boundsChanged = false;

    for (auto& draw : extracted.dynamicModels)
    {
        if (!draw.model)
            continue;
        GpuMeshEntry* entry = nullptr;
        std::string itemErr;
        if (draw.model->source_ == ModelSource::Primitive)
            entry = GetOrCreatePrimitive(*draw.model, itemErr);
        else if (draw.model->source_ == ModelSource::GltfStatic)
            entry = GetOrCreateGltf(*draw.model, itemErr);

        if (!entry)
        {
            if (draw.mutableModel && draw.mutableModel->geometryDirty_)
            {
                draw.mutableModel->SetStats(AABB(), 0, 0, 0, 0, false);
                draw.mutableModel->geometryDirty_ = false;
                boundsChanged = true;
            }
            if (!itemErr.empty() && error.empty())
                error = itemErr;
            continue;
        }
        draw.meshReady = entry->buffer != nullptr;
        if (draw.mutableModel && (draw.mutableModel->geometryDirty_ ||
            draw.mutableModel->triangleCount_ != entry->triangleCount))
        {
            draw.mutableModel->SetStats(entry->bounds, entry->vertexCount, entry->triangleCount,
                entry->subMeshes.size(), (std::max)(std::size_t{1}, entry->materials.size()), false);
            draw.mutableModel->geometryDirty_ = false;
            if (draw.node)
            {
                draw.worldBounds = draw.node->WorldBounds(false);
                boundsChanged = true;
            }
        }
    }
    // New, restored and resized meshes only acquire their bounds during Prepare.
    // Rebuild the union (including shrinkage) before this frame's shadow fit.
    if (boundsChanged)
    {
        extracted.sceneBounds.Reset();
        for (const auto& draw : extracted.dynamicModels)
            extracted.sceneBounds.Merge(draw.worldBounds);
        for (const auto& draw : extracted.externalModels)
            extracted.sceneBounds.Merge(draw.worldBounds);
    }
    EvictUnusedMeshes();
    return true;
}

std::vector<ShadowCasterDraw> SceneDynamicRenderer::CollectShadowCasters(
    const ExtractedRenderScene& extracted) const
{
    std::vector<ShadowCasterDraw> casters;
    if (!initialized_)
        return casters;

    for (const auto& draw : extracted.dynamicModels)
    {
        if (!draw.model || !draw.model->castShadow_)
            continue;
        std::string key;
        if (draw.model->source_ == ModelSource::Primitive)
            key = BuildPrimitiveKey(*draw.model);
        else if (draw.model->source_ == ModelSource::GltfStatic)
            key = "gltf:" + draw.model->assetPath_;
        else
            continue;

        const auto it = meshCache_.find(key);
        if (it == meshCache_.end() || !it->second.buffer)
            continue;

        for (const auto& sm : it->second.subMeshes)
        {
            draw.shadowCaster = true;
            ShadowCasterDraw caster;
            caster.draw = RenderOperator(
                it->second.buffer.get(),
                RenderOperator::PT_TRIANGLELIST,
                0,
                sm.firstIndex,
                static_cast<int32>(sm.indexCount),
                const_cast<CVertexFactory*>(&vertexFactory_));
            caster.world = draw.world;
            casters.push_back(caster);
        }
    }
    return casters;
}

bool SceneDynamicRenderer::DrawOpaque(const ExtractedRenderScene& extracted,
    const StudioEnvironment& environment,
    const DirectionalShadowFrame* shadowFrame,
    const FogSettings* fog,
    RenderVisualizationMode vizMode,
    std::string& error)
{
    if (!initialized_ || !GRenderDevice || extracted.dynamicModels.empty() || !extracted.hasCamera)
        return true;

    GA_PROFILE_SCOPE_CAT("SceneDynamicRenderer::DrawOpaque", ProfileCategory::Render);
    EnsureDefaults();

    if (viewProj_) view_.Set(viewProj_, extracted.camera.viewProj);
    if (camPos_) view_.Set(camPos_, extracted.camera.eye);
    if (extracted.hasPrimaryLight)
    {
        if (lightDir_) view_.Set(lightDir_, extracted.primaryLight.directionToLight);
        if (lightIntensity_) view_.Set(lightIntensity_, extracted.primaryLight.intensity);
        if (lightColor_) view_.Set(lightColor_, extracted.primaryLight.color);
    }
    else
    {
        if (lightDir_) view_.Set(lightDir_, Vector3f(0.45f, -0.55f, 0.70f));
        if (lightIntensity_) view_.Set(lightIntensity_, 0.0f);
        if (lightColor_) view_.Set(lightColor_, Vector3f::ONE);
    }
    extracted.lightRig.Bind(*program_, view_);

    if (!environment.BindLighting(*program_, view_, material_, error))
        return false;

    if (shadow_ && shadowFrame)
        shadow_.Apply(view_, material_, *shadowFrame);
    else if (shadow_)
        shadow_.Apply(view_, material_, DirectionalShadowFrame{});

    if (fog_ && fog)
        fog_.Apply(view_, *fog);
    if (viz_)
        viz_.Apply(view_, vizMode);

    if (baseSampler_)
        material_.SetSampler(baseSampler_, &kWrapSampler);

    for (const auto& draw : extracted.dynamicModels)
    {
        if (!draw.model)
            continue;
        std::string key;
        if (draw.model->source_ == ModelSource::Primitive)
            key = BuildPrimitiveKey(*draw.model);
        else if (draw.model->source_ == ModelSource::GltfStatic)
            key = "gltf:" + draw.model->assetPath_;
        else
            continue;

        const auto it = meshCache_.find(key);
        if (it == meshCache_.end() || !it->second.buffer)
            continue;
        const auto& entry = it->second;

        if (world_) object_.Set(world_, draw.world);
        if (normalTransform_) object_.Set(normalTransform_, draw.normalTransform);

        for (const auto& sm : entry.subMeshes)
        {
            const bool useOverride = draw.model->overrideMaterial_ ||
                draw.model->source_ == ModelSource::Primitive ||
                sm.materialIndex < 0 ||
                static_cast<std::size_t>(sm.materialIndex) >= entry.materials.size();

            Texture* baseTex = whiteTex_.get();
            Texture* nrmTex = flatNormalTex_.get();
            Texture* metTex = whiteTex_.get();
            Texture* roughTex = whiteTex_.get();
            Texture* emiTex = whiteTex_.get();
            Texture* aoTex = whiteTex_.get();
            Texture* opTex = whiteTex_.get();
            float cutoff = 0.0f;
            float metFactor = 0.0f;
            float roughFactor = 0.5f;
            Vector4f baseFactor{1.0f, 1.0f, 1.0f, 1.0f};
            Vector4f emiFactor{0.0f, 0.0f, 0.0f, 1.0f};

            if (useOverride)
            {
                baseFactor = Vector4f(
                    SrgbToLinear(draw.model->baseColor_.x),
                    SrgbToLinear(draw.model->baseColor_.y),
                    SrgbToLinear(draw.model->baseColor_.z),
                    std::clamp(draw.model->baseColor_.w, 0.0f, 1.0f));
                metFactor = std::clamp(draw.model->metallic_, 0.0f, 1.0f);
                roughFactor = std::clamp(draw.model->roughness_, 0.04f, 1.0f);
                if (draw.model->emissive_.LengthSQ() > 1e-6f)
                {
                    emiFactor = Vector4f(
                        SrgbToLinearHdr(draw.model->emissive_.x),
                        SrgbToLinearHdr(draw.model->emissive_.y),
                        SrgbToLinearHdr(draw.model->emissive_.z),
                        1.0f);
                }
            }
            else
            {
                const auto& gm = entry.materials[static_cast<std::size_t>(sm.materialIndex)];
                baseTex = gm.base ? gm.base : whiteTex_.get();
                nrmTex = gm.normal ? gm.normal : flatNormalTex_.get();
                metTex = gm.metallic ? gm.metallic : whiteTex_.get();
                roughTex = gm.roughness ? gm.roughness : whiteTex_.get();
                emiTex = gm.emissive ? gm.emissive : (gm.emissiveFactor.LengthSQ() > 1e-6f ? whiteTex_.get() : blackTex_.get());
                aoTex = gm.ao ? gm.ao : whiteTex_.get();
                opTex = gm.opacity ? gm.opacity : whiteTex_.get();
                cutoff = gm.alphaCutoff;
                baseFactor = gm.baseColorFactor;
                metFactor = gm.metallicFactor;
                roughFactor = std::clamp(gm.roughnessFactor, 0.04f, 1.0f);
                emiFactor = Vector4f(gm.emissiveFactor.x, gm.emissiveFactor.y, gm.emissiveFactor.z, 1.0f);
            }

            if (baseTexture_) material_.SetTexture(baseTexture_, baseTex);
            if (normalMap_) material_.SetTexture(normalMap_, nrmTex);
            if (metallicMap_) material_.SetTexture(metallicMap_, metTex);
            if (roughnessMap_) material_.SetTexture(roughnessMap_, roughTex);
            if (emissiveMap_) material_.SetTexture(emissiveMap_, emiTex);
            if (aoMap_) material_.SetTexture(aoMap_, aoTex);
            if (opacityMap_) material_.SetTexture(opacityMap_, opTex);
            if (alphaCutoff_) material_.Set(alphaCutoff_, cutoff);
            if (useMaterialFactors_) material_.Set(useMaterialFactors_, 1.0f);
            if (metallicFactor_) material_.Set(metallicFactor_, metFactor);
            if (roughnessFactor_) material_.Set(roughnessFactor_, roughFactor);
            if (baseColorFactor_) material_.Set(baseColorFactor_, baseFactor);
            if (emissiveFactor_) material_.Set(emissiveFactor_, emiFactor);
            if (disableShadowReceive_) material_.Set(disableShadowReceive_, draw.model->receiveShadow_ ? 0.0f : 1.0f);

            RenderOperator op(
                entry.buffer.get(),
                RenderOperator::PT_TRIANGLELIST,
                0,
                sm.firstIndex,
                static_cast<int32>(sm.indexCount),
                &vertexFactory_);
            if (program_->Draw(op, view_, material_, object_))
            {
                ++draw.submittedDraws;
                if (useOverride)
                    ++draw.solidDraws;
            }
        }
    }
    return true;
}

} // namespace Aurora
