#include "Render/SceneDynamicRenderer.h"
#include "Core/Log.h"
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

bool SceneDynamicRenderer::PbrProgramState::Bind(const std::shared_ptr<const ShaderAsset>& asset, std::string& error)
{
    Reset();
    if (!asset)
    {
        error = "SceneDynamicRenderer: missing shader asset.";
        return false;
    }
    program = std::make_unique<ShaderProgram>();
    if (!program->Create(asset, error))
    {
        program.reset();
        return false;
    }

    view = program->MakeParameters(ShaderScope::View);
    material = program->MakeParameters(ShaderScope::Material);
    object = program->MakeParameters(ShaderScope::Draw);
    shadow.Find(*program);
    fog.Find(*program);
    viz.Find(*program);

    viewProj = program->Find(ShaderScope::View, "ViewProjection");
    lightDir = program->Find(ShaderScope::View, "LightDirection");
    lightIntensity = program->Find(ShaderScope::View, "LightIntensity");
    lightColor = program->Find(ShaderScope::View, "LightColor");
    camPos = program->Find(ShaderScope::View, "CameraPosition");
    world = program->Find(ShaderScope::Draw, "World");
    normalTransform = program->Find(ShaderScope::Draw, "NormalTransform");

    baseTexture = program->FindShaderResource(ShaderValueType::Texture2D, "BaseTexture");
    normalMap = program->FindShaderResource(ShaderValueType::Texture2D, "NormalMap");
    metallicMap = program->FindShaderResource(ShaderValueType::Texture2D, "MetallicMap");
    roughnessMap = program->FindShaderResource(ShaderValueType::Texture2D, "RoughnessMap");
    emissiveMap = program->FindShaderResource(ShaderValueType::Texture2D, "EmissiveMap");
    aoMap = program->FindShaderResource(ShaderValueType::Texture2D, "AmbientOcclusionMap");
    opacityMap = program->FindShaderResource(ShaderValueType::Texture2D, "OpacityMap");
    alphaCutoff = program->Find(ShaderScope::Material, "AlphaCutoff");
    useMaterialFactors = program->Find(ShaderScope::Material, "UseMaterialFactors");
    metallicFactor = program->Find(ShaderScope::Material, "MetallicFactor");
    roughnessFactor = program->Find(ShaderScope::Material, "RoughnessFactor");
    baseColorFactor = program->Find(ShaderScope::Material, "BaseColorFactor");
    emissiveFactor = program->Find(ShaderScope::Material, "EmissiveFactor");
    disableShadowReceive = program->Find(ShaderScope::Material, "DisableShadowReceive");
    baseSampler = program->FindShaderResource(ShaderValueType::Sampler, "BaseSampler");
    return true;
}

void SceneDynamicRenderer::PbrProgramState::Reset()
{
    program.reset();
}

bool SceneDynamicRenderer::BindProgramHandles(std::string& error)
{
    if (!standard_.Bind(shaderAsset_, error))
        return false;

    vertexFactory_ = {};
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TANGENT, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0});
    vertexFactory_.mStride = sizeof(GltfStaticVertex);

    instancedVertexFactory_ = {};
    instancedVertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0, 0, 0});
    instancedVertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0, 0, 0});
    instancedVertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TANGENT, 0, 0, 0});
    instancedVertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0, 0, 0});
    instancedVertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TEXCOORD, 1, 1, 1});
    instancedVertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TEXCOORD, 2, 1, 1});
    instancedVertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TEXCOORD, 3, 1, 1});
    instancedVertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_COLOR, 0, 1, 1});
    instancedVertexFactory_.mStride = sizeof(GltfStaticVertex);
    instancedVertexFactory_.mInstanceStride = sizeof(GpuInstanceData);

    if (instancedShaderAsset_)
    {
        std::string instErr;
        if (!instanced_.Bind(instancedShaderAsset_, instErr) && GLog)
            GLog->Warning("SceneDynamicRenderer: instanced shader bind failed: %s", instErr.c_str());
    }
    else
    {
        instanced_.Reset();
    }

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

    std::string instErr;
    instancedShaderAsset_ = assets.Load("forward-pbr-instanced", instErr);
    if (!instancedShaderAsset_ && GLog)
        GLog->Warning("SceneDynamicRenderer: optional 'forward-pbr-instanced' shader unavailable: %s", instErr.c_str());

    if (!BindProgramHandles(error))
    {
        shaderAsset_.reset();
        instancedShaderAsset_.reset();
        return false;
    }
    initialized_ = true;
    return true;
}

