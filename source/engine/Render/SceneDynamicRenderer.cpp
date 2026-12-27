#include "Render/SceneDynamicRenderer.h"
#include "Core/DeterministicRandom.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/MeshGen/MeshGraph.h"
#include "Render/ProceduralMesh.h"
#include "Render/Renderer.h"
#include "Render/TextureGen/MaterialTextureStatus.h"
#include "Render/TextureGen/TextureGraph.h"
#include "Resource/AssetCatalog.h"
#include "Resource/AuroraMesh.h"
#include "Resource/GltfStaticScene.h"
#include "Scene/CGeometry.h"
#include "Scene/ProceduralAssetLibrary.h"
#include "Scene/ProceduralPrefab.h"
#include "stb/stb_image.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace Aurora
{
namespace
{

constexpr bool kHasGpuTextureGen =
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
    true;
#else
    false;
#endif

constexpr SamplerDesc kWrapSampler{TextureFilter::Linear, TextureAddress::Wrap,
    TextureAddress::Wrap, TextureAddress::Wrap, 4};

void AddGenerationStats(nlohmann::json& result, const TextureGenStats& stats)
{
    result["dispatches"] = stats.dispatches;
    result["temporary_bytes"] = stats.temporaryBytes;
    result["cache_hit"] = stats.cacheHit;
    result["gpu_ms"] = stats.gpuMs;
}

#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
std::vector<std::uint8_t> ReadGeneratedTexture(Texture& texture)
{
    const auto& desc = texture.GetDesc();
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(desc.nWidth) * desc.nHeight * Surface::GetStride(desc.nFormat));
    if (!GRenderDevice->ReadTexture2D(texture, raw.data(), raw.size()))
        throw std::runtime_error("TextureGen ReadTexture2D failed.");
    return raw;
}
#endif

std::shared_ptr<const MaterialTextureStatus> MaterialError(const std::string& message,
    const std::shared_ptr<const MaterialTextureStatus>& existing = {})
{
    auto status = existing ? std::make_shared<MaterialTextureStatus>(*existing) : std::make_shared<MaterialTextureStatus>();
    status->firstError = status->firstError.empty() ? message : message + " / " + status->firstError;
    return status;
}

float SrgbToLinear(float c)
{
    c = std::clamp(c, 0.0f, 1.0f);
    return c <= 0.04045f ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float LinearToSrgb(float c)
{
    c = std::clamp(c, 0.0f, 1.0f);
    return c <= 0.0031308f ? (12.92f * c) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
}

float HalfToFloat(std::uint16_t h)
{
    const std::uint32_t sign = (static_cast<std::uint32_t>(h) & 0x8000u) << 16;
    const std::uint32_t exp = (static_cast<std::uint32_t>(h) >> 10) & 0x1Fu;
    const std::uint32_t mant = static_cast<std::uint32_t>(h) & 0x3FFu;
    std::uint32_t out = 0;
    if (exp == 0)
    {
        if (mant == 0)
        {
            out = sign;
        }
        else
        {
            float v = static_cast<float>(mant) / 1024.0f;
            v *= std::pow(2.0f, -14.0f);
            return (sign != 0u) ? -v : v;
        }
    }
    else if (exp == 31)
    {
        out = sign | 0x7F800000u | (mant << 13);
    }
    else
    {
        out = sign | ((exp - 15u + 127u) << 23) | (mant << 13);
    }
    float f = 0.0f;
    std::memcpy(&f, &out, sizeof(f));
    return f;
}

std::filesystem::path DetectDefaultTexturePack()
{
    const bool vk = GActiveRendererType == RendererType::Vulkan;
    const char* packName = vk ? "texturegen.vulkan.shaderpack" : "texturegen.shaderpack";
    std::vector<std::filesystem::path> candidates;
    std::error_code ec;
#if defined(_WIN32)
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD len = ::GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    if (len > 0 && len < sizeof(buf) / sizeof(buf[0]))
    {
        const std::filesystem::path exeDir = std::filesystem::path(buf).parent_path();
        candidates.push_back(exeDir / packName);
        candidates.push_back(exeDir.parent_path() / packName);
    }
#endif
    const std::filesystem::path cwd = std::filesystem::current_path(ec);
    if (!ec)
    {
        candidates.push_back(cwd / packName);
        candidates.push_back(cwd / "intermediate" / "windows" / (vk ? "Vulkan" : "") / "Debug" / "texturegen-assets" / "Debug" / packName);
    }
    for (const auto& c : candidates)
    {
        if (std::filesystem::exists(c, ec) && std::filesystem::is_regular_file(c, ec))
            return c;
    }
    return {};
}

nlohmann::json ResolveMaterialEntryJson(const nlohmann::json& entry, const ProceduralAssetLibrary* assets)
{
    if (entry.is_string() && assets)
    {
        if (const auto* named = assets->FindMaterial(entry.get<std::string>()))
            return named->definition;
    }
    return entry;
}

bool MergeProceduralMaterialDefs(const nlohmann::json& assetMaterials,
    const std::string& nodeMaterial,
    const nlohmann::json& nodeOverrides,
    const ProceduralAssetLibrary* assets,
    MeshGen::ProceduralMaterialSet& outSet,
    std::string& error)
{
    nlohmann::json merged = nlohmann::json::object();
    if (assetMaterials.is_object())
    {
        for (auto it = assetMaterials.begin(); it != assetMaterials.end(); ++it)
            merged[it.key()] = ResolveMaterialEntryJson(it.value(), assets);
    }
    if (!nodeMaterial.empty() && assets)
    {
        if (const auto* named = assets->FindMaterial(nodeMaterial))
            merged["default"] = named->definition;
    }
    if (nodeOverrides.is_object())
    {
        for (auto it = nodeOverrides.begin(); it != nodeOverrides.end(); ++it)
            merged[it.key()] = ResolveMaterialEntryJson(it.value(), assets);
    }
    return MeshGen::ParseProceduralMaterialSet(merged, outSet, error);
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

std::unique_ptr<Texture> UploadRgba8Mips(int w, int h, const std::uint8_t* rgba, bool srgb)
{
    Texture::Desc desc{};
    desc.nWidth = static_cast<uint>(w);
    desc.nHeight = static_cast<uint>(h);
    desc.nDepth = 1;
    desc.nMipLevels = 0; // Let backend build full mip chain.
    desc.nFormat = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
    const std::size_t rowBytes = static_cast<std::size_t>(w) * 4;
    const Texture::InitialData init{rgba, rowBytes * static_cast<std::size_t>(h), static_cast<uint>(rowBytes)};
    if (auto tex = GRenderDevice->CreateTexture2DMips(desc, &init, 1, true))
        return tex;
    return UploadRgba8(w, h, rgba, srgb);
}

std::unique_ptr<Texture> UploadSingleRgba8(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a, bool srgb)
{
    const std::array<std::uint8_t, 4> px{r, g, b, a};
    return UploadRgba8(1, 1, px.data(), srgb);
}

std::unique_ptr<Texture> UploadFlatNormal()
{
    // Standard UNORM tangent-space flat normal (0, 0, 1) -> (128, 128, 255).
    return UploadSingleRgba8(128, 128, 255, 255, false);
}

std::uint8_t SampleChannelNearest(const std::vector<std::uint8_t>& rgba, int w, int h, int x, int y, int outW, int outH, int ch)
{
    if (rgba.empty() || w <= 0 || h <= 0)
        return 255;
    const int sx = (std::min)(w - 1, (x * w) / (std::max)(1, outW));
    const int sy = (std::min)(h - 1, (y * h) / (std::max)(1, outH));
    return rgba[(static_cast<std::size_t>(sy) * w + sx) * 4 + static_cast<std::size_t>(ch)];
}

Vector4f BoundingSphereFromAabb(const AABB& box)
{
    if (box.vMin.x > box.vMax.x || box.vMin.y > box.vMax.y || box.vMin.z > box.vMax.z)
        return Vector4f(0.0f, 0.0f, 0.0f, 0.5f);
    const Vector3f center = (box.vMin + box.vMax) * 0.5f;
    const Vector3f halfExtents = (box.vMax - box.vMin) * 0.5f;
    return Vector4f(center.x, center.y, center.z, (std::max)(halfExtents.Length(), 1e-4f));
}

std::string LowerExtension(const std::filesystem::path& path)
{
    std::string ext = path.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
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
    ormMap = program->FindShaderResource(ShaderValueType::Texture2D, "OrmMap");
    emissiveMap = program->FindShaderResource(ShaderValueType::Texture2D, "EmissiveMap");
    alphaCutoff = program->Find(ShaderScope::Material, "AlphaCutoff");
    useMaterialFactors = program->Find(ShaderScope::Material, "UseMaterialFactors");
    metallicFactor = program->Find(ShaderScope::Material, "MetallicFactor");
    roughnessFactor = program->Find(ShaderScope::Material, "RoughnessFactor");
    baseColorFactor = program->Find(ShaderScope::Material, "BaseColorFactor");
    emissiveFactor = program->Find(ShaderScope::Material, "EmissiveFactor");
    disableShadowReceive = program->Find(ShaderScope::Material, "DisableShadowReceive");
    normalScale = program->Find(ShaderScope::Material, "NormalScale");
    occlusionStrength = program->Find(ShaderScope::Material, "OcclusionStrength");
    drawLodLevel = program->Find(ShaderScope::Material, "DrawLodLevel");
    baseSampler = program->FindShaderResource(ShaderValueType::Sampler, "BaseSampler");
    return true;
}

void SceneDynamicRenderer::PbrProgramState::Reset()
{
    program.reset();
}

bool SceneDynamicRenderer::DepthProgramState::Bind(const std::shared_ptr<const ShaderAsset>& asset,
    CVertexFactory& factory, std::string& error)
{
    Reset();
    if (!asset)
        return false;
    auto prog = std::make_unique<ShaderProgram>();
    if (!prog->Create(asset, error) || !prog->Prepare(factory))
    {
        if (error.empty())
            error = "Failed to prepare depth shader program.";
        return false;
    }
    view = prog->MakeParameters(ShaderScope::View);
    material = prog->MakeParameters(ShaderScope::Material);
    object = prog->MakeParameters(ShaderScope::Draw);
    viewProj = prog->Find(ShaderScope::View, "ShadowWorldToClip");
    world = prog->Find(ShaderScope::Draw, "World");
    program = std::move(prog);
    return static_cast<bool>(viewProj) && static_cast<bool>(world);
}

void SceneDynamicRenderer::DepthProgramState::Reset()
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

    if (depthShaderAsset_)
    {
        std::string depErr;
        if (!depthStandard_.Bind(depthShaderAsset_, vertexFactory_, depErr) && GLog)
            GLog->Warning("SceneDynamicRenderer: depth shader bind failed: %s", depErr.c_str());
    }
    else
    {
        depthStandard_.Reset();
    }

    if (depthInstancedShaderAsset_)
    {
        std::string depInstErr;
        if (!depthInstanced_.Bind(depthInstancedShaderAsset_, instancedVertexFactory_, depInstErr) && GLog)
            GLog->Warning("SceneDynamicRenderer: instanced depth shader bind failed: %s", depInstErr.c_str());
    }
    else
    {
        depthInstanced_.Reset();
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

    std::string depthErr;
    depthShaderAsset_ = assets.Load(DirectionalShadowPass::CasterShaderId, depthErr);
    std::string depthInstErr;
    depthInstancedShaderAsset_ = assets.Load(DirectionalShadowPass::InstancedCasterShaderId, depthInstErr);

    if (!BindProgramHandles(error))
    {
        shaderAsset_.reset();
        instancedShaderAsset_.reset();
        depthShaderAsset_.reset();
        depthInstancedShaderAsset_.reset();
        return false;
    }

    std::string gpuErr;
    if (!gpuDriven_.Initialize(assets, gpuErr) && GLog)
        GLog->Info("SceneDynamicRenderer: GPU-driven culling unavailable (using CPU fallback): %s", gpuErr.c_str());

    initialized_ = true;
    return true;
}

void SceneDynamicRenderer::Reset()
{
    gpuDriven_.Reset();
    meshCache_.clear();
    failedGltfCache_.clear();
    failedProceduralCache_.clear();
    failedCatalogCache_.clear();
    instanceCache_.clear();
    ResetOwnedTextureGenerator();
    externalTextureGen_ = nullptr;
    textureGenWarned_ = false;
    whiteTex_.reset();
    blackTex_.reset();
    flatNormalTex_.reset();
    textureCache_.Clear();
    standard_.Reset();
    instanced_.Reset();
    depthStandard_.Reset();
    depthInstanced_.Reset();
    shaderAsset_.reset();
    instancedShaderAsset_.reset();
    depthShaderAsset_.reset();
    depthInstancedShaderAsset_.reset();
    initialized_ = false;
    deviceGeneration_ = 0;
}

void SceneDynamicRenderer::ResetOwnedTextureGenerator()
{
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
    ownedTextureGen_.reset();
#endif
}

void SceneDynamicRenderer::SetTextureGenerator(TextureGenerator* external)
{
    externalTextureGen_ = external;
    textureGenWarned_ = false;
}

void SceneDynamicRenderer::SetTexturePackPath(const std::filesystem::path& packPath)
{
    texturePackPath_ = packPath;
    ResetOwnedTextureGenerator();
    textureGenWarned_ = false;
}

bool SceneDynamicRenderer::HasTextureGenerator() const
{
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
    if (externalTextureGen_ || ownedTextureGen_)
        return true;
    return GRenderDevice && GRenderDevice->SupportsCompute() &&
        (!texturePackPath_.empty() || !DetectDefaultTexturePack().empty());
#else
    return false;
#endif
}

TextureGenerator* SceneDynamicRenderer::ResolveTextureGenerator()
{
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
    if (!GRenderDevice || !GRenderDevice->SupportsCompute())
        return nullptr;
    if (externalTextureGen_)
        return externalTextureGen_;
    if (ownedTextureGen_)
        return ownedTextureGen_.get();
    const std::filesystem::path pack = !texturePackPath_.empty() ? texturePackPath_ : DetectDefaultTexturePack();
    if (pack.empty())
    {
        if (!textureGenWarned_ && GLog)
        {
            GLog->Warning("SceneDynamicRenderer: texturegen shaderpack not found; procedural materials fall back to scalar factors.");
            textureGenWarned_ = true;
        }
        return nullptr;
    }
    try
    {
        ownedTextureGen_ = std::make_unique<TextureGenerator>(pack);
        return ownedTextureGen_.get();
    }
    catch (const std::exception& e)
    {
        if (!textureGenWarned_ && GLog)
        {
            GLog->Warning("SceneDynamicRenderer: failed to init TextureGenerator (%s); using scalar fallback.", e.what());
            textureGenWarned_ = true;
        }
        return nullptr;
    }
#else
    (void)kHasGpuTextureGen;
    return nullptr;
#endif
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
        failedProceduralCache_.clear();
        failedCatalogCache_.clear();
        instanceCache_.clear();
        textureCache_.Clear();
        ResetOwnedTextureGenerator();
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
    const std::uint64_t rev = instances.GenerationToken();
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

std::string SceneDynamicRenderer::BuildPrimitiveKey(const ModelComponent& model,
    const ProceduralAssetLibrary* assets) const
{
    std::ostringstream ss;
    ss << "prim:" << static_cast<int>(model.primitiveKind_) << ':'
       << model.primitiveSize_.x << ',' << model.primitiveSize_.y << ',' << model.primitiveSize_.z
       << ':' << model.primitiveSegments_;
    if (!model.proceduralMaterial_.empty())
    {
        ss << ":pm=" << model.proceduralMaterial_;
        if (assets)
        {
            if (const auto* mat = assets->FindMaterial(model.proceduralMaterial_))
                ss << '@' << mat->revision;
        }
    }
    return ss.str();
}

std::string SceneDynamicRenderer::BuildProceduralKey(const ModelComponent& model,
    const ProceduralAssetLibrary* assets) const
{
    if (model.prefabGeometry_)
        return model.proceduralAsset_;
    std::ostringstream ss;
    ss << "proc:" << model.proceduralAsset_;
    if (assets)
    {
        if (const auto* meshAsset = assets->FindMesh(model.proceduralAsset_))
            ss << "@a" << meshAsset->revision;
        ss << "@l" << assets->Revision();
    }
    if (!model.proceduralAsset_.empty())
    {
        std::error_code ec;
        const std::filesystem::path fp = std::filesystem::u8path(model.proceduralAsset_);
        if (std::filesystem::exists(fp, ec) && std::filesystem::is_regular_file(fp, ec))
        {
            ss << "@f" << std::filesystem::file_size(fp, ec) << '_'
               << static_cast<std::int64_t>(std::filesystem::last_write_time(fp, ec).time_since_epoch().count());
        }
    }
    const std::string pStr = model.proceduralParams_.dump();
    const std::string oStr = model.proceduralMaterialOverrides_.dump();
    ss << ':' << HashString64(pStr) << ':' << model.proceduralMaterial_ << ':' << HashString64(oStr);
    return ss.str();
}

bool SceneDynamicRenderer::BuildProceduralGpuMaterials(GpuMeshEntry& entry,
    const std::vector<std::string>& slotNames,
    const MeshGen::ProceduralMaterialSet& matSet,
    std::string& error)
{
    using nlohmann::json;
    auto status = std::make_shared<MaterialTextureStatus>();
    auto generateChannel = [&](json& slotInfo, const char* channel, const char* fallback,
        const std::optional<MeshGen::ProceduralTextureChannel>& ch) -> Texture* {
        if (!ch)
            return nullptr;
        auto& info = slotInfo["channels"][channel];
        info = {{"source", ch->sourceLabel}, {"graph_node", ch->graph.OutputName()},
            {"width", ch->width}, {"height", ch->height}, {"seed", ch->seed}, {"tileable", ch->tileable},
            {"format", ch->format == TextureOutput::RGBA16F ? "rgba16f" : "rgba8"},
            {"estimated_dispatches", ch->graph.Validate(ch->tileable)}};
        ++status->channels;
        try
        {
            const auto inputs = ch->graph.RequiredInputs();
            if (!inputs.empty())
            {
                info["missing_inputs"] = inputs;
                throw std::invalid_argument("Missing external 2D texture inputs: " + json(inputs).dump());
            }
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
            TextureGenerator* texGen = ResolveTextureGenerator();
            if (!texGen)
                throw std::runtime_error("TextureGen unavailable. Check compute support and the texturegen shaderpack.");
            TextureGenParams tp;
            tp.width = ch->width;
            tp.height = ch->height;
            tp.seed = ch->seed;
            tp.tileable = ch->tileable;
            tp.format = ch->format;
            auto tex = texGen->Generate(ch->graph, tp);
            if (!tex)
                throw std::runtime_error("TextureGen returned no output.");
            const auto stats = texGen->LastStats();
            AddGenerationStats(info, stats);
            info["status"] = stats.cacheHit ? "cached" : "generated";
            status->dispatches += stats.dispatches;
            status->cacheHits += stats.cacheHit ? 1u : 0u;
            Texture* raw = tex.get();
            entry.sharedTextures.push_back(std::move(tex));
            return raw;
#else
            throw std::runtime_error("TextureGen unavailable on this platform.");
#endif
        }
        catch (const std::exception& e)
        {
            ++status->failed;
            info["status"] = "fallback";
            info["fallback"] = fallback;
            info["error"] = e.what();
            AddGenerationStats(info, {});
            if (status->firstError.empty())
                status->firstError = slotInfo.at("slot").get<std::string>() + "." + channel + ": " + e.what();
            if (error.empty())
                error = std::string("TextureGen failed: ") + e.what();
            if (GLog)
                GLog->Warning("SceneDynamicRenderer: procedural texture '%s' failed: %s", ch->sourceLabel.c_str(), e.what());
            return nullptr;
        }
    };

    entry.materials.clear();
    entry.materials.reserve(slotNames.size());
    std::unordered_map<std::string, std::size_t> processedSlots;
    for (const auto& slot : slotNames)
    {
        // Repeated submeshes sharing one slot use a single GPU generation and status record.
        const auto [existing, first] = processedSlots.emplace(slot, entry.materials.size());
        if (!first)
        {
            entry.materials.push_back(entry.materials[existing->second]);
            continue;
        }
        GpuMaterial gm;
        const auto* desc = matSet.Find(slot);
        if (!desc && slot != "default")
            desc = matSet.Find("default");
        json slotInfo = {{"slot", slot}, {"channels", json::object()}};
        if (desc)
        {
            slotInfo["material"] = desc->name;
            gm.baseColorFactor = Vector4f(
                SrgbToLinear(desc->baseColor.x),
                SrgbToLinear(desc->baseColor.y),
                SrgbToLinear(desc->baseColor.z),
                std::clamp(desc->baseColor.w, 0.0f, 1.0f));
            gm.metallicFactor = std::clamp(desc->metallic, 0.0f, 1.0f);
            gm.roughnessFactor = std::clamp(desc->roughness, 0.04f, 1.0f);
            if (desc->emissive.LengthSQ() > 1e-6f)
            {
                gm.emissiveFactor = Vector3f(
                    SrgbToLinearHdr(desc->emissive.x),
                    SrgbToLinearHdr(desc->emissive.y),
                    SrgbToLinearHdr(desc->emissive.z));
            }
            gm.alphaCutoff = desc->alphaCutoff;
            Texture* baseRaw = generateChannel(slotInfo, "base_color", "white", desc->baseColorTex);
            gm.normal = generateChannel(slotInfo, "normal", "flat_normal", desc->normalTex);
            Texture* roughRaw = generateChannel(slotInfo, "roughness", "white", desc->roughnessTex);
            Texture* metalRaw = generateChannel(slotInfo, "metallic", "white", desc->metallicTex);
            Texture* aoRaw = generateChannel(slotInfo, "ao", "white", desc->aoTex);
            gm.emissive = generateChannel(slotInfo, "emissive",
                gm.emissiveFactor.LengthSQ() > 1e-6f ? "white" : "black", desc->emissiveTex);
            Texture* opRaw = generateChannel(slotInfo, "opacity", "white", desc->opacityTex);

            gm.base = baseRaw;
            gm.orm = nullptr;
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
            // Pack procedural AO (R), Roughness (G), Metallic (B) into one unified OrmMap.
            if (aoRaw || roughRaw || metalRaw)
            {
                std::vector<std::uint8_t> aoBytes, roughBytes, metalBytes;
                int aw = 0, ah = 0, rw = 0, rh = 0, mw = 0, mh = 0;
                int outW = 1, outH = 1;
                if (aoRaw)
                {
                    aw = static_cast<int>(aoRaw->GetDesc().nWidth);
                    ah = static_cast<int>(aoRaw->GetDesc().nHeight);
                    aoBytes = ReadGeneratedTexture(*aoRaw);
                    outW = (std::max)(outW, aw);
                    outH = (std::max)(outH, ah);
                }
                if (roughRaw)
                {
                    rw = static_cast<int>(roughRaw->GetDesc().nWidth);
                    rh = static_cast<int>(roughRaw->GetDesc().nHeight);
                    roughBytes = ReadGeneratedTexture(*roughRaw);
                    outW = (std::max)(outW, rw);
                    outH = (std::max)(outH, rh);
                }
                if (metalRaw)
                {
                    mw = static_cast<int>(metalRaw->GetDesc().nWidth);
                    mh = static_cast<int>(metalRaw->GetDesc().nHeight);
                    metalBytes = ReadGeneratedTexture(*metalRaw);
                    outW = (std::max)(outW, mw);
                    outH = (std::max)(outH, mh);
                }
                std::vector<std::uint8_t> orm(static_cast<std::size_t>(outW) * outH * 4, 255);
                for (int y = 0; y < outH; ++y)
                {
                    for (int x = 0; x < outW; ++x)
                    {
                        const std::size_t dst = (static_cast<std::size_t>(y) * outW + x) * 4;
                        orm[dst + 0] = aoRaw ? SampleChannelNearest(aoBytes, aw, ah, x, y, outW, outH, 0) : 255;
                        orm[dst + 1] = roughRaw ? SampleChannelNearest(roughBytes, rw, rh, x, y, outW, outH, 0) : 255;
                        orm[dst + 2] = metalRaw ? SampleChannelNearest(metalBytes, mw, mh, x, y, outW, outH, 0) : 255;
                        orm[dst + 3] = 255;
                    }
                }
                if (auto packedOrm = UploadRgba8Mips(outW, outH, orm.data(), false))
                {
                    gm.orm = packedOrm.get();
                    entry.ownedTextures.push_back(std::move(packedOrm));
                }
            }
            // Merge procedural opacity mask into BaseTexture.a.
            if (opRaw)
            {
                const int ow = static_cast<int>(opRaw->GetDesc().nWidth);
                const int oh = static_cast<int>(opRaw->GetDesc().nHeight);
                const auto opBytes = ReadGeneratedTexture(*opRaw);
                std::vector<std::uint8_t> baseBytes;
                int bw = ow, bh = oh;
                if (baseRaw)
                {
                    bw = static_cast<int>(baseRaw->GetDesc().nWidth);
                    bh = static_cast<int>(baseRaw->GetDesc().nHeight);
                    baseBytes = ReadGeneratedTexture(*baseRaw);
                }
                const int outW = (std::max)(bw, ow);
                const int outH = (std::max)(bh, oh);
                std::vector<std::uint8_t> merged(static_cast<std::size_t>(outW) * outH * 4, 255);
                for (int y = 0; y < outH; ++y)
                {
                    for (int x = 0; x < outW; ++x)
                    {
                        const std::size_t dst = (static_cast<std::size_t>(y) * outW + x) * 4;
                        if (baseRaw)
                        {
                            merged[dst + 0] = SampleChannelNearest(baseBytes, bw, bh, x, y, outW, outH, 0);
                            merged[dst + 1] = SampleChannelNearest(baseBytes, bw, bh, x, y, outW, outH, 1);
                            merged[dst + 2] = SampleChannelNearest(baseBytes, bw, bh, x, y, outW, outH, 2);
                        }
                        merged[dst + 3] = SampleChannelNearest(opBytes, ow, oh, x, y, outW, outH, 0);
                    }
                }
                if (auto mergedBase = UploadRgba8Mips(outW, outH, merged.data(), false))
                {
                    gm.base = mergedBase.get();
                    entry.ownedTextures.push_back(std::move(mergedBase));
                }
            }
#else
            (void)opRaw;
            (void)aoRaw;
            gm.orm = roughRaw ? roughRaw : metalRaw;
#endif
        }
        else if (!matSet.slots.empty())
        {
            const auto reason = "No matching material or default for slot: " + slot;
            slotInfo["error"] = reason;
            if (status->firstError.empty())
                status->firstError = reason;
        }
        status->slots.push_back(std::move(slotInfo));
        entry.materials.push_back(gm);
    }
    if (!matSet.slots.empty())
        entry.textureStatus = std::move(status);
    return true;
}

bool SceneDynamicRenderer::PreviewTexture(const nlohmann::json& request, nlohmann::json& result, std::string& error)
{
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
    using nlohmann::json;
    try
    {
        const auto preview = MeshGen::ParseTexturePreview(request);
        const auto& p = preview.params;
        const auto& graph = preview.graph;
        const auto inputs = graph.RequiredInputs();
        if (!inputs.empty())
            throw std::invalid_argument("Missing external 2D texture inputs: " + json(inputs).dump());
        auto* generator = ResolveTextureGenerator();
        if (!generator)
            throw std::runtime_error("TextureGen unavailable. Check compute support and the texturegen shaderpack.");
        const auto texture = generator->Generate(graph, p);
        if (!texture)
            throw std::runtime_error("TextureGen returned no output.");
        const bool signedNormal = graph.IsSignedNormalOutput();
        const bool srgb = preview.channel == "auto" && !signedNormal && !graph.IsScalarOutput();
        const auto raw = ReadGeneratedTexture(*texture);
        if (raw.size() != static_cast<std::size_t>(p.width) * p.height * (signedNormal ? 8 : 4))
            throw std::runtime_error("Unexpected TextureGen readback format.");
        result = {{"width", p.width}, {"height", p.height}, {"graph_node", graph.OutputName()},
            {"channel", preview.channel}, {"seed", p.seed}, {"tileable", p.tileable},
            {"format", signedNormal ? "rgba16f" : "rgba8"}, {"estimated_dispatches", graph.Validate(p.tileable)}};
        AddGenerationStats(result, generator->LastStats());
        auto pixel = [&](std::size_t index) {
            std::array<float, 4> color{};
            if (signedNormal)
            {
                std::uint16_t half[4]{};
                std::memcpy(half, raw.data() + index * 8, 8);
                for (int i = 0; i < 4; ++i)
                    color[i] = HalfToFloat(half[i]);
            }
            else
            {
                for (int i = 0; i < 4; ++i)
                    color[i] = raw[index * 4 + i] / 255.0f;
            }
            return color;
        };
        // UV samples are nearest texels of the actual GPU output, before display conversion.
        for (const auto& [u, v] : preview.uv)
        {
            const auto x = (std::min)(static_cast<unsigned>(u * p.width), p.width - 1);
            const auto y = (std::min)(static_cast<unsigned>(v * p.height), p.height - 1);
            result["samples"].push_back({{"uv", {u, v}}, {"pixel", {x, y}}, {"rgba", pixel(y * p.width + x)}});
        }
        if (!preview.path.empty())
        {
            std::vector<std::uint8_t> rgba(static_cast<std::size_t>(p.width) * p.height * 4);
            const auto component = std::string("rgba").find(preview.channel);
            for (std::size_t i = 0; i < rgba.size() / 4; ++i)
            {
                auto c = pixel(i);
                for (int k = 0; k < 3; ++k)
                    c[k] = signedNormal ? c[k] * 0.5f + 0.5f : (srgb ? LinearToSrgb(c[k]) : c[k]);
                if (preview.channel.size() == 1)
                    c[0] = c[1] = c[2] = c[component];
                if (preview.channel != "rgba" && preview.channel != "auto")
                    c[3] = 1.0f;
                for (int k = 0; k < 4; ++k)
                    rgba[i * 4 + k] = static_cast<std::uint8_t>(std::lround(std::clamp(c[k], 0.0f, 1.0f) * 255.0f));
            }
            std::vector<std::uint8_t> png;
            if (!MeshGen::EncodeRgba8Png(static_cast<int>(p.width), static_cast<int>(p.height), rgba.data(), png, error))
                return false;
            if (preview.path.has_parent_path())
                std::filesystem::create_directories(preview.path.parent_path());
            std::ofstream out(preview.path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
            out.close();
            if (!out)
                throw std::runtime_error("Cannot write texture preview: " + preview.path.u8string());
            result["path"] = preview.path.u8string();
            result["png_bytes"] = png.size();
            result["encoding"] = signedNormal ? "normal_unorm" : (srgb ? "srgb" : "linear");
        }
        return true;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return false;
    }
#else
    (void)request;
    (void)result;
    error = "GPU TextureGen preview unavailable on this platform.";
    return false;
#endif
}

bool SceneDynamicRenderer::BakeProceduralMaterialImages(
    const MeshGen::ProceduralMaterialSet& materials,
    std::unordered_map<std::string, MeshGen::BakedMaterialImages>& outImages,
    std::string& error)
{
    outImages.clear();
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
    TextureGenerator* texGen = ResolveTextureGenerator();
    if (!texGen || !GRenderDevice)
    {
        error = "TextureGenerator unavailable for baking procedural textures.";
        return false;
    }

    auto readTex = [&](const MeshGen::ProceduralTextureChannel& ch, std::vector<std::uint8_t>& outBytes,
        int& outW, int& outH, Surface::Format& outFmt) -> bool {
        try
        {
            TextureGenParams tp;
            tp.width = ch.width;
            tp.height = ch.height;
            tp.seed = ch.seed;
            tp.tileable = ch.tileable;
            tp.format = ch.format;
            auto tex = texGen->Generate(ch.graph, tp);
            if (!tex)
            {
                error = "TextureGen returned null texture for " + ch.sourceLabel;
                return false;
            }
            const auto& d = tex->GetDesc();
            outW = static_cast<int>(d.nWidth);
            outH = static_cast<int>(d.nHeight);
            outFmt = d.nFormat;
            outBytes = ReadGeneratedTexture(*tex);
            return true;
        }
        catch (const std::exception& e)
        {
            error = e.what();
            return false;
        }
    };

    for (const auto& [slotName, desc] : materials.slots)
    {
        MeshGen::BakedMaterialImages baked;
        if (desc.baseColorTex)
        {
            std::vector<std::uint8_t> raw; int w = 0, h = 0; Surface::Format fmt{};
            if (!readTex(*desc.baseColorTex, raw, w, h, fmt)) return false;
            MeshGen::BakedTextureImage img{w, h, std::move(raw)};
            for (std::size_t i = 0; i < img.rgba.size(); i += 4)
            {
                img.rgba[i + 0] = static_cast<std::uint8_t>(std::lround(LinearToSrgb(img.rgba[i + 0] / 255.0f) * 255.0f));
                img.rgba[i + 1] = static_cast<std::uint8_t>(std::lround(LinearToSrgb(img.rgba[i + 1] / 255.0f) * 255.0f));
                img.rgba[i + 2] = static_cast<std::uint8_t>(std::lround(LinearToSrgb(img.rgba[i + 2] / 255.0f) * 255.0f));
            }
            baked.baseColorSrgb = std::move(img);
        }
        if (desc.emissiveTex)
        {
            std::vector<std::uint8_t> raw; int w = 0, h = 0; Surface::Format fmt{};
            if (!readTex(*desc.emissiveTex, raw, w, h, fmt)) return false;
            MeshGen::BakedTextureImage img{w, h, std::vector<std::uint8_t>(static_cast<std::size_t>(w) * h * 4, 255)};
            if (fmt == Surface::FMT_A16B16G16R16F)
            {
                for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i)
                {
                    std::uint16_t px[4]{};
                    std::memcpy(px, raw.data() + i * 8, 8);
                    img.rgba[i * 4 + 0] = static_cast<std::uint8_t>(std::lround(LinearToSrgb(HalfToFloat(px[0])) * 255.0f));
                    img.rgba[i * 4 + 1] = static_cast<std::uint8_t>(std::lround(LinearToSrgb(HalfToFloat(px[1])) * 255.0f));
                    img.rgba[i * 4 + 2] = static_cast<std::uint8_t>(std::lround(LinearToSrgb(HalfToFloat(px[2])) * 255.0f));
                }
            }
            baked.emissiveSrgb = std::move(img);
        }
        if (desc.normalTex)
        {
            std::vector<std::uint8_t> raw; int w = 0, h = 0; Surface::Format fmt{};
            if (!readTex(*desc.normalTex, raw, w, h, fmt)) return false;
            MeshGen::BakedTextureImage img{w, h, std::vector<std::uint8_t>(static_cast<std::size_t>(w) * h * 4, 255)};
            if (fmt == Surface::FMT_A16B16G16R16F)
            {
                for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i)
                {
                    std::uint16_t px[4]{};
                    std::memcpy(px, raw.data() + i * 8, 8);
                    float nx = HalfToFloat(px[0]);
                    float ny = -HalfToFloat(px[1]); // Flip Y to match glTF tangent convention.
                    float nz = HalfToFloat(px[2]);
                    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                    if (len > 1e-6f) { nx /= len; ny /= len; nz /= len; }
                    else { nx = 0.0f; ny = 0.0f; nz = 1.0f; }
                    img.rgba[i * 4 + 0] = static_cast<std::uint8_t>(std::lround(std::clamp(nx * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
                    img.rgba[i * 4 + 1] = static_cast<std::uint8_t>(std::lround(std::clamp(ny * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
                    img.rgba[i * 4 + 2] = static_cast<std::uint8_t>(std::lround(std::clamp(nz * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
                }
            }
            else
            {
                // Flip tangent Y from Aurora convention (tangent_unorm) to glTF convention.
                img.rgba = std::move(raw);
                for (std::size_t i = 0; i + 3 < img.rgba.size(); i += 4)
                    img.rgba[i + 1] = static_cast<std::uint8_t>(255u - img.rgba[i + 1]);
            }
            baked.normalUnorm = std::move(img);
        }
        if (desc.roughnessTex || desc.metallicTex)
        {
            std::vector<std::uint8_t> rRaw, mRaw;
            int rw = 0, rh = 0, mw = 0, mh = 0;
            Surface::Format rf{}, mf{};
            if (desc.roughnessTex && !readTex(*desc.roughnessTex, rRaw, rw, rh, rf)) return false;
            if (desc.metallicTex && !readTex(*desc.metallicTex, mRaw, mw, mh, mf)) return false;
            const int w = desc.roughnessTex ? rw : mw;
            const int h = desc.roughnessTex ? rh : mh;
            MeshGen::BakedTextureImage mr{w, h, std::vector<std::uint8_t>(static_cast<std::size_t>(w) * h * 4, 255)};
            for (int y = 0; y < h; ++y)
            {
                for (int x = 0; x < w; ++x)
                {
                    const std::size_t dst = (static_cast<std::size_t>(y) * w + x) * 4;
                    const std::uint8_t rVal = desc.roughnessTex
                        ? rRaw[(static_cast<std::size_t>(y * rh / h) * rw + (x * rw / w)) * 4]
                        : static_cast<std::uint8_t>(std::lround(std::clamp(desc.roughness, 0.0f, 1.0f) * 255.0f));
                    const std::uint8_t mVal = desc.metallicTex
                        ? mRaw[(static_cast<std::size_t>(y * mh / h) * mw + (x * mw / w)) * 4]
                        : static_cast<std::uint8_t>(std::lround(std::clamp(desc.metallic, 0.0f, 1.0f) * 255.0f));
                    mr.rgba[dst + 0] = 255;
                    mr.rgba[dst + 1] = rVal;
                    mr.rgba[dst + 2] = mVal;
                    mr.rgba[dst + 3] = 255;
                }
            }
            baked.metallicRoughness = std::move(mr);
        }
        if (desc.aoTex)
        {
            std::vector<std::uint8_t> raw; int w = 0, h = 0; Surface::Format fmt{};
            if (!readTex(*desc.aoTex, raw, w, h, fmt)) return false;
            baked.occlusion = MeshGen::BakedTextureImage{w, h, std::move(raw)};
        }
        outImages.emplace(slotName, std::move(baked));
    }
    return true;
#else
    (void)materials;
    error = "GPU TextureGenerator baking unavailable on this platform.";
    return false;
#endif
}

SceneDynamicRenderer::GpuMeshEntry* SceneDynamicRenderer::GetOrCreatePrimitive(
    const ModelComponent& model, const ProceduralAssetLibrary* assets, std::string& error)
{
    const std::string key = BuildPrimitiveKey(model, assets);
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
    entry.boundingSphere = BoundingSphereFromAabb(data.bounds);
    entry.vertexCount = data.vertices.size();
    entry.triangleCount = data.indices.size() / 3;
    int matIdx = -1;
    if (!model.proceduralMaterial_.empty() && assets)
    {
        if (const auto* matAsset = assets->FindMaterial(model.proceduralMaterial_))
        {
            MeshGen::ProceduralMaterialSet matSet;
            std::string matErr;
            if (MeshGen::ParseProceduralMaterial("default", matAsset->definition, matSet.slots["default"], matErr))
            {
                BuildProceduralGpuMaterials(entry, {"default"}, matSet, matErr);
                if (!entry.materials.empty())
                    matIdx = 0;
            }
            else
            {
                entry.textureStatus = MaterialError(matErr);
                if (error.empty()) error = matErr;
            }
        }
        else
            entry.textureStatus = MaterialError("Unknown procedural material: " + model.proceduralMaterial_);
    }
    entry.subMeshes.push_back(GpuSubMesh{0, 0, static_cast<std::uint32_t>(data.indices.size()), matIdx});
    entry.lods.push_back(GpuLodLevel{0u, 1u, 1.0f});
    entry.lastUseFrame = frameCounter_;
    auto [it, _] = meshCache_.emplace(key, std::move(entry));
    return &it->second;
}

SceneDynamicRenderer::GpuMeshEntry* SceneDynamicRenderer::GetOrCreateProcedural(
    const ModelComponent& model, const ProceduralAssetLibrary* assets, std::string& error)
{
    if (model.proceduralAsset_.empty())
        return nullptr;
    // Named bindings have monotone revisions within a live scene library. The mesh cache
    // key stays stable across edits to those materials, so retain vertex and index buffers.
    std::uint64_t materialRevision = 0;
    if (model.prefabGeometry_ && assets)
        for (const auto& slot : model.prefabGeometry_->materials)
            if (slot.is_string())
                if (const auto* mat = assets->FindMaterial(slot.get_ref<const std::string&>()))
                    materialRevision = (std::max)(materialRevision, mat->revision);

    auto bindMaterials =
        [&](GpuMeshEntry& entry, const nlohmann::json& assetMaterials, const std::vector<std::string>& slotNames)
    {
        entry.prefabMaterialRevision = materialRevision;
        MeshGen::ProceduralMaterialSet matSet;
        std::string matErr;
        if (MergeProceduralMaterialDefs(assetMaterials, model.proceduralMaterial_, model.proceduralMaterialOverrides_,
                                        assets, matSet, matErr))
        {
            BuildProceduralGpuMaterials(entry, slotNames, matSet, matErr);
            if (!model.proceduralMaterial_.empty() && (!assets || !assets->FindMaterial(model.proceduralMaterial_)))
                entry.textureStatus =
                    MaterialError("Unknown procedural material: " + model.proceduralMaterial_, entry.textureStatus);
        }
        else if (!matErr.empty())
        {
            entry.textureStatus = MaterialError(matErr);
            if (error.empty())
                error = matErr;
            if (GLog)
                GLog->Warning("SceneDynamicRenderer: procedural material parse failed for '%s': %s",
                              model.proceduralAsset_.c_str(), matErr.c_str());
        }
    };

    const std::string key = BuildProceduralKey(model, assets);
    if (const auto it = meshCache_.find(key); it != meshCache_.end())
    {
        auto& cached = it->second;
        if (model.prefabGeometry_ && cached.prefabMaterialRevision != materialRevision)
        {
            std::vector<std::string> slots;
            for (const auto& level : model.prefabGeometry_->levels)
                for (const auto& part : level.mesh.subMeshes)
                    slots.push_back(part.materialSlot);
            cached.materials.clear();
            cached.sharedTextures.clear();
            cached.ownedTextures.clear();
            cached.textureStatus.reset();
            bindMaterials(cached, model.prefabGeometry_->materials, slots);
        }
        cached.lastUseFrame = frameCounter_;
        return &cached;
    }
    if (const auto fit = failedProceduralCache_.find(key);
        fit != failedProceduralCache_.end() && fit->second == model.geometryRevision_)
        return nullptr;

    MeshGen::MeshGraph graph;
    nlohmann::json assetMaterials = nlohmann::json::object();
    if (model.prefabGeometry_)
        assetMaterials = model.prefabGeometry_->materials;
    else if (const auto* named = assets ? assets->FindMesh(model.proceduralAsset_) : nullptr)
    {
        if (!MeshGen::MeshGraph::FromJson(named->meshGraph, graph, error))
        {
            failedProceduralCache_[key] = model.geometryRevision_;
            return nullptr;
        }
        assetMaterials = named->materials;
    }
    else
    {
        const std::filesystem::path filePath = std::filesystem::u8path(model.proceduralAsset_);
        std::ifstream in(filePath, std::ios::binary);
        if (!in)
        {
            error = "Procedural mesh asset not found: " + model.proceduralAsset_;
            failedProceduralCache_[key] = model.geometryRevision_;
            return nullptr;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        try
        {
            const nlohmann::json doc = nlohmann::json::parse(ss.str());
            if (!MeshGen::MeshGraph::FromJson(doc, graph, error))
            {
                failedProceduralCache_[key] = model.geometryRevision_;
                return nullptr;
            }
            if (doc.contains("materials") && doc["materials"].is_object())
                assetMaterials = doc["materials"];
        }
        catch (const std::exception& e)
        {
            error = "Failed parsing procedural mesh file: " + std::string(e.what());
            failedProceduralCache_[key] = model.geometryRevision_;
            return nullptr;
        }
    }

    GpuMeshEntry entry;
    entry.lastUseFrame = frameCounter_;
    std::vector<std::string> slotNames;
    std::vector<GltfStaticVertex> vertices;
    std::vector<std::uint32_t> indices;
    auto append = [&](const MeshGen::ProceduralModelData& data, float threshold)
    {
        if (entry.lods.empty())
        {
            entry.vertexCount = data.vertices.size();
            entry.triangleCount = data.indices.size() / 3;
        }
        entry.bounds.Merge(data.bounds);
        entry.lods.push_back(GpuLodLevel{static_cast<std::uint32_t>(entry.subMeshes.size()),
                                         static_cast<std::uint32_t>(data.subMeshes.size()), threshold});
        for (const auto& sm : data.subMeshes)
        {
            entry.subMeshes.push_back(GpuSubMesh{static_cast<std::int32_t>(vertices.size()),
                                                 static_cast<std::uint32_t>(indices.size()) + sm.firstIndex,
                                                 sm.indexCount, static_cast<int>(slotNames.size())});
            slotNames.push_back(sm.materialSlot);
        }
    };
    if (model.prefabGeometry_)
    {
        for (const auto& level : model.prefabGeometry_->levels)
        {
            append(level.mesh, level.threshold);
            vertices.insert(vertices.end(), level.mesh.vertices.begin(), level.mesh.vertices.end());
            indices.insert(indices.end(), level.mesh.indices.begin(), level.mesh.indices.end());
        }
    }
    else
    {
        MeshGen::ProceduralModelData data;
        if (!graph.Evaluate(data, error, model.proceduralParams_))
        {
            failedProceduralCache_[key] = model.geometryRevision_;
            return nullptr;
        }
        append(data, 1.0f);
        vertices = std::move(data.vertices);
        indices = std::move(data.indices);
    }
    auto buffer = BuildGpuBuffer(vertices, indices, vertexFactory_);
    if (!buffer)
    {
        error = "Failed to build GPU buffer for procedural model: " + model.proceduralAsset_;
        failedProceduralCache_[key] = model.geometryRevision_;
        return nullptr;
    }
    failedProceduralCache_.erase(key);

    entry.buffer = std::move(buffer);
    entry.boundingSphere = BoundingSphereFromAabb(entry.bounds);

    bindMaterials(entry, assetMaterials, slotNames);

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
    entry.boundingSphere = BoundingSphereFromAabb(scene.bounds);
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
        auto tex = UploadRgba8Mips(img.width, img.height, img.rgba.data(), srgb);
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
        gm.normalScale = mat.normalScale;
        gm.occlusionStrength = mat.occlusionStrength;
        gm.doubleSided = mat.doubleSided;
        gm.base = getImg(mat.baseColorImage, true);
        gm.normal = getImg(mat.normalImage, false);

        // Unified ORM packing: R = AO, G = Roughness, B = Metallic (matches glTF channel layout).
        const bool hasAo = mat.occlusionImage >= 0 && static_cast<std::size_t>(mat.occlusionImage) < scene.images.size() &&
            scene.images[mat.occlusionImage].width > 0 && scene.images[mat.occlusionImage].height > 0 &&
            !scene.images[mat.occlusionImage].rgba.empty();
        const bool hasMr = mat.metallicRoughnessImage >= 0 &&
            static_cast<std::size_t>(mat.metallicRoughnessImage) < scene.images.size() &&
            scene.images[mat.metallicRoughnessImage].width > 0 && scene.images[mat.metallicRoughnessImage].height > 0 &&
            !scene.images[mat.metallicRoughnessImage].rgba.empty();
        if (hasAo && !hasMr)
        {
            // glTF stores occlusion in R; if no MR map exists, upload AO directly and force G=255, B=255.
            const auto& aoImg = scene.images[mat.occlusionImage];
            const std::size_t pixels = static_cast<std::size_t>(aoImg.width) * aoImg.height;
            std::vector<std::uint8_t> orm(pixels * 4, 255);
            for (std::size_t i = 0; i < pixels; ++i)
                orm[i * 4 + 0] = aoImg.rgba[i * 4 + 0];
            if (auto tex = UploadRgba8Mips(aoImg.width, aoImg.height, orm.data(), false))
            {
                gm.orm = tex.get();
                entry.ownedTextures.push_back(std::move(tex));
            }
        }
        else if (hasMr)
        {
            const auto& mrImg = scene.images[mat.metallicRoughnessImage];
            const int outW = hasAo ? (std::max)(mrImg.width, scene.images[mat.occlusionImage].width) : mrImg.width;
            const int outH = hasAo ? (std::max)(mrImg.height, scene.images[mat.occlusionImage].height) : mrImg.height;
            const std::size_t pixels = static_cast<std::size_t>(outW) * outH;
            std::vector<std::uint8_t> orm(pixels * 4, 255);
            for (int y = 0; y < outH; ++y)
            {
                for (int x = 0; x < outW; ++x)
                {
                    const std::size_t dst = (static_cast<std::size_t>(y) * outW + x) * 4;
                    orm[dst + 0] = hasAo
                        ? SampleChannelNearest(scene.images[mat.occlusionImage].rgba,
                            scene.images[mat.occlusionImage].width, scene.images[mat.occlusionImage].height, x, y, outW, outH, 0)
                        : 255;
                    orm[dst + 1] = SampleChannelNearest(mrImg.rgba, mrImg.width, mrImg.height, x, y, outW, outH, 1);
                    orm[dst + 2] = SampleChannelNearest(mrImg.rgba, mrImg.width, mrImg.height, x, y, outW, outH, 2);
                    orm[dst + 3] = 255;
                }
            }
            if (auto tex = UploadRgba8Mips(outW, outH, orm.data(), false))
            {
                gm.orm = tex.get();
                entry.ownedTextures.push_back(std::move(tex));
            }
        }
        gm.emissive = getImg(mat.emissiveImage, true);
        entry.materials.push_back(gm);
    }

    for (const auto& sm : scene.subMeshes)
        entry.subMeshes.push_back(GpuSubMesh{0, sm.firstIndex, sm.indexCount, sm.materialIndex});
    entry.lods.push_back(GpuLodLevel{0u, static_cast<std::uint32_t>(entry.subMeshes.size()), 1.0f});

    auto [it, _] = meshCache_.emplace(key, std::move(entry));
    return &it->second;
}

std::uint32_t SceneDynamicRenderer::SelectLodForThresholds(
    float screenSize, int forcedLod, const std::vector<float>& thresholds)
{
    if (thresholds.size() <= 1)
        return 0u;
    if (forcedLod >= 0)
        return static_cast<std::uint32_t>((std::min)(forcedLod, static_cast<int>(thresholds.size() - 1)));
    if (!std::isfinite(screenSize))
        return 0u;
    std::uint32_t selected = 0u;
    for (std::size_t k = 1; k < thresholds.size(); ++k)
    {
        if (screenSize <= thresholds[k])
            selected = static_cast<std::uint32_t>(k);
    }
    return selected;
}

std::uint32_t SceneDynamicRenderer::SelectModelLod(
    const ExtractedCamera& camera, const ExtractedModelDraw& draw, const GpuMeshEntry& entry) const
{
    if (entry.lods.size() <= 1)
        return 0u;
    std::vector<float> thresholds;
    thresholds.reserve(entry.lods.size());
    for (const auto& lod : entry.lods)
        thresholds.push_back(lod.screenSizeThreshold);
    if (draw.lodGroup)
    {
        float resolved[4]{};
        draw.lodGroup->ResolveThresholds(thresholds, resolved);
        for (std::size_t i = 0; i < thresholds.size() && i < 4u; ++i)
            thresholds[i] = resolved[i];
    }
    const int forcedLod = ResolveEffectiveForcedLod(draw.lodGroup, draw.model ? draw.model->forcedLod_ : -1);
    if (forcedLod >= 0)
        return SelectLodForThresholds(1.0f, forcedLod, thresholds);

    const bool prefab = draw.model && draw.model->prefabGeometry_;
    Vector4f localSphere = prefab ? draw.model->prefabLodSphere_ : entry.boundingSphere;
    if (!(std::isfinite(localSphere.w) && localSphere.w > 1e-5f))
        localSphere = BoundingSphereFromAabb(entry.bounds);

    Matrix4f m = draw.world;
    // Single tinted objects have an instance stream too. Sample their center like the GPU path.
    const bool singlePlacement = prefab && draw.instances && draw.instances->InstanceCount() == 1;
    if (singlePlacement)
        m = BuildInstanceLocalMatrix(draw.instances->Instances().front()) * draw.world;
    const float sx = Vector3f(m._11, m._12, m._13).Length();
    const float sy = Vector3f(m._21, m._22, m._23).Length();
    const float sz = Vector3f(m._31, m._32, m._33).Length();
    const float maxScale = (std::max)({sx, sy, sz, 1e-4f});
    const float worldRadius = localSphere.w * maxScale;

    float dist = 0.0f;
    if (draw.instances && !singlePlacement &&
        draw.worldBounds.vMin.x <= draw.worldBounds.vMax.x &&
        draw.worldBounds.vMin.y <= draw.worldBounds.vMax.y &&
        draw.worldBounds.vMin.z <= draw.worldBounds.vMax.z)
    {
        const Vector3f clamped(
            std::clamp(camera.eye.x, draw.worldBounds.vMin.x, draw.worldBounds.vMax.x),
            std::clamp(camera.eye.y, draw.worldBounds.vMin.y, draw.worldBounds.vMax.y),
            std::clamp(camera.eye.z, draw.worldBounds.vMin.z, draw.worldBounds.vMax.z));
        dist = (camera.eye - clamped).Length();
    }
    else
    {
        const Vector3f localCenter(localSphere.x, localSphere.y, localSphere.z);
        const Vector3f worldCenter = localCenter * m;
        dist = (worldCenter - camera.eye).Length();
    }

    float screenSize = 1.0f;
    if (dist > worldRadius * 1.05f)
    {
        const float halfFov = std::clamp(camera.fovRadians * 0.5f, 0.05f, 1.5f);
        const float denom = dist * std::tan(halfFov);
        screenSize = denom > 1e-5f ? (worldRadius / denom) : 1.0f;
    }
    if (draw.lodGroup && draw.lodGroup->lodBias_ > 0.0f)
        screenSize *= draw.lodGroup->lodBias_;
    if (prefab)
        screenSize *= GetGpuDrivenSettings().lodBias;
    return SelectLodForThresholds(screenSize, forcedLod, thresholds);
}

SceneDynamicRenderer::GpuMeshEntry* SceneDynamicRenderer::GetOrCreateCatalogAsset(
    const ModelComponent& model, std::string& error)
{
    if (model.assetPath_.empty())
        return nullptr;
    const std::string key = "catalog:" + model.assetPath_;
    if (const auto it = meshCache_.find(key); it != meshCache_.end())
    {
        it->second.lastUseFrame = frameCounter_;
        return &it->second;
    }
    if (const auto fit = failedCatalogCache_.find(key);
        fit != failedCatalogCache_.end() && fit->second == model.geometryRevision_)
        return nullptr;

    AssetCatalogEntry catEntry;
    if (!AssetCatalog::Global().Resolve(model.assetPath_, catEntry, error))
    {
        failedCatalogCache_[key] = model.geometryRevision_;
        return nullptr;
    }

    if (catEntry.meshFile.empty())
    {
        error = "Catalog asset '" + catEntry.id + "' has no mesh file.";
        failedCatalogCache_[key] = model.geometryRevision_;
        return nullptr;
    }

    AuroraMeshData meshData;
    const std::filesystem::path meshPath = catEntry.ResolveAssetFile(catEntry.meshFile);
    if (!ReadAuroraMeshFile(meshPath, meshData, error))
    {
        failedCatalogCache_[key] = model.geometryRevision_;
        return nullptr;
    }

    // Align glTF-convention UV origin with pbr-pixel-common.hlsli TextureUv(uv) = (uv.x, 1.0 - uv.y).
    for (auto& v : meshData.vertices)
        v.uv0[1] = 1.0f - v.uv0[1];

    auto buffer = BuildGpuBuffer(meshData.vertices, meshData.indices, vertexFactory_);
    if (!buffer)
    {
        error = "Failed to build GPU buffer for catalog asset: " + model.assetPath_;
        failedCatalogCache_[key] = model.geometryRevision_;
        return nullptr;
    }
    failedCatalogCache_.erase(key);

    GpuMeshEntry entry;
    entry.buffer = std::move(buffer);
    entry.bounds = meshData.bounds;
    entry.boundingSphere = (std::isfinite(meshData.boundingSphere.w) && meshData.boundingSphere.w > 1e-5f)
        ? meshData.boundingSphere
        : BoundingSphereFromAabb(meshData.bounds);
    entry.vertexCount = meshData.lods.empty() ? meshData.vertices.size() : meshData.lods[0].vertexCount;
    entry.triangleCount = meshData.lods.empty()
        ? (meshData.indices.size() / 3)
        : (meshData.lods[0].indexCount / 3);
    entry.lastUseFrame = frameCounter_;

    entry.lods.reserve(meshData.lods.size());
    entry.subMeshes.reserve(meshData.subMeshes.size());
    for (const auto& lod : meshData.lods)
    {
        GpuLodLevel gpuLod;
        gpuLod.firstSubMesh = static_cast<std::uint32_t>(entry.subMeshes.size());
        gpuLod.subMeshCount = lod.subMeshCount;
        gpuLod.screenSizeThreshold = lod.screenSizeThreshold;
        for (std::uint32_t s = 0; s < lod.subMeshCount; ++s)
        {
            const auto& sub = meshData.subMeshes[static_cast<std::size_t>(lod.firstSubMesh) + s];
            entry.subMeshes.push_back(GpuSubMesh{
                static_cast<std::int32_t>(lod.vertexOffset),
                lod.indexOffset + sub.firstIndex,
                sub.indexCount,
                static_cast<int>(sub.materialSlot),
            });
        }
        entry.lods.push_back(gpuLod);
    }

    auto loadCatalogTexture = [&](const std::filesystem::path& texPath, bool srgb) -> Texture* {
        if (texPath.empty())
            return nullptr;
        const std::string ext = LowerExtension(texPath);
        if (ext == ".ktx2")
        {
            std::string texErr;
            auto tex = textureCache_.GetOrLoadKtx2(texPath, texErr);
            if (!tex)
            {
                if (GLog)
                    GLog->Warning("SceneDynamicRenderer: failed to load catalog KTX2 '%s': %s",
                        texPath.u8string().c_str(), texErr.c_str());
                return nullptr;
            }
            Texture* raw = tex.get();
            entry.sharedTextures.push_back(std::move(tex));
            return raw;
        }
        const std::string cacheKey = GpuTextureCache::NormalizeKey(texPath, srgb ? "srgb" : "lin");
        if (auto cached = textureCache_.Find(cacheKey))
        {
            Texture* raw = cached.get();
            entry.sharedTextures.push_back(std::move(cached));
            return raw;
        }
        std::ifstream file(texPath, std::ios::binary | std::ios::ate);
        if (!file)
        {
            if (GLog)
                GLog->Warning("SceneDynamicRenderer: catalog texture not found '%s'", texPath.u8string().c_str());
            return nullptr;
        }
        const std::streamsize size = file.tellg();
        if (size <= 0)
            return nullptr;
        std::vector<std::uint8_t> encoded(static_cast<std::size_t>(size));
        file.seekg(0, std::ios::beg);
        if (!file.read(reinterpret_cast<char*>(encoded.data()), size))
            return nullptr;
        int w = 0, h = 0, ch = 0;
        stbi_uc* pixels = stbi_load_from_memory(encoded.data(), static_cast<int>(encoded.size()), &w, &h, &ch, 4);
        if (!pixels || w <= 0 || h <= 0)
        {
            if (pixels)
                stbi_image_free(pixels);
            if (GLog)
                GLog->Warning("SceneDynamicRenderer: failed to decode catalog texture '%s'", texPath.u8string().c_str());
            return nullptr;
        }
        auto uploaded = UploadRgba8Mips(w, h, pixels, srgb);
        stbi_image_free(pixels);
        if (!uploaded)
            return nullptr;
        auto shared = textureCache_.Put(cacheKey, std::move(uploaded));
        if (!shared)
            return nullptr;
        Texture* raw = shared.get();
        entry.sharedTextures.push_back(std::move(shared));
        return raw;
    };

    entry.materials.reserve(catEntry.materials.size());
    for (const auto& mat : catEntry.materials)
    {
        GpuMaterial gm;
        gm.baseColorFactor = Vector4f(
            mat.baseColorFactor[0], mat.baseColorFactor[1], mat.baseColorFactor[2], mat.baseColorFactor[3]);
        gm.metallicFactor = mat.metallicFactor;
        gm.roughnessFactor = mat.roughnessFactor;
        gm.emissiveFactor = Vector3f(mat.emissiveFactor[0], mat.emissiveFactor[1], mat.emissiveFactor[2]);
        gm.alphaCutoff = (mat.alphaMode == "mask") ? mat.alphaCutoff : 0.0f;
        gm.normalScale = mat.normalScale;
        gm.occlusionStrength = mat.occlusionStrength;
        gm.doubleSided = mat.doubleSided;
        gm.base = loadCatalogTexture(catEntry.ResolveAssetFile(mat.albedoTex), true);
        gm.normal = loadCatalogTexture(catEntry.ResolveAssetFile(mat.normalTex), false);
        gm.orm = loadCatalogTexture(catEntry.ResolveAssetFile(mat.ormTex), false);
        gm.emissive = loadCatalogTexture(catEntry.ResolveAssetFile(mat.emissiveTex), true);
        entry.materials.push_back(gm);
    }

    auto [it, _] = meshCache_.emplace(key, std::move(entry));
    return &it->second;
}

bool SceneDynamicRenderer::Prepare(ExtractedRenderScene& extracted, std::string& error)
{
    if (!initialized_ || !GRenderDevice)
        return true;

    EnsureDefaults();
    ++frameCounter_;
    bool boundsChanged = false;

    auto prepareOne = [&](ExtractedModelDraw& draw, bool affectsVisibleBounds) {
        if (!draw.model)
            return;
        GpuMeshEntry* entry = nullptr;
        std::string itemErr;
        if (draw.model->source_ == ModelSource::Primitive)
            entry = GetOrCreatePrimitive(*draw.model, extracted.proceduralAssets, itemErr);
        else if (draw.model->source_ == ModelSource::GltfStatic)
            entry = GetOrCreateGltf(*draw.model, itemErr);
        else if (draw.model->source_ == ModelSource::Procedural)
            entry = GetOrCreateProcedural(*draw.model, extracted.proceduralAssets, itemErr);
        else if (draw.model->source_ == ModelSource::CatalogAsset)
            entry = GetOrCreateCatalogAsset(*draw.model, itemErr);

        if (!entry)
        {
            if (draw.mutableModel && draw.mutableModel->geometryDirty_)
            {
                draw.mutableModel->SetStats(AABB(), 0, 0, 0, 0, false);
                draw.mutableModel->lodCount_ = 1;
                draw.mutableModel->activeLod_ = 0;
                draw.mutableModel->geometryDirty_ = false;
                if (draw.node && draw.node->OwnerScene())
                    draw.node->OwnerScene()->MarkSpatialDirty(draw.nodeId);
                if (affectsVisibleBounds)
                    boundsChanged = true;
            }
            if (!itemErr.empty() && error.empty())
                error = itemErr;
            return;
        }
        draw.meshReady = entry->buffer != nullptr;
        draw.textureStatus = entry->textureStatus;
        const std::uint32_t lodCount = (std::max)(1u, static_cast<std::uint32_t>(entry->lods.size()));
        draw.lodCount = lodCount;
        if (draw.mutableModel)
            draw.mutableModel->lodCount_ = lodCount;
        bool nodeBoundsUpdated = false;
        if (draw.mutableModel && (draw.mutableModel->geometryDirty_ ||
            draw.mutableModel->triangleCount_ != entry->triangleCount))
        {
            const std::size_t lod0SubMeshes = entry->lods.empty()
                ? entry->subMeshes.size()
                : static_cast<std::size_t>(entry->lods[0].subMeshCount);
            draw.mutableModel->SetStats(entry->bounds, entry->vertexCount, entry->triangleCount,
                lod0SubMeshes, (std::max)(std::size_t{1}, entry->materials.size()), false);
            draw.mutableModel->geometryDirty_ = false;
            nodeBoundsUpdated = true;
            if (draw.node && !draw.instances)
            {
                draw.worldBounds = draw.node->WorldBounds(false);
                if (affectsVisibleBounds)
                    boundsChanged = true;
            }
        }
        if (draw.instances)
        {
            const bool regenerated = draw.instances->EnsureGenerated(entry->bounds);
            draw.instanceCount = draw.instances->InstanceCount();
            if (draw.node && (regenerated || nodeBoundsUpdated))
            {
                draw.worldBounds = draw.node->WorldBounds(false);
                nodeBoundsUpdated = true;
                if (affectsVisibleBounds)
                    boundsChanged = true;
            }
        }
        if (nodeBoundsUpdated && draw.node && draw.node->OwnerScene())
            draw.node->OwnerScene()->MarkSpatialDirty(draw.nodeId);
    };

    for (auto& draw : extracted.dynamicModels)
        prepareOne(draw, true);
    for (auto& draw : extracted.offFrustumInstancedModels)
        prepareOne(draw, false);

    // New, restored and resized meshes only acquire their bounds during Prepare.
    // Rebuild the union (including shrinkage) before this frame's shadow fit.
    if (boundsChanged)
    {
        extracted.sceneBounds.Reset();
        for (const auto& draw : extracted.dynamicModels)
            extracted.sceneBounds.Merge(draw.worldBounds);
        for (const auto& draw : extracted.offFrustumInstancedModels)
            extracted.sceneBounds.Merge(draw.worldBounds);
        for (const auto& draw : extracted.externalModels)
            extracted.sceneBounds.Merge(draw.worldBounds);
    }

    std::string gpuSyncErr;
    if (!SyncGpuDriven(extracted, gpuSyncErr) && GLog)
        GLog->Warning("SceneDynamicRenderer::SyncGpuDriven warning: %s", gpuSyncErr.c_str());

    // Populate CPU fallback instance buffers for any instanced node not managed by GpuDrivenScene
    // (e.g., r.GpuDriven.Enabled=false or instances exceeding the global GPU budget).
    const bool gpuActive = gpuDriven_.IsAvailable() && gpuDriven_.HasBatches();
    auto ensureFallbackInst = [&](ExtractedModelDraw& draw) {
        if (!draw.instances || !draw.meshReady)
            return;
        if (gpuActive && gpuDriven_.IsNodeManaged(draw.nodeId))
            return;
        auto* instEntry = UpdateInstanceBuffer(draw.nodeId, *draw.instances);
        draw.instanceCount = instEntry ? instEntry->instanceCount : 0u;
    };
    for (auto& draw : extracted.dynamicModels)
        ensureFallbackInst(draw);
    for (auto& draw : extracted.offFrustumInstancedModels)
        ensureFallbackInst(draw);

    EvictUnusedMeshes();
    return true;
}

std::string SceneDynamicRenderer::ResolveMeshKey(const ModelComponent& model,
    const ProceduralAssetLibrary* assets) const
{
    if (model.source_ == ModelSource::Primitive)
        return BuildPrimitiveKey(model, assets);
    if (model.source_ == ModelSource::GltfStatic)
        return "gltf:" + model.assetPath_;
    if (model.source_ == ModelSource::Procedural)
        return BuildProceduralKey(model, assets);
    if (model.source_ == ModelSource::CatalogAsset)
        return "catalog:" + model.assetPath_;
    return {};
}

bool SceneDynamicRenderer::SyncGpuDriven(const ExtractedRenderScene& extracted, std::string& error)
{
    error.clear();
    if (!gpuDriven_.IsAvailable() || !instanced_.program)
        return gpuDriven_.SyncInputs({}, error);

    std::vector<GpuDrivenNodeInput> inputs;
    inputs.reserve(extracted.dynamicModels.size() + extracted.offFrustumInstancedModels.size());
    auto appendInput = [&](const ExtractedModelDraw& draw) {
        if (!draw.model || !draw.meshReady)
            return;
        const std::string key = ResolveMeshKey(*draw.model, extracted.proceduralAssets);
        if (key.empty())
            return;
        const auto it = meshCache_.find(key);
        if (it == meshCache_.end() || !it->second.buffer || it->second.subMeshes.empty())
            return;
        const GpuMeshEntry& entry = it->second;

        GpuDrivenNodeInput in{};
        in.nodeId = draw.nodeId;
        in.world = draw.world;
        in.instances = draw.instances;
        in.lodGroup = draw.lodGroup;
        in.model = draw.model;
        in.castShadow = draw.model->castShadow_;
        in.geometryRevision = draw.model->geometryRevision_;

        in.mesh.meshKey = key;
        in.mesh.geometry = entry.buffer.get();
        in.mesh.localBoundingSphere = draw.model->prefabGeometry_ ? draw.model->prefabLodSphere_ : entry.boundingSphere;
        in.mesh.opaqueMeshPtr = &entry;
        in.mesh.subMeshes.reserve(entry.subMeshes.size());
        for (const auto& sm : entry.subMeshes)
            in.mesh.subMeshes.push_back(GpuDrivenSubMeshDesc{sm.baseVertex, sm.firstIndex, sm.indexCount, sm.materialIndex});
        in.mesh.lods.reserve(entry.lods.size());
        for (const auto& l : entry.lods)
            in.mesh.lods.push_back(GpuDrivenLodDesc{l.firstSubMesh, l.subMeshCount, l.screenSizeThreshold});
        if (!draw.model->overrideMaterial_)
        {
            for (const auto& gm : entry.materials)
            {
                if (gm.alphaCutoff > 0.0f)
                {
                    in.mesh.hasAlphaMask = true;
                    break;
                }
            }
        }

        in.materialOverride.overrideMaterial = draw.model->overrideMaterial_;
        in.materialOverride.baseColor = draw.model->baseColor_;
        in.materialOverride.metallic = draw.model->metallic_;
        in.materialOverride.roughness = draw.model->roughness_;
        in.materialOverride.emissive = draw.model->emissive_;
        in.materialOverride.receiveShadow = draw.model->receiveShadow_;
        inputs.push_back(std::move(in));
    };

    for (const auto& draw : extracted.dynamicModels)
        appendInput(draw);
    for (const auto& draw : extracted.offFrustumInstancedModels)
        appendInput(draw);
    std::sort(inputs.begin(), inputs.end(), [](const GpuDrivenNodeInput& a, const GpuDrivenNodeInput& b) {
        return a.nodeId < b.nodeId;
    });

    return gpuDriven_.SyncInputs(inputs, error);
}

bool SceneDynamicRenderer::ExecuteGpuCulling(GpuDrivenScene::CullPassKind kind,
    const Matrix4f& viewProj,
    const Vector3f& cameraPos,
    float fovRadians,
    float nearPlane,
    const Texture* hiZPyramid,
    uint32 hiZWidth,
    uint32 hiZHeight,
    uint32 hiZMipCount,
    bool depthPrepassActive,
    std::string& error,
    uint32 depthWidth,
    uint32 depthHeight)
{
    if (!initialized_ || !gpuDriven_.IsAvailable() || !gpuDriven_.HasBatches())
        return true;
    return gpuDriven_.ExecuteCulling(kind, viewProj, cameraPos, fovRadians, nearPlane,
        hiZPyramid, hiZWidth, hiZHeight, hiZMipCount, depthPrepassActive, error, depthWidth, depthHeight);
}

bool SceneDynamicRenderer::DrawDepthOccluders(const ExtractedRenderScene& extracted, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("SceneDynamicRenderer::DrawDepthOccluders", ProfileCategory::Render);
    error.clear();
    if (!initialized_ || !GRenderDevice || !extracted.hasCamera)
        return true;

    const GpuDrivenSettings settings = GetGpuDrivenSettings();
    const bool gpuActive = gpuDriven_.IsAvailable() && gpuDriven_.HasBatches();

    // 1. Large non-instanced static opaque occluders (not managed by GpuDrivenScene).
    if (depthStandard_.program)
    {
        depthStandard_.view.Set(depthStandard_.viewProj, extracted.camera.viewProj);
        for (const auto& draw : extracted.dynamicModels)
        {
            if (!draw.model || draw.instances)
                continue;
            if (gpuActive && gpuDriven_.IsNodeManaged(draw.nodeId))
                continue;
            if (draw.lodGroup && draw.lodGroup->IsEnabled() && draw.lodGroup->occluderRole_ == OccluderRole::NeverOccluder)
                continue;

            const std::string key = ResolveMeshKey(*draw.model, extracted.proceduralAssets);
            const auto it = meshCache_.find(key);
            if (it == meshCache_.end() || !it->second.buffer)
                continue;
            const GpuMeshEntry& entry = it->second;

            bool hasAlpha = false;
            if (!draw.model->overrideMaterial_)
            {
                for (const auto& gm : entry.materials)
                {
                    if (gm.alphaCutoff > 0.0f) { hasAlpha = true; break; }
                }
            }
            if (hasAlpha)
                continue;

            const bool forceOcc = draw.lodGroup && draw.lodGroup->IsEnabled() &&
                draw.lodGroup->occluderRole_ == OccluderRole::ForceOccluder;
            const Vector3f halfExt = (draw.worldBounds.vMax - draw.worldBounds.vMin) * 0.5f;
            const float worldRadius = halfExt.Length();
            if (!forceOcc && worldRadius < settings.occluderMinRadius)
                continue;

            depthStandard_.object.Set(depthStandard_.world, draw.world);
            const std::uint32_t lodIdx = SelectModelLod(extracted.camera, draw, entry);
            std::size_t subBegin = 0u;
            std::size_t subEnd = entry.subMeshes.size();
            if (!entry.lods.empty())
            {
                const auto& lod = entry.lods[(std::min)(lodIdx, static_cast<std::uint32_t>(entry.lods.size() - 1))];
                subBegin = lod.firstSubMesh;
                subEnd = (std::min)(entry.subMeshes.size(), static_cast<std::size_t>(lod.firstSubMesh) + lod.subMeshCount);
            }
            for (std::size_t s = subBegin; s < subEnd; ++s)
            {
                const auto& sm = entry.subMeshes[s];
                RenderOperator op(entry.buffer.get(), RenderOperator::PT_TRIANGLELIST,
                    sm.baseVertex, sm.firstIndex, static_cast<int32>(sm.indexCount), &vertexFactory_);
                op.debugName = "StaticOccluderDepth";
                depthStandard_.program->Draw(op, depthStandard_.view, depthStandard_.material, depthStandard_.object);
            }
        }
    }

    // 2. Large GPU-driven occluder instance clusters (culled by Stage 1a Frustum-only pass).
    // Skip while FreezeCulling is active so frozen main-view indirect buffers are never reused as depth occluders.
    if (gpuActive && !gpuDriven_.IsFrozenMainActive() && settings.occluderInstances &&
        gpuDriven_.HasOccluderBatches() && depthInstanced_.program)
    {
        const GPUBuffer* argsBuf = gpuDriven_.IndirectArgsBuffer();
        const GPUBuffer* visBuf = gpuDriven_.VisibleInstancesBuffer();
        if (argsBuf && visBuf)
        {
            depthInstanced_.view.Set(depthInstanced_.viewProj, extracted.camera.viewProj);
            depthInstanced_.object.Set(depthInstanced_.world, Matrix4f::IDENTITY);
            for (const auto& batch : gpuDriven_.Batches())
            {
                if (!batch.isOccluder || !batch.geometry)
                    continue;
                for (std::uint32_t l = 0u; l < batch.desc.lodCount && l < 4u; ++l)
                {
                    const std::uint32_t baseArg = batch.desc.lodArgIndices[l];
                    const std::uint32_t subCount = batch.desc.lodSubMeshCounts[l];
                    const std::uint32_t visByteOffset = batch.desc.lodVisibleOffsets[l] * static_cast<std::uint32_t>(sizeof(GpuInstanceData));
                    for (std::uint32_t s = 0u; s < subCount; ++s)
                    {
                        IndirectDrawDesc ind{};
                        ind.geometryBuffer = batch.geometry;
                        ind.instanceBuffer = visBuf;
                        ind.instanceBufferByteOffset = visByteOffset;
                        ind.indirectArgsBuffer = argsBuf;
                        ind.indirectArgsOffset = (baseArg + s) * static_cast<std::uint32_t>(sizeof(DrawIndexedIndirectArgs));
                        ind.vertexFactory = &instancedVertexFactory_;
                        ind.primType = RenderOperator::PT_TRIANGLELIST;
                        ind.debugName = "GpuOccluderDepthIndirect";
                        depthInstanced_.program->DrawIndirect(ind, depthInstanced_.view, depthInstanced_.material, depthInstanced_.object);
                    }
                }
            }
        }
    }
    return true;
}

bool SceneDynamicRenderer::DrawGpuShadowCasters(const Matrix4f& lightWorldToClip, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("SceneDynamicRenderer::DrawGpuShadowCasters", ProfileCategory::Shadow);
    error.clear();
    if (!initialized_ || !gpuDriven_.IsAvailable() || !gpuDriven_.HasBatches() ||
        !gpuDriven_.HasShadowBatches() || !depthInstanced_.program)
        return true;

    const GPUBuffer* argsBuf = gpuDriven_.IndirectArgsBuffer();
    const GPUBuffer* visBuf = gpuDriven_.VisibleInstancesBuffer();
    if (!argsBuf || !visBuf)
        return true;

    depthInstanced_.view.Set(depthInstanced_.viewProj, lightWorldToClip);
    depthInstanced_.object.Set(depthInstanced_.world, Matrix4f::IDENTITY);

    for (const auto& batch : gpuDriven_.Batches())
    {
        if (!batch.castsShadow || !batch.geometry)
            continue;
        for (std::uint32_t l = 0u; l < batch.desc.lodCount && l < 4u; ++l)
        {
            const std::uint32_t baseArg = batch.desc.lodArgIndices[l];
            const std::uint32_t subCount = batch.desc.lodSubMeshCounts[l];
            const std::uint32_t visByteOffset = batch.desc.lodVisibleOffsets[l] * static_cast<std::uint32_t>(sizeof(GpuInstanceData));
            for (std::uint32_t s = 0u; s < subCount; ++s)
            {
                IndirectDrawDesc ind{};
                ind.geometryBuffer = batch.geometry;
                ind.instanceBuffer = visBuf;
                ind.instanceBufferByteOffset = visByteOffset;
                ind.indirectArgsBuffer = argsBuf;
                ind.indirectArgsOffset = (baseArg + s) * static_cast<std::uint32_t>(sizeof(DrawIndexedIndirectArgs));
                ind.vertexFactory = &instancedVertexFactory_;
                ind.primType = RenderOperator::PT_TRIANGLELIST;
                ind.debugName = "GpuShadowIndirect";
                depthInstanced_.program->DrawIndirect(ind, depthInstanced_.view, depthInstanced_.material, depthInstanced_.object);
            }
        }
    }
    return true;
}

void SceneDynamicRenderer::UpdateGpuStatsReadback(bool forceExact)
{
    gpuDriven_.UpdateStatsReadback(forceExact);
}

std::vector<ShadowCasterDraw> SceneDynamicRenderer::CollectShadowCasters(
    const ExtractedRenderScene& extracted,
    const std::vector<ExtractedModelDraw>* extraShadowOnly) const
{
    std::vector<ShadowCasterDraw> casters;
    if (!initialized_)
        return casters;

    const bool gpuActive = gpuDriven_.IsAvailable() && gpuDriven_.HasBatches();
    auto collectOne = [&](const ExtractedModelDraw& draw) {
        if (!draw.model || !draw.model->castShadow_)
            return;
        if (gpuActive && gpuDriven_.IsNodeManaged(draw.nodeId))
        {
            draw.shadowCaster = true;
            return;
        }
        const std::string key = ResolveMeshKey(*draw.model, extracted.proceduralAssets);
        if (key.empty())
            return;
        const auto it = meshCache_.find(key);
        if (it == meshCache_.end() || !it->second.buffer)
            return;

        const GPUBuffer* instBuf = nullptr;
        std::uint32_t instCount = 0u;
        CVertexFactory* factory = const_cast<CVertexFactory*>(&vertexFactory_);
        if (draw.instances)
        {
            const auto instIt = instanceCache_.find(draw.nodeId);
            if (instIt == instanceCache_.end() || !instIt->second.buffer || instIt->second.instanceCount == 0u)
                return;
            instBuf = instIt->second.buffer.get();
            instCount = instIt->second.instanceCount;
            factory = const_cast<CVertexFactory*>(&instancedVertexFactory_);
        }

        const auto& entry = it->second;
        std::size_t subBegin = 0;
        std::size_t subEnd = entry.subMeshes.size();
        if (!entry.lods.empty())
        {
            const int effForcedLod = ResolveEffectiveForcedLod(draw.lodGroup, draw.model->forcedLod_);
            std::uint32_t lodIdx = extracted.hasCamera
                ? SelectModelLod(extracted.camera, draw, entry)
                : (effForcedLod >= 0
                    ? static_cast<std::uint32_t>((std::min)(effForcedLod, static_cast<int>(entry.lods.size() - 1)))
                    : 0u);
            // Match the GPU shadow pass floor unless the author forced a particular level.
            if (draw.model->prefabGeometry_ && effForcedLod < 0 && entry.lods.size() > 1)
                lodIdx = (std::max)(1u, lodIdx);
            const auto& lod = entry.lods[(std::min)(lodIdx, static_cast<std::uint32_t>(entry.lods.size() - 1))];
            subBegin = lod.firstSubMesh;
            subEnd = (std::min)(entry.subMeshes.size(), static_cast<std::size_t>(lod.firstSubMesh) + lod.subMeshCount);
        }

        for (std::size_t subIdx = subBegin; subIdx < subEnd; ++subIdx)
        {
            const auto& sm = entry.subMeshes[subIdx];
            draw.shadowCaster = true;
            ShadowCasterDraw caster;
            caster.draw = RenderOperator(
                entry.buffer.get(),
                RenderOperator::PT_TRIANGLELIST,
                sm.baseVertex,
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
            if (!draw.model->overrideMaterial_ && sm.materialIndex >= 0 &&
                static_cast<std::size_t>(sm.materialIndex) < entry.materials.size())
            {
                const auto& gm = entry.materials[static_cast<std::size_t>(sm.materialIndex)];
                if (gm.alphaCutoff > 0.0f && gm.base)
                {
                    caster.opacity = gm.base;
                    caster.cutoff = gm.alphaCutoff;
                }
            }
            casters.push_back(caster);
        }
    };

    for (const auto& draw : extracted.dynamicModels)
        collectOne(draw);
    if (extraShadowOnly)
    {
        for (const auto& draw : *extraShadowOnly)
            collectOne(draw);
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
    std::uint32_t lodIndex,
    const GPUBuffer* instanceBuffer,
    std::uint32_t instanceCount,
    CVertexFactory& factory)
{
    if (state.world) state.object.Set(state.world, draw.world);
    if (state.normalTransform) state.object.Set(state.normalTransform, draw.normalTransform);

    static constexpr RasterizerDesc kBackCull{true, CullMode::Back, FillMode::Solid};
    static constexpr RasterizerDesc kNoCull{true, CullMode::None, FillMode::Solid};
    bool isNoCull = false;

    std::size_t subBegin = 0;
    std::size_t subEnd = entry.subMeshes.size();
    if (!entry.lods.empty())
    {
        const auto& lod = entry.lods[(std::min)(lodIndex, static_cast<std::uint32_t>(entry.lods.size() - 1))];
        subBegin = lod.firstSubMesh;
        subEnd = (std::min)(entry.subMeshes.size(), static_cast<std::size_t>(lod.firstSubMesh) + lod.subMeshCount);
    }

    for (std::size_t subIdx = subBegin; subIdx < subEnd; ++subIdx)
    {
        const auto& sm = entry.subMeshes[subIdx];
        const bool useOverride = draw.model->overrideMaterial_ ||
            sm.materialIndex < 0 ||
            static_cast<std::size_t>(sm.materialIndex) >= entry.materials.size();

        Texture* baseTex = whiteTex_.get();
        Texture* nrmTex = flatNormalTex_.get();
        Texture* ormTex = whiteTex_.get();
        Texture* emiTex = whiteTex_.get();
        float cutoff = 0.0f;
        float metFactor = 0.0f;
        float roughFactor = 0.5f;
        float nrmScale = 1.0f;
        float occStrength = 1.0f;
        bool doubleSided = false;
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
            ormTex = gm.orm ? gm.orm : whiteTex_.get();
            emiTex = gm.emissive ? gm.emissive : (gm.emissiveFactor.LengthSQ() > 1e-6f ? whiteTex_.get() : blackTex_.get());
            cutoff = gm.alphaCutoff;
            nrmScale = gm.normalScale;
            occStrength = gm.occlusionStrength;
            doubleSided = gm.doubleSided;
            baseFactor = gm.baseColorFactor;
            metFactor = gm.metallicFactor;
            roughFactor = std::clamp(gm.roughnessFactor, 0.04f, 1.0f);
            emiFactor = Vector4f(gm.emissiveFactor.x, gm.emissiveFactor.y, gm.emissiveFactor.z, 1.0f);
        }

        if (doubleSided != isNoCull)
        {
            GRenderDevice->SetRasterizerState(doubleSided ? kNoCull : kBackCull);
            isNoCull = doubleSided;
        }

        if (state.baseTexture) state.material.SetTexture(state.baseTexture, baseTex);
        if (state.normalMap) state.material.SetTexture(state.normalMap, nrmTex);
        if (state.ormMap) state.material.SetTexture(state.ormMap, ormTex);
        if (state.emissiveMap) state.material.SetTexture(state.emissiveMap, emiTex);
        if (state.alphaCutoff) state.material.Set(state.alphaCutoff, cutoff);
        if (state.useMaterialFactors) state.material.Set(state.useMaterialFactors, 1.0f);
        if (state.metallicFactor) state.material.Set(state.metallicFactor, metFactor);
        if (state.roughnessFactor) state.material.Set(state.roughnessFactor, roughFactor);
        if (state.baseColorFactor) state.material.Set(state.baseColorFactor, baseFactor);
        if (state.emissiveFactor) state.material.Set(state.emissiveFactor, emiFactor);
        if (state.disableShadowReceive) state.material.Set(state.disableShadowReceive, draw.model->receiveShadow_ ? 0.0f : 1.0f);
        if (state.normalScale) state.material.Set(state.normalScale, nrmScale);
        if (state.occlusionStrength) state.material.Set(state.occlusionStrength, occStrength);
        if (state.drawLodLevel) state.material.Set(state.drawLodLevel, static_cast<float>(lodIndex));

        RenderOperator op(
            entry.buffer.get(),
            RenderOperator::PT_TRIANGLELIST,
            sm.baseVertex,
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
    if (isNoCull)
        GRenderDevice->SetRasterizerState(kBackCull);
}

bool SceneDynamicRenderer::DrawOpaque(const ExtractedRenderScene& extracted,
    const StudioEnvironment& environment,
    const DirectionalShadowFrame* shadowFrame,
    const FogSettings* fog,
    RenderVisualizationMode vizMode,
    std::string& error)
{
    if (!initialized_ || !GRenderDevice || !extracted.hasCamera)
        return true;

    const bool gpuActive = gpuDriven_.IsAvailable() && gpuDriven_.HasBatches() && instanced_.program;
    if (extracted.dynamicModels.empty() && !gpuActive)
        return true;

    GA_PROFILE_SCOPE_CAT("SceneDynamicRenderer::DrawOpaque", ProfileCategory::Render);
    EnsureDefaults();

    bool hasStandard = false;
    bool hasInstancedFallback = false;
    for (const auto& draw : extracted.dynamicModels)
    {
        if (!draw.model)
            continue;
        if (gpuActive && gpuDriven_.IsNodeManaged(draw.nodeId))
            continue;
        if (draw.instances)
            hasInstancedFallback = true;
        else
            hasStandard = true;
    }

    auto lookupEntry = [&](const ModelComponent& model) -> const GpuMeshEntry* {
        const std::string key = ResolveMeshKey(model, extracted.proceduralAssets);
        if (key.empty())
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
            if (gpuActive && gpuDriven_.IsNodeManaged(draw.nodeId))
                continue;
            const auto* entry = lookupEntry(*draw.model);
            if (!entry)
                continue;
            const std::uint32_t lodIdx = SelectModelLod(extracted.camera, draw, *entry);
            draw.lodCount = (std::max)(1u, static_cast<std::uint32_t>(entry->lods.size()));
            draw.activeLod = lodIdx;
            if (draw.mutableModel)
            {
                draw.mutableModel->lodCount_ = draw.lodCount;
                draw.mutableModel->activeLod_ = lodIdx;
            }
            DrawModelEntry(standard_, draw, *entry, lodIdx, nullptr, 0u, vertexFactory_);
        }
    }

    if ((hasInstancedFallback || gpuActive) && instanced_.program)
    {
        if (!BindCommonViewState(instanced_, extracted, environment, shadowFrame, fog, vizMode, error))
            return false;

        // 1. CPU fallback path for non-GPU-driven instanced nodes (e.g. r.GpuDriven.Enabled=false)
        if (hasInstancedFallback)
        {
            for (const auto& draw : extracted.dynamicModels)
            {
                if (!draw.model || !draw.instances)
                    continue;
                if (gpuActive && gpuDriven_.IsNodeManaged(draw.nodeId))
                    continue;
                const auto* entry = lookupEntry(*draw.model);
                if (!entry)
                    continue;
                const auto instIt = instanceCache_.find(draw.nodeId);
                if (instIt == instanceCache_.end() || !instIt->second.buffer || instIt->second.instanceCount == 0u)
                    continue;
                const std::uint32_t lodIdx = SelectModelLod(extracted.camera, draw, *entry);
                draw.lodCount = (std::max)(1u, static_cast<std::uint32_t>(entry->lods.size()));
                draw.activeLod = lodIdx;
                if (draw.mutableModel)
                {
                    draw.mutableModel->lodCount_ = draw.lodCount;
                    draw.mutableModel->activeLod_ = lodIdx;
                }
                DrawModelEntry(instanced_, draw, *entry, lodIdx, instIt->second.buffer.get(),
                    instIt->second.instanceCount, instancedVertexFactory_);
            }
        }

        // 2. GPU-driven DrawIndexedInstancedIndirect batches (world matrices pre-multiplied into GpuInstanceData)
        if (gpuActive)
        {
            const GPUBuffer* argsBuf = gpuDriven_.IndirectArgsBuffer();
            const GPUBuffer* visBuf = gpuDriven_.VisibleInstancesBuffer();
            if (argsBuf && visBuf)
            {
                if (instanced_.world) instanced_.object.Set(instanced_.world, Matrix4f::IDENTITY);
                if (instanced_.normalTransform) instanced_.object.Set(instanced_.normalTransform, Matrix4f::IDENTITY);

                static constexpr RasterizerDesc kBackCull{true, CullMode::Back, FillMode::Solid};
                static constexpr RasterizerDesc kNoCull{true, CullMode::None, FillMode::Solid};
                bool isNoCull = false;

                std::unordered_map<NodeId, const ExtractedModelDraw*> drawByNode;
                drawByNode.reserve(extracted.dynamicModels.size() + extracted.offFrustumInstancedModels.size());
                for (const auto& d : extracted.dynamicModels)
                    drawByNode.emplace(d.nodeId, &d);
                for (const auto& d : extracted.offFrustumInstancedModels)
                    drawByNode.emplace(d.nodeId, &d);

                for (const auto& batch : gpuDriven_.Batches())
                {
                    if (!batch.geometry)
                        continue;
                    const auto meshIt = meshCache_.find(batch.meshKey);
                    if (meshIt == meshCache_.end())
                        continue;
                    const GpuMeshEntry& entry = meshIt->second;

                    std::uint32_t batchSubmitted = 0u;
                    std::uint32_t batchSolid = 0u;

                    for (std::uint32_t lodIdx = 0u; lodIdx < batch.desc.lodCount && lodIdx < 4u; ++lodIdx)
                    {
                        const std::uint32_t baseArg = batch.desc.lodArgIndices[lodIdx];
                        const std::uint32_t subCount = batch.desc.lodSubMeshCounts[lodIdx];
                        const std::uint32_t visByteOffset = batch.desc.lodVisibleOffsets[lodIdx] *
                            static_cast<std::uint32_t>(sizeof(GpuInstanceData));

                        std::size_t subBegin = 0u;
                        if (!entry.lods.empty() && lodIdx < entry.lods.size())
                            subBegin = entry.lods[lodIdx].firstSubMesh;

                        for (std::uint32_t s = 0u; s < subCount; ++s)
                        {
                            const std::size_t smIdx = subBegin + s;
                            if (smIdx >= entry.subMeshes.size())
                                break;
                            const auto& sm = entry.subMeshes[smIdx];
                            const bool useOverride = batch.materialOverride.overrideMaterial ||
                                sm.materialIndex < 0 ||
                                static_cast<std::size_t>(sm.materialIndex) >= entry.materials.size();

                            Texture* baseTex = whiteTex_.get();
                            Texture* nrmTex = flatNormalTex_.get();
                            Texture* ormTex = whiteTex_.get();
                            Texture* emiTex = whiteTex_.get();
                            float cutoff = 0.0f;
                            float metFactor = 0.0f;
                            float roughFactor = 0.5f;
                            float nrmScale = 1.0f;
                            float occStrength = 1.0f;
                            bool doubleSided = false;
                            Vector4f baseFactor{1.0f, 1.0f, 1.0f, 1.0f};
                            Vector4f emiFactor{0.0f, 0.0f, 0.0f, 1.0f};

                            if (useOverride)
                            {
                                baseFactor = Vector4f(
                                    SrgbToLinear(batch.materialOverride.baseColor.x),
                                    SrgbToLinear(batch.materialOverride.baseColor.y),
                                    SrgbToLinear(batch.materialOverride.baseColor.z),
                                    std::clamp(batch.materialOverride.baseColor.w, 0.0f, 1.0f));
                                metFactor = std::clamp(batch.materialOverride.metallic, 0.0f, 1.0f);
                                roughFactor = std::clamp(batch.materialOverride.roughness, 0.04f, 1.0f);
                                if (batch.materialOverride.emissive.LengthSQ() > 1e-6f)
                                {
                                    emiFactor = Vector4f(
                                        SrgbToLinearHdr(batch.materialOverride.emissive.x),
                                        SrgbToLinearHdr(batch.materialOverride.emissive.y),
                                        SrgbToLinearHdr(batch.materialOverride.emissive.z),
                                        1.0f);
                                }
                            }
                            else
                            {
                                const auto& gm = entry.materials[static_cast<std::size_t>(sm.materialIndex)];
                                baseTex = gm.base ? gm.base : whiteTex_.get();
                                nrmTex = gm.normal ? gm.normal : flatNormalTex_.get();
                                ormTex = gm.orm ? gm.orm : whiteTex_.get();
                                emiTex = gm.emissive ? gm.emissive : (gm.emissiveFactor.LengthSQ() > 1e-6f ? whiteTex_.get() : blackTex_.get());
                                cutoff = gm.alphaCutoff;
                                nrmScale = gm.normalScale;
                                occStrength = gm.occlusionStrength;
                                doubleSided = gm.doubleSided;
                                baseFactor = gm.baseColorFactor;
                                metFactor = gm.metallicFactor;
                                roughFactor = std::clamp(gm.roughnessFactor, 0.04f, 1.0f);
                                emiFactor = Vector4f(gm.emissiveFactor.x, gm.emissiveFactor.y, gm.emissiveFactor.z, 1.0f);
                            }

                            if (doubleSided != isNoCull)
                            {
                                GRenderDevice->SetRasterizerState(doubleSided ? kNoCull : kBackCull);
                                isNoCull = doubleSided;
                            }

                            if (instanced_.baseTexture) instanced_.material.SetTexture(instanced_.baseTexture, baseTex);
                            if (instanced_.normalMap) instanced_.material.SetTexture(instanced_.normalMap, nrmTex);
                            if (instanced_.ormMap) instanced_.material.SetTexture(instanced_.ormMap, ormTex);
                            if (instanced_.emissiveMap) instanced_.material.SetTexture(instanced_.emissiveMap, emiTex);
                            if (instanced_.alphaCutoff) instanced_.material.Set(instanced_.alphaCutoff, cutoff);
                            if (instanced_.useMaterialFactors) instanced_.material.Set(instanced_.useMaterialFactors, 1.0f);
                            if (instanced_.metallicFactor) instanced_.material.Set(instanced_.metallicFactor, metFactor);
                            if (instanced_.roughnessFactor) instanced_.material.Set(instanced_.roughnessFactor, roughFactor);
                            if (instanced_.baseColorFactor) instanced_.material.Set(instanced_.baseColorFactor, baseFactor);
                            if (instanced_.emissiveFactor) instanced_.material.Set(instanced_.emissiveFactor, emiFactor);
                            if (instanced_.disableShadowReceive) instanced_.material.Set(instanced_.disableShadowReceive, batch.materialOverride.receiveShadow ? 0.0f : 1.0f);
                            if (instanced_.normalScale) instanced_.material.Set(instanced_.normalScale, nrmScale);
                            if (instanced_.occlusionStrength) instanced_.material.Set(instanced_.occlusionStrength, occStrength);
                            if (instanced_.drawLodLevel) instanced_.material.Set(instanced_.drawLodLevel, static_cast<float>(lodIdx));

                            IndirectDrawDesc ind{};
                            ind.geometryBuffer = batch.geometry;
                            ind.instanceBuffer = visBuf;
                            ind.instanceBufferByteOffset = visByteOffset;
                            ind.indirectArgsBuffer = argsBuf;
                            ind.indirectArgsOffset = (baseArg + s) * static_cast<std::uint32_t>(sizeof(DrawIndexedIndirectArgs));
                            ind.vertexFactory = &instancedVertexFactory_;
                            ind.primType = RenderOperator::PT_TRIANGLELIST;
                            ind.debugName = "GpuDrivenOpaqueIndirect";

                            if (instanced_.program->DrawIndirect(ind, instanced_.view, instanced_.material, instanced_.object))
                            {
                                ++batchSubmitted;
                                if (useOverride)
                                    ++batchSolid;
                            }
                        }
                    }

                    for (NodeId nid : batch.sourceNodes)
                    {
                        if (const auto dit = drawByNode.find(nid); dit != drawByNode.end() && dit->second)
                        {
                            dit->second->submittedDraws += batchSubmitted;
                            dit->second->solidDraws += batchSolid;
                            dit->second->lodCount = batch.desc.lodCount;
                            const std::uint32_t effLod = batch.desc.forcedLod >= 0
                                ? (std::min)(static_cast<std::uint32_t>(batch.desc.forcedLod), batch.desc.lodCount - 1u)
                                : 0u;
                            dit->second->activeLod = effLod;
                            if (dit->second->mutableModel)
                            {
                                dit->second->mutableModel->lodCount_ = batch.desc.lodCount;
                                dit->second->mutableModel->activeLod_ = effLod;
                            }
                        }
                    }
                }

                if (isNoCull)
                    GRenderDevice->SetRasterizerState(kBackCull);
            }
        }
    }
    return true;
}

GpuTextureCacheStats SceneDynamicRenderer::GetTextureMemoryStats() const
{
    GpuTextureCacheStats stats = textureCache_.Stats();
    std::unordered_set<const Texture*> seen;
    auto accumulate = [&](const Texture* tex) {
        if (!tex || textureCache_.Contains(tex) || !seen.insert(tex).second)
            return;
        const std::uint64_t bytes = GpuTextureCache::EstimateTextureBytes(tex);
        ++stats.trackedExternalTextures;
        stats.trackedExternalVramBytes += bytes;
        stats.totalVramBytes += bytes;
        if (Surface::IsCompressed(tex->GetDesc().nFormat))
        {
            ++stats.compressedTextures;
            stats.compressedVramBytes += bytes;
        }
    };
    accumulate(whiteTex_.get());
    accumulate(blackTex_.get());
    accumulate(flatNormalTex_.get());
    for (const auto& [_, entry] : meshCache_)
    {
        for (const auto& tex : entry.ownedTextures)
            accumulate(tex.get());
        for (const auto& tex : entry.sharedTextures)
            accumulate(tex.get());
    }
    return stats;
}

} // namespace Aurora