void SceneDynamicRenderer::Reset()
{
    meshCache_.clear();
    failedGltfCache_.clear();
    instanceCache_.clear();
    whiteTex_.reset();
    blackTex_.reset();
    flatNormalTex_.reset();
    standard_.Reset();
    instanced_.Reset();
    shaderAsset_.reset();
    instancedShaderAsset_.reset();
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
        instanceCache_.clear();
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
    for (auto it = instanceCache_.begin(); it != instanceCache_.end(); )
    {
        if (frameCounter_ > it->second.lastUseFrame &&
            (frameCounter_ - it->second.lastUseFrame) > kMaxIdleFrames)
        {
            it = instanceCache_.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

SceneDynamicRenderer::GpuInstanceEntry* SceneDynamicRenderer::UpdateInstanceBuffer(
    NodeId nodeId, const InstanceComponent& instances)
{
    auto& entry = instanceCache_[nodeId];
    entry.lastUseFrame = frameCounter_;

    const auto& gpuData = instances.GpuData();
    const std::uint32_t count = static_cast<std::uint32_t>(gpuData.size());
    const std::uint64_t rev = instances.GenerationRevision();
    if (count == 0u)
    {
        entry.buffer.reset();
        entry.instanceCount = 0u;
        entry.generationRevision = rev;
        return &entry;
    }

    const std::size_t byteSize = gpuData.size() * sizeof(GpuInstanceData);
    if (entry.buffer && entry.generationRevision == rev && entry.instanceCount == count)
        return &entry;

    if (entry.buffer && entry.buffer->GetDesc().byteSize == byteSize)
    {
        if (GRenderDevice->UpdateBuffer(*entry.buffer, gpuData.data(), byteSize))
        {
            entry.generationRevision = rev;
            entry.instanceCount = count;
            return &entry;
        }
    }

    GPUBufferDesc desc{};
    desc.byteSize = static_cast<std::uint32_t>(byteSize);
    desc.usage = GPUBufferUsage::Dynamic;
    desc.bindFlags = GPU_BUFFER_BIND_VERTEX;
    entry.buffer = GRenderDevice->CreateBuffer(desc, gpuData.data());
    entry.generationRevision = entry.buffer ? rev : 0u;
    entry.instanceCount = entry.buffer ? count : 0u;
    return &entry;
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
            if (draw.node && !draw.instances)
            {
                draw.worldBounds = draw.node->WorldBounds(false);
                boundsChanged = true;
            }
        }
        if (draw.instances)
        {
            const bool regenerated = draw.instances->EnsureGenerated(entry->bounds);
            auto* instEntry = UpdateInstanceBuffer(draw.nodeId, *draw.instances);
            draw.instanceCount = instEntry ? instEntry->instanceCount : 0u;
            if (draw.node && (regenerated || boundsChanged))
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

        const GPUBuffer* instBuf = nullptr;
        std::uint32_t instCount = 0u;
        CVertexFactory* factory = const_cast<CVertexFactory*>(&vertexFactory_);
        if (draw.instances)
        {
            const auto instIt = instanceCache_.find(draw.nodeId);
            if (instIt == instanceCache_.end() || !instIt->second.buffer || instIt->second.instanceCount == 0u)
                continue;
            instBuf = instIt->second.buffer.get();
            instCount = instIt->second.instanceCount;
            factory = const_cast<CVertexFactory*>(&instancedVertexFactory_);
        }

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
                factory);
            if (instBuf)
            {
                caster.draw.InstanceBuffer = instBuf;
                caster.draw.InstanceCount = instCount;
                caster.draw.FirstInstance = 0u;
            }
            caster.world = draw.world;
            casters.push_back(caster);
        }
    }
    return casters;
}

bool SceneDynamicRenderer::BindCommonViewState(PbrProgramState& state,
    const ExtractedRenderScene& extracted,
    const StudioEnvironment& environment,
    const DirectionalShadowFrame* shadowFrame,
    const FogSettings* fog,
    RenderVisualizationMode vizMode,
    std::string& error)
{
    if (!state.program)
        return false;
    if (state.viewProj) state.view.Set(state.viewProj, extracted.camera.viewProj);
    if (state.camPos) state.view.Set(state.camPos, extracted.camera.eye);
    if (extracted.hasPrimaryLight)
    {
        if (state.lightDir) state.view.Set(state.lightDir, extracted.primaryLight.directionToLight);
        if (state.lightIntensity) state.view.Set(state.lightIntensity, extracted.primaryLight.intensity);
        if (state.lightColor) state.view.Set(state.lightColor, extracted.primaryLight.color);
    }
    else
    {
        if (state.lightDir) state.view.Set(state.lightDir, Vector3f(0.45f, -0.55f, 0.70f));
        if (state.lightIntensity) state.view.Set(state.lightIntensity, 0.0f);
        if (state.lightColor) state.view.Set(state.lightColor, Vector3f::ONE);
    }
    extracted.lightRig.Bind(*state.program, state.view);

    if (!environment.BindLighting(*state.program, state.view, state.material, error))
        return false;

    if (state.shadow && shadowFrame)
        state.shadow.Apply(state.view, state.material, *shadowFrame);
    else if (state.shadow)
        state.shadow.Apply(state.view, state.material, DirectionalShadowFrame{});

    if (state.fog && fog)
        state.fog.Apply(state.view, *fog);
    if (state.viz)
        state.viz.Apply(state.view, vizMode);

    if (state.baseSampler)
        state.material.SetSampler(state.baseSampler, &kWrapSampler);
    return true;
}

void SceneDynamicRenderer::DrawModelEntry(PbrProgramState& state,
    const ExtractedModelDraw& draw,
    const GpuMeshEntry& entry,
    const GPUBuffer* instanceBuffer,
    std::uint32_t instanceCount,
    CVertexFactory& factory)
{
    if (state.world) state.object.Set(state.world, draw.world);
    if (state.normalTransform) state.object.Set(state.normalTransform, draw.normalTransform);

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

        if (state.baseTexture) state.material.SetTexture(state.baseTexture, baseTex);
        if (state.normalMap) state.material.SetTexture(state.normalMap, nrmTex);
        if (state.metallicMap) state.material.SetTexture(state.metallicMap, metTex);
        if (state.roughnessMap) state.material.SetTexture(state.roughnessMap, roughTex);
        if (state.emissiveMap) state.material.SetTexture(state.emissiveMap, emiTex);
        if (state.aoMap) state.material.SetTexture(state.aoMap, aoTex);
        if (state.opacityMap) state.material.SetTexture(state.opacityMap, opTex);
        if (state.alphaCutoff) state.material.Set(state.alphaCutoff, cutoff);
        if (state.useMaterialFactors) state.material.Set(state.useMaterialFactors, 1.0f);
        if (state.metallicFactor) state.material.Set(state.metallicFactor, metFactor);
        if (state.roughnessFactor) state.material.Set(state.roughnessFactor, roughFactor);
        if (state.baseColorFactor) state.material.Set(state.baseColorFactor, baseFactor);
        if (state.emissiveFactor) state.material.Set(state.emissiveFactor, emiFactor);
        if (state.disableShadowReceive) state.material.Set(state.disableShadowReceive, draw.model->receiveShadow_ ? 0.0f : 1.0f);

        RenderOperator op(
            entry.buffer.get(),
            RenderOperator::PT_TRIANGLELIST,
            0,
            sm.firstIndex,
            static_cast<int32>(sm.indexCount),
            &factory);
        if (instanceBuffer)
        {
            op.InstanceBuffer = instanceBuffer;
            op.InstanceCount = instanceCount;
            op.FirstInstance = 0u;
        }
        if (state.program->Draw(op, state.view, state.material, state.object))
        {
            ++draw.submittedDraws;
            if (useOverride)
                ++draw.solidDraws;
        }
    }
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

    bool hasStandard = false;
    bool hasInstanced = false;
    for (const auto& draw : extracted.dynamicModels)
    {
        if (!draw.model)
            continue;
        if (draw.instances)
            hasInstanced = true;
        else
            hasStandard = true;
    }

    auto lookupEntry = [&](const ModelComponent& model) -> const GpuMeshEntry* {
        std::string key;
        if (model.source_ == ModelSource::Primitive)
            key = BuildPrimitiveKey(model);
        else if (model.source_ == ModelSource::GltfStatic)
            key = "gltf:" + model.assetPath_;
        else
            return nullptr;
        const auto it = meshCache_.find(key);
        return (it != meshCache_.end() && it->second.buffer) ? &it->second : nullptr;
    };

    if (hasStandard && standard_.program)
    {
        if (!BindCommonViewState(standard_, extracted, environment, shadowFrame, fog, vizMode, error))
            return false;
        for (const auto& draw : extracted.dynamicModels)
        {
            if (!draw.model || draw.instances)
                continue;
            const auto* entry = lookupEntry(*draw.model);
            if (!entry)
                continue;
            DrawModelEntry(standard_, draw, *entry, nullptr, 0u, vertexFactory_);
        }
    }

    if (hasInstanced && instanced_.program)
    {
        if (!BindCommonViewState(instanced_, extracted, environment, shadowFrame, fog, vizMode, error))
            return false;
        for (const auto& draw : extracted.dynamicModels)
        {
            if (!draw.model || !draw.instances)
                continue;
            const auto* entry = lookupEntry(*draw.model);
            if (!entry)
                continue;
            const auto instIt = instanceCache_.find(draw.nodeId);
            if (instIt == instanceCache_.end() || !instIt->second.buffer || instIt->second.instanceCount == 0u)
                continue;
            DrawModelEntry(instanced_, draw, *entry, instIt->second.buffer.get(),
                instIt->second.instanceCount, instancedVertexFactory_);
        }
    }
    return true;
}

} // namespace Aurora
