#include "Render/Pipeline/SceneDynamicRenderer.h"
#include "Render/Reflections/ReflectionView.h"
#include "Core/DeterministicRandom.h"
#include "Core/FrameCapture.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/MeshGen/MeshGraph.h"
#include "Render/MeshGen/ProceduralMesh.h"
#include "Render/RHI/Renderer.h"
#include "Render/RHI/RenderProfile.h"
#include "Render/TextureGen/MaterialTextureStatus.h"
#include "Render/TextureGen/TextureGraph.h"
#include "Resource/AssetCatalog.h"
#include "Resource/AuroraMesh.h"
#include "Resource/GltfStaticScene.h"
#include "Scene/CGeometry.h"
#include "Scene/Procedural/ProceduralAssetLibrary.h"
#include "Scene/Procedural/ProceduralPrefab.h"
#include "stb/stb_image.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_set>
#include <utility>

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

bool MergeProceduralMaterialDefs(const nlohmann::json& assetMaterials,
    const std::string& nodeMaterial, const nlohmann::json& nodeOverrides,
    const ProceduralAssetLibrary* assets, MeshGen::ProceduralMaterialSet& outSet,
    std::string& error, const std::string& variant = {})
{
    using nlohmann::json;
    json slots=assetMaterials.is_object()?assetMaterials:json::object();
    if (!nodeMaterial.empty()) slots["default"]=nodeMaterial;
    if (nodeOverrides.is_object()) slots.update(nodeOverrides);
    for (const auto& item:slots.items())
    {
        const auto& input=item.value();
        const auto* named=input.is_string() && assets ? assets->FindMaterial(input.get<std::string>()) : nullptr;
        MeshGen::ProceduralMaterialDesc inlineMaterial;
        auto* desc=named?named->parsed.get():nullptr;
        if (!desc)
        {
            if (!MeshGen::ParseProceduralMaterial(item.key(),input,inlineMaterial,error)) return false;
            desc=&inlineMaterial;
        }
        if (!variant.empty() && !desc->variants.empty())
        {
            auto it=desc->variants.find(variant);
            if (it==desc->variants.end()) {error="Unknown variant "+variant;return false;}
            desc=it->second.get();
        }
        outSet.slots.emplace(item.key(),*desc);
    }
    return true;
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
    const std::vector<std::uint32_t>& indices, CVertexFactory& factory,
    const std::vector<MeshGen::VertexMasks>& masks = {})
{
    if (vertices.empty() || indices.empty())
        return nullptr;

    CGeometry geometry(static_cast<uint>(vertices.size()), static_cast<uint>(indices.size() / 3));
    auto* pos = geometry.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3);
    auto* nrm = geometry.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3);
    auto* tan = geometry.AddStream(Vertex::USAGE_TANGENT, Vertex::TYPE_FLOAT4);
    auto* uv0 = geometry.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2);
    auto* idx = geometry.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT);
    if (!masks.empty())
    {
        if (masks.size()!=vertices.size()) return nullptr;
        auto* stream = geometry.AddStream(Vertex::USAGE_BLENDWEIGHT, Vertex::TYPE_UBYTE4_UNORM);
        for (size_t i=0;i<masks.size();++i)
            for (size_t k=0;k<MeshGen::MaskCount;++k)
                stream[4*i+k] = uint8_t(std::lround(std::clamp(masks[i][k],0.f,1.f)*255));
    }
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

std::shared_ptr<const ShaderAsset> LoadMobileVariant(IShaderAssetLibrary& assets, const std::string& id)
{
    if (!assets.Contains(id)) return {};
    std::string detail;
    auto variant = assets.Load(id, detail);
    if (!variant && GLog) GLog->Warning("Optional shader %s unavailable: %s", id.c_str(), detail.c_str());
    return variant;
}

} // namespace

bool SceneDynamicRenderer::PbrProgramState::Bind(const std::shared_ptr<const ShaderAsset>& asset, std::string& error,
    const PbrVariants* variants)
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
    markingLodScale = program->Find(ShaderScope::Draw, "MarkingLodScale");

    baseTexture = program->FindShaderResource(ShaderValueType::Texture2D, "BaseTexture");
    normalMap = program->FindShaderResource(ShaderValueType::Texture2D, "NormalMap");
    ormMap = program->FindShaderResource(ShaderValueType::Texture2D, "OrmMap");
    emissiveMap = program->FindShaderResource(ShaderValueType::Texture2D, "EmissiveMap");
    alphaCutoff = program->Find(ShaderScope::Material, "AlphaCutoff");
    useMaterialFactors = program->Find(ShaderScope::Material, "UseMaterialFactors");
    mobileSolidMaterial = program->Find(ShaderScope::Material, "MobileSolidMaterial");
    metallicFactor = program->Find(ShaderScope::Material, "MetallicFactor");
    roughnessFactor = program->Find(ShaderScope::Material, "RoughnessFactor");
    baseColorFactor = program->Find(ShaderScope::Material, "BaseColorFactor");
    emissiveFactor = program->Find(ShaderScope::Material, "EmissiveFactor");
    lightReceiver = program->Find(ShaderScope::View, "LightReceiver");
    disableShadowReceive = program->Find(ShaderScope::Material, "DisableShadowReceive");
    normalScale = program->Find(ShaderScope::Material, "NormalScale");
    occlusionStrength = program->Find(ShaderScope::Material, "OcclusionStrength");
    paintTint = program->Find(ShaderScope::Material, "PaintTint");
    geometryEffects = program->Find(ShaderScope::Material, "GeometryEffects");
    drawLodLevel = program->Find(ShaderScope::Material, "DrawLodLevel");
    baseSampler = program->FindShaderResource(ShaderValueType::Sampler, "BaseSampler");
    if (variants)
    {
        auto bindVariant = [](const std::shared_ptr<const ShaderAsset>& source, const char* name)
            -> std::unique_ptr<PbrProgramState>
        {
            if (!source) return {};
            auto variant = std::make_unique<PbrProgramState>();
            std::string detail;
            if (!variant->Bind(source, detail))
            {
                if (GLog) GLog->Warning("SceneDynamicRenderer: %s shader unavailable: %s", name, detail.c_str());
                return {};
            }
            variant->bucket = name;
            return variant;
        };
        solid = bindVariant(variants->solid, "solid");
        compact = bindVariant(variants->compact, "compact");
        if (compact)
            compact->solid = bindVariant(variants->compactSolid, "compact-solid");
    }
    return true;
}

void SceneDynamicRenderer::PbrProgramState::SetTransform(const Matrix4f& transform, const Matrix4f& normal)
{
    if (world) object.Set(world, transform);
    if (normalTransform) object.Set(normalTransform, normal);
    if (solid) solid->SetTransform(transform, normal);
}

void SceneDynamicRenderer::PbrProgramState::SetMarkingLodScale(float scale)
{
    if (markingLodScale) object.Set(markingLodScale, scale);
    if (solid) solid->SetMarkingLodScale(scale);
}

void SceneDynamicRenderer::PbrProgramState::Reset()
{
    solid.reset();
    compact.reset();
    program.reset();
}

bool SceneDynamicRenderer::BindProgramHandles(std::string& error)
{
    reflective_.Reset();
    if (!standard_.Bind(shaderAsset_, error, &standardVariants_))
        return false;

    static_assert(sizeof(GltfStaticVertex)==48 && sizeof(GpuInstanceData)==64);
    auto setup = [](CVertexFactory& factory, bool instanced, bool masks)
    {
        factory = {};
        factory.AddVertexLayout({Vertex::TYPE_FLOAT3,Vertex::USAGE_POSITION,0});
        factory.AddVertexLayout({Vertex::TYPE_FLOAT3,Vertex::USAGE_NORMAL,0});
        factory.AddVertexLayout({Vertex::TYPE_FLOAT4,Vertex::USAGE_TANGENT,0});
        factory.AddVertexLayout({Vertex::TYPE_FLOAT2,Vertex::USAGE_TEXCOORD,0});
        if (masks)
            factory.AddVertexLayout({Vertex::TYPE_UBYTE4_UNORM,Vertex::USAGE_BLENDWEIGHT,0});
        factory.mStride = sizeof(GltfStaticVertex)+(masks?4:0);
        if (instanced)
        {
            factory.AddVertexLayout({Vertex::TYPE_FLOAT4,Vertex::USAGE_TEXCOORD,1,1,1});
            factory.AddVertexLayout({Vertex::TYPE_FLOAT4,Vertex::USAGE_TEXCOORD,2,1,1});
            factory.AddVertexLayout({Vertex::TYPE_FLOAT4,Vertex::USAGE_TEXCOORD,3,1,1});
            factory.AddVertexLayout({Vertex::TYPE_FLOAT4,Vertex::USAGE_COLOR,0,1,1});
            factory.mInstanceStride = sizeof(GpuInstanceData);
        }
    };
    setup(vertexFactory_,false,false);
    setup(instancedVertexFactory_,true,false);
    setup(maskedFactory_,false,true);
    setup(maskedInstancedFactory_,true,true);
    if (!masked_.Bind(maskedShaderAsset_, error, &maskedVariants_) ||
        !maskedInstanced_.Bind(maskedInstancedShaderAsset_, error, &maskedInstancedVariants_))
        return false;
    for (auto* state : {&masked_, &maskedInstanced_})
    {
        state->bucket = "masked";
        if (state->compact) state->compact->bucket = "compact-masked";
    }

    if (instancedShaderAsset_)
    {
        std::string instErr;
        if (!instanced_.Bind(instancedShaderAsset_, instErr, &instancedVariants_) && GLog)
            GLog->Warning("SceneDynamicRenderer: instanced shader bind failed: %s", instErr.c_str());
    }
    else
    {
        instanced_.Reset();
    }

    if (depthShaderAsset_)
    {
        std::string depErr;
        if (!depthStandard_.Bind(depthShaderAsset_, &vertexFactory_, depErr) && GLog)
            GLog->Warning("SceneDynamicRenderer: depth shader bind failed: %s", depErr.c_str());
    }
    else
    {
        depthStandard_.Reset();
    }

    if (depthInstancedShaderAsset_)
    {
        std::string depInstErr;
        if (!depthInstanced_.Bind(depthInstancedShaderAsset_, &instancedVertexFactory_, depInstErr) && GLog)
            GLog->Warning("SceneDynamicRenderer: instanced depth shader bind failed: %s", depInstErr.c_str());
    }
    else
    {
        depthInstanced_.Reset();
    }

    if (!cutout_.Bind(cutoutShaderAsset_, &vertexFactory_, error) ||
        !cutoutInstanced_.Bind(cutoutInstancedShaderAsset_, &instancedVertexFactory_, error))
        return false;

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
    if (IsMobileRender())
    {
        auto loadVariants = [&](const std::string& name, PbrVariants& variants, bool vertexMasks)
        {
            variants.compact = LoadMobileVariant(assets, name + "-compact");
            if (vertexMasks) return;
            variants.solid = LoadMobileVariant(assets, name + "-solid");
            variants.compactSolid = LoadMobileVariant(assets, name + "-compact-solid");
        };
        loadVariants("forward-pbr", standardVariants_, false);
        loadVariants("forward-pbr-instanced", instancedVariants_, false);
        loadVariants("forward-pbr-masked", maskedVariants_, true);
        loadVariants("forward-pbr-masked-instanced", maskedInstancedVariants_, true);
    }
    maskedShaderAsset_ = assets.Load("forward-pbr-masked",error);
    if (!maskedShaderAsset_) return false;
    maskedInstancedShaderAsset_ = assets.Load("forward-pbr-masked-instanced",error);
    if (!maskedInstancedShaderAsset_) return false;

    std::string instErr;
    instancedShaderAsset_ = assets.Load("forward-pbr-instanced", instErr);
    if (!instancedShaderAsset_ && GLog)
        GLog->Warning("SceneDynamicRenderer: optional 'forward-pbr-instanced' shader unavailable: %s", instErr.c_str());

    std::string depthErr;
    depthShaderAsset_ = assets.Load(DirectionalShadowPass::CasterShaderId, depthErr);
    std::string depthInstErr;
    depthInstancedShaderAsset_ = assets.Load(DirectionalShadowPass::InstancedCasterShaderId, depthInstErr);

    cutoutShaderAsset_ = assets.Load("directional-shadow-caster-mask", error);
    if (!cutoutShaderAsset_) return false;
    cutoutInstancedShaderAsset_ = assets.Load("directional-shadow-caster-mask-instanced", error);
    if (!cutoutInstancedShaderAsset_ || !BindProgramHandles(error))
    {
        Reset();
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
    reflective_.Reset();
    gpuDriven_.Reset();
    meshCache_.clear();
    failedGltfCache_.clear();
    failedProceduralCache_.clear();
    failedCatalogCache_.clear();
    instanceCache_.clear();
    ResetOwnedTextureGenerator();
    externalTextureGen_ = nullptr;
    surfaceLibrary_.clear();
    textureGenWarned_ = false;
    whiteTex_.reset();
    blackTex_.reset();
    flatNormalTex_.reset();
    textureCache_.Clear();
    masked_.Reset();
    maskedInstanced_.Reset();
    maskedShaderAsset_.reset();
    maskedInstancedShaderAsset_.reset();
    standard_.Reset();
    instanced_.Reset();
    depthStandard_.Reset();
    depthInstanced_.Reset();
    cutout_.Reset();
    cutoutInstanced_.Reset();
    cutoutShaderAsset_.reset();
    cutoutInstancedShaderAsset_.reset();
    shaderAsset_.reset();
    instancedShaderAsset_.reset();
    standardVariants_ = {};
    instancedVariants_ = {};
    maskedVariants_ = {};
    maskedInstancedVariants_ = {};
    depthShaderAsset_.reset();
    depthInstancedShaderAsset_.reset();
    initialized_ = false;
    deviceGeneration_ = 0;
}

void SceneDynamicRenderer::ResetOwnedTextureGenerator()
{
    surfaceBaker_.reset();
    advancedForWarmup_ = false;
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
    ownedTextureGen_.reset();
#endif
}

void SceneDynamicRenderer::SetTextureGenerator(TextureGenerator* external)
{
    if (externalTextureGen_!=external) surfaceBaker_.reset();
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
    if (IsMobileRender()) return false;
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
    if (IsMobileRender() || !GRenderDevice || !GRenderDevice->SupportsCompute())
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
    if (!model.proceduralMaterial_.empty() || !model.proceduralMaterialOverrides_.empty())
        ss << ":pm=" << model.proceduralMaterial_ << ":" << HashString64(model.proceduralMaterialOverrides_.dump());
    return ss.str();
}

std::string SceneDynamicRenderer::BuildProceduralKey(const ModelComponent& model,
    const ProceduralAssetLibrary* assets) const
{
    if (model.prefabGeometry_)
        return model.proceduralAsset_+":pm="+model.prefabMaterialVariant_;
    std::ostringstream ss;
    ss << "proc:" << model.proceduralAsset_;
    if (assets)
    {
        if (const auto* meshAsset = assets->FindMesh(model.proceduralAsset_))
            ss << "@a" << meshAsset->geometryHash;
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
    ss << ':' << HashString64(pStr) << ":pm=" << model.proceduralMaterial_ << ':' << HashString64(oStr);
    return ss.str();
}

void SceneDynamicRenderer::SetSurfaceLibrary(const std::filesystem::path& root)
{
    if (surfaceLibrary_ == root) return;
    surfaceBaker_.reset();
    surfaceLibrary_ = root;
}

TextureGen::SurfaceBaker* SceneDynamicRenderer::ResolveSurfaceBaker()
{
    if (!surfaceBaker_ && GRenderDevice && !surfaceLibrary_.empty())
    {
        // The archive reader and marking atlas uploader are independent of TextureGenerator.
        auto baker = std::make_shared<TextureGen::SurfaceBaker>(std::filesystem::path{});
        auto settings = baker->Settings();
        settings.storage.library = surfaceLibrary_;
        settings.archiveOnly = true;
        baker->Configure(settings, false, false);
        surfaceBaker_ = std::move(baker);
    }
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
    if (!IsMobileRender() && !surfaceBaker_ && GRenderDevice)
    {
        // Archive uploads and R8 markings do not require a compute pipeline.
        const auto pack = externalTextureGen_ ? externalTextureGen_->PackPath() :
            !texturePackPath_.empty() ? texturePackPath_ : DetectDefaultTexturePack();
        surfaceBaker_ = std::make_shared<TextureGen::SurfaceBaker>(pack);
    }
#endif
    return surfaceBaker_.get();
}

void SceneDynamicRenderer::RecordGeometryUpload(GpuMeshEntry& entry, std::size_t vertices, std::size_t indices)
{
    const uint64_t vertexBytes = vertices * (sizeof(GltfStaticVertex) + (entry.vertexMasks ? 4u : 0u));
    entry.geometryBytes = vertexBytes + indices * sizeof(std::uint32_t);
    vertexUploadBytes_ += vertexBytes;
    geometryUploadBytes_ += entry.geometryBytes;
}

std::uint64_t SceneDynamicRenderer::ResidentGeometryBytes() const
{
    std::unordered_set<const CGPUGeometryBuffer*> seen;
    std::uint64_t bytes = 0;
    for (const auto& item : meshCache_)
        if (item.second.buffer && seen.insert(item.second.buffer.get()).second)
            bytes += item.second.geometryBytes;
    return bytes;
}

nlohmann::json SceneDynamicRenderer::SurfaceStats() const
{
    auto result = surfaceBaker_ ? surfaceBaker_->Stats() : nlohmann::json::object();
    result["geometry_builds"] = geometryBuilds_;
    result["vertex_upload_bytes"] = vertexUploadBytes_;
    return result;
}

bool SceneDynamicRenderer::SurfaceTool(const nlohmann::json& request, nlohmann::json& result, std::string& error)
try
{
    auto* baker = ResolveSurfaceBaker();
    if (!baker) throw std::runtime_error("No surface baker available");
    const auto action=request.value("operation","configure");
    if (!surfaceLibrary_.empty() && (action != "configure" || request.contains("library_dir") ||
            request.contains("cache_dir")))
        throw std::runtime_error("This application uses a fixed prebaked surface library.");
    if (action=="bake" || action=="prewarm")
    {
        MeshGen::ProceduralMaterialDesc material;
        if (!MeshGen::ParseProceduralMaterial(request.value("material_name","default"),request.at("material"),material,error))
            return false;
        if (!material.surface) throw std::invalid_argument("Expected a material with physical texture outputs");
        auto path=std::filesystem::u8path(request.value("output_dir",""));
        result=baker->Save(material.surface,path,action=="prewarm");
        return true;
    }
    auto settings = baker->Settings();
    auto number = [&](const char* field, uint64_t fallback, uint64_t maximum) {
        if (!request.contains(field)) return fallback;
        const auto& n = request.at(field);
        if (!n.is_number_integer() || n<0 || n>maximum)
            throw std::invalid_argument(std::string("Out of range: ")+field);
        return n.get<uint64_t>();
    };
    settings.maxBytes = number("budget_bytes",settings.maxBytes,1ull<<40);
    settings.idleBytes = number("idle_bytes",settings.idleBytes,1ull<<40);
    settings.maxUploadBytes=number("max_upload_bytes",settings.maxUploadBytes,1ull<<30);
    settings.storage.cacheBytes=number("cache_bytes",settings.storage.cacheBytes,1ull<<40);
    if (request.contains("cache_dir"))
        settings.storage.cache=std::filesystem::u8path(request.at("cache_dir").get<std::string>());
    if (request.contains("library_dir"))
        settings.storage.library=std::filesystem::u8path(request.at("library_dir").get<std::string>());
    settings.tileEdge = uint32_t(number("tile_edge",settings.tileEdge,2048));
    settings.previewEdge = uint32_t(number("preview_edge",settings.previewEdge,2048));
    settings.maxDispatches = uint32_t(number("max_dispatches",settings.maxDispatches,4096));
    settings.targetMs = request.value("gpu_target_ms",settings.targetMs);
    settings.progressive = request.value("progressive",settings.progressive);
    settings.failAfter = request.value("fail_after",-1);
    baker->Configure(settings,request.value("retry",false),request.value("clear_cache",false));
    if (request.value("retry",false))
        for (auto& [key,entry]:meshCache_)
            if (entry.textureStatus && !entry.textureStatus->firstError.empty() && entry.bindings.empty())
                entry.materialRevision=0;
    result = SurfaceStats();
    return true;
}
catch (const std::exception& e)
{
    error=e.what();
    return false;
}

bool SceneDynamicRenderer::BuildProceduralGpuMaterials(GpuMeshEntry& entry,
    const std::vector<std::string>& slotNames,
    const MeshGen::ProceduralMaterialSet& matSet,
    std::string& error)
{
    entry.slotNames = slotNames;
    entry.bindings.clear();
    entry.materials.resize(slotNames.size());
    std::map<std::string,size_t> slots;
    for (size_t index=0; index<slotNames.size(); ++index)
    {
        const auto& slot = slotNames[index];
        auto [it, first] = slots.emplace(slot,entry.bindings.size());
        if (!first)
        {
            entry.bindings[it->second].indices.push_back(index);
            continue;
        }
        auto& pending = entry.bindings.emplace_back();
        pending.indices.push_back(index);
        pending.slot = slot;
        auto& gm = pending.next;
        const auto* desc = matSet.Find(slot);
        if (!desc && slot != "default") desc = matSet.Find("default");
        if (!desc)
        {
            if (!matSet.slots.empty()) pending.error = "No material for slot "+slot;
            continue;
        }
        pending.name = desc->name;
        pending.variant = desc->variant;
        gm.baseColorFactor = Vector4f(SrgbToLinear(desc->baseColor.x), SrgbToLinear(desc->baseColor.y),
            SrgbToLinear(desc->baseColor.z), desc->baseColor.w);
        gm.metallicFactor = desc->metallic;
        gm.roughnessFactor = desc->roughness;
        gm.emissiveFactor = Vector3f(SrgbToLinearHdr(desc->emissive.x), SrgbToLinearHdr(desc->emissive.y),
                                     SrgbToLinearHdr(desc->emissive.z));
        gm.published = true;
        gm.alphaCutoff = desc->alphaCutoff;
        gm.paint = desc->paintTint;
        gm.effects = desc->effects;
        if (desc->surface)
        {
            if (auto* baker = ResolveSurfaceBaker()) pending.request = baker->Request(desc->surface,!entry.materials[index].published);
            else pending.error = "No rendering device for PBR surfaces";
        }
    }
    UpdateSurfaceBindings(entry);
    return true;
}

void SceneDynamicRenderer::UpdateSurfaceBindings(GpuMeshEntry& entry)
{
    using namespace TextureGen;
    using nlohmann::json;
    bool changed = false;
    for (auto& binding : entry.bindings)
    {
        const auto& ticket = binding.request;
        const auto revision = ticket ? ticket->revision : 0;
        if (revision == binding.applied) continue;
        changed = true;
        binding.applied = revision;
        // All pointers and factors switch together. A failed new request
        // leaves the complete previously published set alive.
        GpuMaterial gm = binding.next;
        const auto& old = entry.materials[binding.indices.front()];
        if (old.published && (!binding.error.empty() || (ticket && !ticket->Ready())))
            continue;
        if (ticket && ticket->visible)
        {
            gm.baked = ticket->visible;
            gm.base = gm.baked->Get(Map::Base);
            gm.normal = gm.baked->Get(Map::Normal);
            gm.orm = gm.baked->Get(Map::Orm);
            gm.emissive = gm.baked->Get(Map::Emissive);
        }
        else if (ticket || !binding.error.empty())
        {
            gm.published = false;
            // No solid silhouettes or shadow casters for pending cutouts.
            if (gm.alphaCutoff>0.0f)
                gm.alphaCutoff=2.0f;
            else if (!ticket || !ticket->error.empty())
                gm.baseColorFactor = {0.55f,0.015f,0.42f,1};
        }
        for (auto index : binding.indices) entry.materials[index] = gm;
    }
    if (!changed) return;

    auto status = std::make_shared<MaterialTextureStatus>();
    std::set<const SurfaceTicket*> seen;
    for (const auto& binding : entry.bindings)
    {
        auto& ticket = binding.request;
        auto& gm = entry.materials[binding.indices.front()];
        json row = {{"slot",binding.slot},{"material",binding.name},{"variant",binding.variant},{"channels",json::object()},
            {"geometry_token",entry.geometryToken},{"vertex_stride",entry.vertexMasks ? 52 : 48},
            {"material_revision",entry.materialRevision}};
        const auto& error = ticket ? ticket->error : binding.error;
        if (!error.empty())
        {
            row["error"] = error;
            if (status->firstError.empty()) status->firstError = binding.slot + ": " + error;
        }
        if (ticket)
        {
            auto& plan = *ticket->target;
            auto& info = row["surface"] = ticket->Describe();
            info["outputs"] = plan.Describe(false).at("outputs");
            if (gm.baked && gm.baked!=ticket->visible)
            {
                info["visible"] = gm.baked->key;
                info["edge"] = gm.baked->edge;
                info["quality"] = "previous";
            }
            if (seen.insert(ticket.get()).second)
            {
                status->dispatches += ticket->dispatches;
                status->cacheHits += ticket->cacheHits;
            }
            for (const auto& [name,ch] : plan.channels)
            {
                ++status->channels;
                if (!error.empty()) ++status->failed;
                if (gm.baked) ++status->bound;
                auto& channel = row["channels"][name];
                channel = {{"source",ch.source},{"width",ch.width},{"height",ch.height},
                    {"status",!error.empty() ? "failed" : !ticket->Ready() ? "pending" :
                      ticket->source=="gpu" ? "generated":"cached"},
                    {"dispatches",ticket->dispatches},{"cache_hit",ticket->source!="gpu"},
                    {"temporary_bytes",ticket->temporaryBytes}};
                if (!error.empty()) channel["error"] = error;
            }
        }
        status->slots.push_back(std::move(row));
    }
    entry.textureStatus = std::move(status);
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
        const bool halfFormat = p.format == TextureOutput::RGBA16F;
        bool signedNormal = false;
        bool srgb = false;
        std::vector<uint8_t> raw;
        if (preview.surface)
        {
            auto* baker = ResolveSurfaceBaker();
            if (!baker) throw std::runtime_error("Surface baker unavailable");
            const auto before = baker->Stats().at("total_dispatches").get<uint64_t>();
            auto ticket = baker->BakeNow(preview.surface);
            raw = baker->Read(*ticket->visible,preview.output,preview.mip);
            const auto work = baker->Stats().at("total_dispatches").get<uint64_t>()-before;
            srgb = preview.channel=="auto" && (preview.output==TextureGen::Map::Base ||
                                               preview.output==TextureGen::Map::Emissive);
            result = {{"width",p.width},{"height",p.height},{"mip",preview.mip},
                {"output",TextureGen::MapNames[size_t(preview.output)]},{"channel",preview.channel},
                {"graph_node",request.value("graph_node","")},{"sample_encoding","linear"},
                {"format",halfFormat?"rgba16f":"rgba8"},{"estimated_dispatches",preview.surface->Work()},
                {"dispatches",work},{"cache_hit",work==0},{"surface",ticket->Describe()}};
        }
        else
        {
            const auto inputs = graph.RequiredInputs();
            if (!inputs.empty()) throw std::invalid_argument("Missing external 2D texture inputs: "+json(inputs).dump());
            auto* generator = ResolveTextureGenerator();
            if (!generator) throw std::runtime_error("TextureGen unavailable. Check compute support and shaderpack.");
            const auto texture = generator->Generate(graph,p);
            if (!texture) throw std::runtime_error("TextureGen returned no output");
            signedNormal = graph.IsSignedNormalOutput();
            srgb = preview.channel=="auto" && !signedNormal && !graph.IsScalarOutput();
            raw = ReadGeneratedTexture(*texture);
            result = {{"width",p.width},{"height",p.height},{"graph_node",graph.OutputName()},
                {"channel",preview.channel},{"seed",p.seed},{"tileable",p.tileable},
                {"format",halfFormat?"rgba16f":"rgba8"},{"estimated_dispatches",graph.Validate(p.tileable)}};
            AddGenerationStats(result,generator->LastStats());
        }
        if (raw.size()!=size_t(p.width)*p.height*(halfFormat?8:4))
            throw std::runtime_error("Unexpected TextureGen readback format");
        auto pixel = [&](std::size_t index) {
            std::array<float, 4> color{};
            if (halfFormat)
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
try
{
    using namespace TextureGen;
    outImages.clear();
    auto images = outImages;
    for (const auto& [slot,desc] : materials.slots)
    {
        if (desc.effects.x!=0 || desc.effects.y!=0 || desc.effects.z!=0 || desc.effects.w!=0)
            throw std::runtime_error(slot+": glTF export cannot represent per-vertex wear on shared UVs");
        if (!desc.surface) continue;
        auto* baker = ResolveSurfaceBaker();
        if (!baker) throw std::runtime_error("PBR baking requires compute and a texturegen shaderpack");
        auto ticket = baker->BakeNow(desc.surface);
        const auto& set = *ticket->visible;
        auto read = [&](Map map)
        {
            const auto& size = set.images[size_t(map)]->size;
            return MeshGen::BakedTextureImage{int(size.width),int(size.height),baker->Read(set,map,0)};
        };
        MeshGen::BakedMaterialImages baked;
        MeshGen::BakedTextureImage orm;
        if (set.Get(Map::Orm)) orm = read(Map::Orm);
        auto encode = [](float linear) {
            return uint8_t(std::lround(LinearToSrgb(std::clamp(linear,0.f,1.f))*255));
        };
        if (set.Get(Map::Base))
        {
            auto base = read(Map::Base);
            for (size_t i=0;i<base.rgba.size();i+=4)
            {
                const auto paint = desc.surface->paint ? orm.rgba.at(i+3)/255.f : 0.f;
                for (size_t c=0;c<3;++c)
                    base.rgba[i+c] = encode(base.rgba[i+c]/255.f + paint*(desc.paintTint[c]-1.f));
            }
            baked.baseColorSrgb = std::move(base);
        }
        if (set.Get(Map::Normal))
        {
            auto normal = read(Map::Normal);
            for (size_t i=1;i<normal.rgba.size();i+=4) normal.rgba[i] = 255-normal.rgba[i];
            baked.normalUnorm = std::move(normal);
        }
        if (set.Get(Map::Orm))
        {
            for (size_t i=3;i<orm.rgba.size();i+=4) orm.rgba[i]=255;
            if (desc.surface->Has("ao")) baked.occlusion=orm;
            if (desc.surface->Has("roughness") || desc.surface->Has("metallic"))
                baked.metallicRoughness = std::move(orm);
        }
        if (set.Get(Map::Emissive))
        {
            auto light = read(Map::Emissive);
            const auto count = size_t(light.width)*light.height;
            std::vector<uint8_t> srgb(count*4,255);
            for (size_t i=0;i<count;++i)
                for (size_t c=0;c<3;++c)
                {
                    float value;
                    if (desc.surface->hdr)
                    {
                        uint16_t half;
                        std::memcpy(&half,light.rgba.data()+i*8+c*2,2);
                        value=HalfToFloat(half);
                        if (value>1) throw std::runtime_error(slot+": HDR emissive exceeds glTF PNG range");
                    }
                    else value=light.rgba[i*4+c]/255.f;
                    srgb[i*4+c] = encode(value);
                }
            light.rgba = std::move(srgb);
            baked.emissiveSrgb = std::move(light);
        }
        images.emplace(slot,std::move(baked));
    }
    outImages = std::move(images);
    return true;
}
catch (const std::exception& e)
{
    error=e.what();
    return false;
}

// Binding identity is independent of the shape and upload. Revisions of
// unrelated assets never enter the signature. JSON values include slot names.
static uint64_t BindingSignature(const nlohmann::json& slots, const ModelComponent& model,
                                 const ProceduralAssetLibrary* library)
{
    std::string data = slots.dump()+"|"+model.proceduralMaterial_+"|"+model.proceduralMaterialOverrides_.dump();
    auto add = [&](const std::string& name)
    {
        if (library)
            if (auto* material=library->FindMaterial(name))
                data += "/"+name+"@"+std::to_string(material->revision);
    };
    add(model.proceduralMaterial_);
    for (const auto* map : {&slots,&model.proceduralMaterialOverrides_})
        for (const auto& slot : *map)
            if (slot.is_string()) add(slot.get_ref<const std::string&>());
    return HashString64(data);
}

bool SceneDynamicRenderer::CheckMaterials(const ModelComponent& model, const ProceduralAssetLibrary& assets,
    std::string& error) const
{
    if (model.source_ != ModelSource::Procedural && (model.source_ != ModelSource::Primitive ||
        (model.proceduralMaterial_.empty() && model.proceduralMaterialOverrides_.empty())))
        return true;
    const auto it = meshCache_.find(ResolveMeshKey(model, &assets));
    if (it == meshCache_.end() || !it->second.buffer)
    {
        error = "Procedural materials have not been prepared. Run texture.wait with scope=all before finalizing.";
        return false;
    }
    const auto& entry = it->second;
    if (entry.textureStatus && !entry.textureStatus->firstError.empty())
    {
        error = entry.textureStatus->firstError;
        return false;
    }
    if (model.prefabGeometry_ && model.prefabGeometry_->markingPage)
    {
        if (entry.sharedTextures.empty() || !entry.sharedTextures.front() || !entry.textureStatus ||
            entry.textureStatus->slots.empty() || entry.textureStatus->slots.front().value("marking_page", "") !=
                model.prefabGeometry_->markingPage->key)
        {
            error = "Marking atlas is not ready.";
            return false;
        }
        return true;
    }
    const auto* asset = model.source_ == ModelSource::Procedural && !model.prefabGeometry_ ?
        assets.FindModelMesh(model.proceduralAsset_) : nullptr;
    const auto& slots = model.prefabGeometry_ ? model.prefabGeometry_->materials :
                        asset ? asset->materials : entry.fileMaterials;
    if (entry.materialRevision != BindingSignature(slots, model, &assets))
    {
        error = "Material bindings are stale. Run texture.wait with scope=all before finalizing.";
        return false;
    }
    for (const auto& binding : entry.bindings)
    {
        const auto& ticket = binding.request;
        if (!ticket) continue;
        // A preview or the previous material can still be visible while the
        // replacement is pending. Require the actual published target.
        if (!ticket->Ready() || std::any_of(binding.indices.begin(), binding.indices.end(),
                [&](size_t index) { return entry.materials[index].baked != ticket->visible; }))
        {
            error = binding.slot + ": " + (ticket->error.empty() ?
                "target surface is not ready. Run texture.wait with scope=all before finalizing." : ticket->error);
            return false;
        }
    }
    return true;
}

SceneDynamicRenderer::GpuMeshEntry* SceneDynamicRenderer::GetOrCreatePrimitive(
    const ModelComponent& model, const ProceduralAssetLibrary* assets, std::string& error)
{
    const std::string key = BuildPrimitiveKey(model, assets);
    auto [it, created] = meshCache_.try_emplace(key);
    auto& entry = it->second;
    if (created)
    {
        const std::string geometryKey = key.substr(0,key.find(":pm="));
        if (!ReuseGeometry(geometryKey,entry))
        {
            const auto data = GenerateProceduralMesh(model.primitiveKind_,model.primitiveSize_,model.primitiveSegments_);
            entry.buffer = BuildGpuBuffer(data.vertices,data.indices,vertexFactory_);
            if (!entry.buffer)
            {
                meshCache_.erase(it);
                error = "Failed to build GPU buffer for primitive mesh.";
                return nullptr;
            }
            entry.bounds = data.bounds;
            entry.boundingSphere = BoundingSphereFromAabb(data.bounds);
            entry.vertexCount = data.vertices.size();
            entry.triangleCount = data.indices.size()/3;
            entry.subMeshes.push_back(GpuSubMesh{0,0,uint32_t(data.indices.size()),-1});
            entry.lods.push_back(GpuLodLevel{0u,1u,1.f});
            entry.geometryKey = geometryKey;
            entry.geometryToken = ++geometryBuilds_;
            RecordGeometryUpload(entry, data.vertices.size(), data.indices.size());
        }
        entry.subMeshes.front().materialIndex = -1;
    }
    if (!model.proceduralMaterial_.empty() || !model.proceduralMaterialOverrides_.empty())
    {
        const auto signature = BindingSignature(entry.fileMaterials,model,assets);
        if (created || signature!=entry.materialRevision)
        {
            entry.materialRevision = signature;
            MeshGen::ProceduralMaterialSet set;
            if (MergeProceduralMaterialDefs(entry.fileMaterials,model.proceduralMaterial_,model.proceduralMaterialOverrides_,
                                           assets,set,error))
            {
                BuildProceduralGpuMaterials(entry,{"default"},set,error);
                entry.subMeshes.front().materialIndex = 0;
            }
            else entry.textureStatus = MaterialError(error);
        }
    }
    entry.lastUseFrame = frameCounter_;
    return &entry;
}

bool SceneDynamicRenderer::ReuseGeometry(const std::string& key, GpuMeshEntry& entry)
{
    for (const auto& kv : meshCache_)
    {
        const auto& src = kv.second;
        if (!src.buffer || src.geometryKey!=key) continue;
        entry.geometryKey = key;
        entry.geometryToken = src.geometryToken;
        entry.vertexMasks = src.vertexMasks;
        entry.buffer = src.buffer;
        entry.geometryBytes = src.geometryBytes;
        entry.subMeshes = src.subMeshes;
        entry.lods = src.lods;
        entry.bounds = src.bounds;
        entry.boundingSphere = src.boundingSphere;
        entry.vertexCount = src.vertexCount;
        entry.triangleCount = src.triangleCount;
        entry.slotNames = src.slotNames;
        entry.fileMaterials = src.fileMaterials;
        return true;
    }
    return false;
}

SceneDynamicRenderer::GpuMeshEntry* SceneDynamicRenderer::GetOrCreateProcedural(
    const ModelComponent& model, const ProceduralAssetLibrary* assets, std::string& error)
{
    if (model.proceduralAsset_.empty()) return nullptr;
    const auto* asset = !model.prefabGeometry_ && assets ? assets->FindModelMesh(model.proceduralAsset_) : nullptr;
    auto bindMaterials = [&](GpuMeshEntry& entry)
    {
        if (model.prefabGeometry_ && model.prefabGeometry_->markingPage)
        {
            if (entry.materialRevision) return;
            const auto& page=*model.prefabGeometry_->markingPage;
            entry.materialRevision=1;
            try
            {
                auto* baker=ResolveSurfaceBaker();
                if (!baker) throw std::runtime_error("Marking page requires GPU textures");
                const auto color=model.prefabGeometry_->ink;
                auto& atlas=entry.sharedTextures.emplace_back(baker->UploadMarkings(page));
                GpuMaterial gm;
                gm.base=atlas.get();
                gm.paint.w=-1;
                gm.baseColorFactor={SrgbToLinear(color.x),SrgbToLinear(color.y),SrgbToLinear(color.z),1};
                gm.roughnessFactor=.65f;
                gm.doubleSided=true;
                gm.alphaCutoff=.4f;
                entry.materials.assign(entry.slotNames.size(),gm);
                auto status=std::make_shared<MaterialTextureStatus>();
                status->slots.push_back({{"slot","ink"},{"marking_page",page.key},{"atlas_bytes",page.Bytes()},
                    {"geometry_token",entry.geometryToken},{"glyphs",entry.triangleCount/2}});
                entry.textureStatus=std::move(status);
            }
            catch (const std::exception& e)
            {
                entry.textureStatus=MaterialError(e.what());
                entry.materials.assign(entry.slotNames.size(),GpuMaterial{});
                for (auto& m:entry.materials) m.alphaCutoff=2;
            }
            return;
        }
        const auto& slots = model.prefabGeometry_ ? model.prefabGeometry_->materials :
                            asset ? asset->materials : entry.fileMaterials;
        const auto signature = BindingSignature(slots,model,assets);
        if (signature==entry.materialRevision) return;
        entry.materialRevision = signature;
        MeshGen::ProceduralMaterialSet set;
        std::string why;
        if (MergeProceduralMaterialDefs(slots,model.proceduralMaterial_,model.proceduralMaterialOverrides_,
                                        assets,set,why,model.prefabMaterialVariant_))
            BuildProceduralGpuMaterials(entry,entry.slotNames,set,why);
        else
        {
            entry.textureStatus = MaterialError(why);
            if (error.empty()) error = why;
        }
    };

    const std::string key = BuildProceduralKey(model, assets);
    if (const auto it = meshCache_.find(key); it != meshCache_.end())
    {
        auto& cached = it->second;
        bindMaterials(cached);
        cached.lastUseFrame = frameCounter_;
        return &cached;
    }
    const auto geometryKey = key.substr(0,key.find(":pm="));
    GpuMeshEntry entry;
    entry.lastUseFrame = frameCounter_;
    if (ReuseGeometry(geometryKey,entry))
    {
        bindMaterials(entry);
        return &meshCache_.emplace(key,std::move(entry)).first->second;
    }
    if (const auto fit = failedProceduralCache_.find(key);
        fit != failedProceduralCache_.end() && fit->second == model.geometryRevision_)
        return nullptr;

    MeshGen::MeshGraph graph;
    const auto* prepared = asset ? asset->PreparedModel(model.proceduralParams_) : nullptr;
    nlohmann::json assetMaterials = nlohmann::json::object();
    if (model.prefabGeometry_)
        assetMaterials = model.prefabGeometry_->materials;
    else if (asset)
    {
        if (!prepared && !MeshGen::MeshGraph::FromJson(asset->meshGraph, graph, error))
        {
            failedProceduralCache_[key] = model.geometryRevision_;
            return nullptr;
        }
        assetMaterials = asset->materials;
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

    std::vector<std::string> slotNames;
    std::vector<MeshGen::VertexMasks> masks;
    std::vector<GltfStaticVertex> vertices;
    std::vector<std::uint32_t> indices;
    auto append = [&](const MeshGen::ProceduralModelData& data, float threshold)
    {
        if (entry.lods.empty())
        {
            entry.vertexCount = data.vertices.size();
            entry.triangleCount = data.indices.size() / 3;
        }
        if (!data.masks.empty())
        {
            masks.resize(vertices.size());
            masks.insert(masks.end(),data.masks.begin(),data.masks.end());
        }
        else if (!masks.empty()) masks.resize(vertices.size()+data.vertices.size());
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
            if (level.sharedIndexCount)
            {
                const auto first = static_cast<uint32_t>(entry.subMeshes.size());
                entry.lods.push_back({first, 1u, level.threshold});
                auto submesh = entry.subMeshes.front();
                submesh.indexCount = level.sharedIndexCount;
                entry.subMeshes.push_back(submesh);
                continue;
            }
            append(level.mesh, level.threshold);
            vertices.insert(vertices.end(), level.mesh.vertices.begin(), level.mesh.vertices.end());
            indices.insert(indices.end(), level.mesh.indices.begin(), level.mesh.indices.end());
        }
    }
    else if (prepared)
    {
        append(*prepared, 1.0f);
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
    entry.vertexMasks = !masks.empty();
    const auto& uploadVertices = prepared ? prepared->vertices : vertices;
    const auto& uploadIndices = prepared ? prepared->indices : indices;
    auto buffer = BuildGpuBuffer(uploadVertices, uploadIndices, entry.vertexMasks ? maskedFactory_ : vertexFactory_, masks);
    if (!buffer)
    {
        error = "Failed to build GPU buffer for procedural model: " + model.proceduralAsset_;
        failedProceduralCache_[key] = model.geometryRevision_;
        return nullptr;
    }
    failedProceduralCache_.erase(key);

    entry.buffer = std::move(buffer);
    entry.boundingSphere = BoundingSphereFromAabb(entry.bounds);

    entry.geometryToken = ++geometryBuilds_;
    entry.geometryKey = geometryKey;
    entry.slotNames = std::move(slotNames);
    if (!asset && !model.prefabGeometry_) entry.fileMaterials = std::move(assetMaterials);
    RecordGeometryUpload(entry, uploadVertices.size(), uploadIndices.size());
    bindMaterials(entry);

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
    RecordGeometryUpload(entry, scene.vertices.size(), scene.indices.size());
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
    RecordGeometryUpload(entry, meshData.vertices.size(), meshData.indices.size());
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

bool SceneDynamicRenderer::Prepare(ExtractedRenderScene& extracted, std::string& error,
    std::vector<ExtractedModelDraw>* shadowOnly, std::vector<ExtractedModelDraw>* reflected,
    Warmup* warmup)
{
    if (!initialized_ || !GRenderDevice)
        return true;

    EnsureDefaults();
    const bool advanced = std::exchange(advancedForWarmup_, false);
    if (warmup)
    {
        warmup->frameGeometryUpload = 0;
        if (warmup->ready) return true;
        auto& live = warmup->live;
        if (!warmup->models)
        {
            texturePackPath_ = live.texturePackPath_;
            surfaceLibrary_ = live.surfaceLibrary_;
            live.ResolveSurfaceBaker();
            surfaceBaker_ = live.surfaceBaker_;
        }
        if (surfaceBaker_ != live.surfaceBaker_)
        {
            error = "Texture generator changed while preparing scene.";
            return false;
        }
    }
    ++frameCounter_;
    bool boundsChanged = false;
    std::vector<std::pair<ExtractedModelDraw*,GpuMeshEntry*>> materialDraws;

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
        if (!warmup && surfaceBaker_ && !entry->bindings.empty())
        {
            materialDraws.emplace_back(&draw,entry);
            const auto center = (draw.worldBounds.vMin+draw.worldBounds.vMax)*0.5f;
            const float radius = (draw.worldBounds.vMax - center).Length();
            const float distance = (center - extracted.camera.eye).Length();
            // Rank by apparent size. A grouped yard whose center is far away
            // may still contain the closest objects in the view.
            const float priority = affectsVisibleBounds ?
                (std::max)(0.f, distance - radius) / (std::max)(radius, .01f) : 1e30f;
            if (!advanced)
                for (const auto& binding : entry->bindings)
                    surfaceBaker_->Touch(binding.request,priority);
        }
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

    if (warmup)
    {
        // The snapshot is stable. Continue from the previous draw rather than
        // resolving every graph and file reference for every resource frame.
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        const auto first = warmup->models;
        const auto bytes = geometryUploadBytes_;
        const auto limit = surfaceBaker_ ? surfaceBaker_->Settings().maxUploadBytes : (8ull << 20);
        while (warmup->models < extracted.dynamicModels.size())
        {
            auto& draw = extracted.dynamicModels[warmup->models];
            prepareOne(draw, true);
            if (!draw.meshReady || !error.empty() ||
                (draw.textureStatus && !draw.textureStatus->firstError.empty()))
            {
                if (error.empty() && draw.textureStatus) error = draw.textureStatus->firstError;
                if (error.empty()) error = "Missing GPU mesh";
                error = draw.node->Path() + ": " + error;
                return false;
            }
            ++warmup->models;
            // A single mesh upload cannot be split. Always allow one to make progress.
            warmup->frameGeometryUpload = geometryUploadBytes_ - bytes;
            if (warmup->models-first >= 64 || warmup->frameGeometryUpload >= limit ||
                Clock::now()-start >= std::chrono::milliseconds(2)) break;
        }
    }
    else
        for (auto& draw : extracted.dynamicModels)
            prepareOne(draw, true);
    for (auto& draw : extracted.offFrustumInstancedModels)
        prepareOne(draw, false);
    if (reflected)
        for (auto& draw : *reflected)
            prepareOne(draw, false);
    // Offscreen meshes may never have appeared in the camera cache, or may have been evicted.
    // Instanced containers were already prepared above for GPU culling and CPU fallback.
    if (shadowOnly)
        for (auto& draw : *shadowOnly)
            if (!draw.instances) prepareOne(draw, false);

    if (surfaceBaker_)
    {
        if (warmup)
        {
            // SurfaceBaker retires untouched jobs. Include hidden candidate
            // geometry as well as all still visible requests from the live view.
            auto& live = warmup->live;
            for (const auto& item : live.meshCache_)
                if (item.second.lastUseFrame == live.frameCounter_)
                    for (const auto& binding : item.second.bindings)
                        surfaceBaker_->Touch(binding.request, 0.f);
            for (const auto& item : meshCache_)
                for (const auto& binding : item.second.bindings)
                    surfaceBaker_->Touch(binding.request, 1.f);
            live.advancedForWarmup_ = true;
        }
        if (!advanced) surfaceBaker_->Advance();
        for (const auto& [draw,entry] : materialDraws)
        {
            UpdateSurfaceBindings(*entry);
            draw->textureStatus = entry->textureStatus;
        }
    }

    if (warmup)
    {
        std::unordered_set<const TextureGen::SurfaceTicket*> seen;
        warmup->readySurfaces = 0;
        for (auto& item : meshCache_)
        {
            auto& entry = item.second;
            entry.lastUseFrame = frameCounter_;
            UpdateSurfaceBindings(entry);
            if (entry.textureStatus && !entry.textureStatus->firstError.empty())
            {
                error = item.first + ": " + entry.textureStatus->firstError;
                return false;
            }
            for (const auto& binding : entry.bindings)
                if (binding.request && seen.insert(binding.request.get()).second && binding.request->Ready())
                    ++warmup->readySurfaces;
        }
        warmup->surfaces = seen.size();
        if (warmup->models < extracted.dynamicModels.size() || warmup->readySurfaces != warmup->surfaces)
            return true;
    }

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
    if (!SyncGpuDriven(extracted, gpuSyncErr))
    {
        // The previous managed set and its indirect arguments are stale.
        // Clear it before selecting the CPU fallback for this frame.
        std::string resetError;
        if (!gpuDriven_.SyncInputs({}, resetError))
        {
            error = resetError.empty() ? gpuSyncErr : resetError;
            return false;
        }
        if (GLog)
            GLog->Warning("GPU-driven batches unavailable, using CPU instances: %s", gpuSyncErr.c_str());
    }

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

    if (warmup)
    {
        for (const auto& draw : extracted.dynamicModels)
            if (draw.instances && draw.instanceCount != draw.instances->InstanceCount())
            {
                error = draw.node->Path() + ": instance upload failed.";
                return false;
            }
        warmup->ready = true;
    }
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
        // Per-surface receiver programs cannot be folded into an ordinary PBR batch.
        if (!draw.instances && (draw.model->planarReceiver_ || draw.model->ssrReceiver_)) return;
        // Local shadow tiles and per-layer casters need independent caster
        // lists. Keep them on the regular instanced path with their own masks.
        if (draw.model->castShadow_ && (draw.model->shadowMask_ != 0xffff ||
            (extracted.postProcess && extracted.postProcess->localShadowSize_ &&
                extracted.postProcess->shadowMode_ != SceneShadowMode::Off &&
                extracted.lighting.requested && extracted.lighting.fallback.empty() &&
                extracted.lighting.localShadows))) return;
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
        in.materialOverride.lightMask = draw.model->lightMask_;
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
    if (depthStandard_)
    {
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
                    sm.baseVertex, sm.firstIndex, static_cast<int32>(sm.indexCount), entry.vertexMasks ? &maskedFactory_ : &vertexFactory_);
                op.debugName = "StaticOccluderDepth";
                if (!depthStandard_.Draw(op, extracted.camera.viewProj, draw.world))
                {
                    error = "Static depth prepass draw failed.";
                    return false;
                }
            }
        }
    }

    // 2. Large GPU-driven occluder instance clusters (culled by Stage 1a Frustum-only pass).
    // Skip while FreezeCulling is active so frozen main-view indirect buffers are never reused as depth occluders.
    if (gpuActive && !gpuDriven_.IsFrozenMainActive() && settings.occluderInstances &&
        gpuDriven_.HasOccluderBatches() && depthInstanced_)
    {
        const GPUBuffer* argsBuf = gpuDriven_.IndirectArgsBuffer();
        const GPUBuffer* visBuf = gpuDriven_.VisibleInstancesBuffer();
        if (argsBuf && visBuf)
        {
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
                        ind.vertexFactory = meshCache_.at(batch.meshKey).vertexMasks ? &maskedInstancedFactory_ : &instancedVertexFactory_;
                        ind.primType = RenderOperator::PT_TRIANGLELIST;
                        ind.debugName = "GpuOccluderDepthIndirect";
                        if (!depthInstanced_.DrawIndirect(ind, extracted.camera.viewProj))
                        {
                            error = "Indirect depth prepass draw failed.";
                            return false;
                        }
                    }
                }
            }
        }
    }
    return true;
}

const SceneDynamicRenderer::GpuMaterial* SceneDynamicRenderer::CutoutMaterial(
    const GpuMeshEntry& entry, const GpuSubMesh& submesh, bool overrideMaterial)
{
    if (overrideMaterial || submesh.materialIndex < 0 ||
        static_cast<size_t>(submesh.materialIndex) >= entry.materials.size())
        return nullptr;
    const auto& material = entry.materials[submesh.materialIndex];
    return material.alphaCutoff > 0 ? &material : nullptr;
}

bool SceneDynamicRenderer::DrawGpuShadowCasters(const Matrix4f& lightWorldToClip, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("SceneDynamicRenderer::DrawGpuShadowCasters", ProfileCategory::Shadow);
    error.clear();
    if (!initialized_ || !gpuDriven_.IsAvailable() || !gpuDriven_.HasBatches() ||
        !gpuDriven_.HasShadowBatches() || !depthInstanced_)
        return true;

    const GPUBuffer* argsBuf = gpuDriven_.ShadowArgsBuffer();
    const GPUBuffer* visBuf = gpuDriven_.ShadowInstancesBuffer();
    if (!argsBuf || !visBuf)
        return true;


    for (const auto& batch : gpuDriven_.Batches())
    {
        if (!batch.castsShadow || !batch.geometry)
            continue;
        const auto& entry = meshCache_.at(batch.meshKey);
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
                ind.vertexFactory = meshCache_.at(batch.meshKey).vertexMasks ? &maskedInstancedFactory_ : &instancedVertexFactory_;
                ind.primType = RenderOperator::PT_TRIANGLELIST;
                ind.debugName = "GpuShadowIndirect";
                const auto first = l < entry.lods.size() ? entry.lods[l].firstSubMesh : 0u;
                const auto* mask = CutoutMaterial(entry, entry.subMeshes.at(first + s),
                    batch.materialOverride.overrideMaterial);
                if (mask && mask->alphaCutoff > mask->baseColorFactor.w)
                    continue;
                const bool ok = mask ?
                    cutoutInstanced_.DrawIndirect(ind, lightWorldToClip, mask->base ? mask->base : whiteTex_.get(),
                        mask->alphaCutoff, mask->baseColorFactor.w) :
                    depthInstanced_.DrawIndirect(ind, lightWorldToClip);
                if (!ok)
                {
                    error = "Indirect shadow draw failed.";
                    return false;
                }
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
    const std::vector<ExtractedModelDraw>* extraShadowOnly)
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
        CVertexFactory* factory = it->second.vertexMasks ? &maskedFactory_ : &vertexFactory_;
        if (draw.instances)
        {
            const auto instIt = instanceCache_.find(draw.nodeId);
            if (instIt == instanceCache_.end() || !instIt->second.buffer || instIt->second.instanceCount == 0u)
                return;
            instBuf = instIt->second.buffer.get();
            instCount = instIt->second.instanceCount;
            factory = it->second.vertexMasks ? &maskedInstancedFactory_ : &instancedVertexFactory_;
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
            caster.worldBounds = draw.worldBounds;
            caster.shadowMask = draw.model->shadowMask_;
            if (const auto* mask = CutoutMaterial(entry, sm, draw.model->overrideMaterial_))
            {
                if (mask->alphaCutoff > mask->baseColorFactor.w)
                    continue;
                caster.opacity = mask->base ? mask->base : whiteTex_.get();
                caster.opacityScale = mask->baseColorFactor.w;
                caster.cutoff = mask->alphaCutoff;
                caster.cutout = instBuf ? &cutoutInstanced_ : &cutout_;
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
    if (state.solid && !BindCommonViewState(*state.solid, extracted, environment, shadowFrame, fog, vizMode, error))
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
    if (!extracted.lighting.Bind(*state.program, state.view, state.material, extracted.lightRig))
    {
        error = "Failed to bind analytic and clustered lighting.";
        return false;
    }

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

SceneDynamicRenderer::PbrProgramState& SceneDynamicRenderer::BindSubMaterial(PbrProgramState& regular,
    const GpuMeshEntry& entry, const GpuSubMesh& sm, const GpuDrivenMaterialOverride& factors,
    uint32_t lodIndex, bool& isNoCull, bool& useOverride)
{
    static constexpr RasterizerDesc kBackCull{true,CullMode::Back,FillMode::Solid};
    static constexpr RasterizerDesc kNoCull{true,CullMode::None,FillMode::Solid};
    useOverride = factors.overrideMaterial ||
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
    Vector4f tint{1,1,1,0}, effects{0,0,0,0};
    Vector4f baseFactor{1.0f, 1.0f, 1.0f, 1.0f};
    Vector4f emiFactor{0.0f, 0.0f, 0.0f, 1.0f};

    if (useOverride)
    {
        baseFactor = Vector4f(
            SrgbToLinear(factors.baseColor.x),
            SrgbToLinear(factors.baseColor.y),
            SrgbToLinear(factors.baseColor.z),
            std::clamp(factors.baseColor.w, 0.0f, 1.0f));
        metFactor = std::clamp(factors.metallic, 0.0f, 1.0f);
        roughFactor = std::clamp(factors.roughness, 0.04f, 1.0f);
        if (factors.emissive.LengthSQ() > 1e-6f)
        {
            emiFactor = Vector4f(
                SrgbToLinearHdr(factors.emissive.x),
                SrgbToLinearHdr(factors.emissive.y),
                SrgbToLinearHdr(factors.emissive.z),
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
        tint = gm.paint;
        if (entry.vertexMasks) effects = gm.effects;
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

    bool solid = false;
    if (regular.mobileSolidMaterial)
    {
        // Inspect resolved bindings, including procedural slots with no maps.
        // A user-supplied texture of any size must still take the sampled path.
        solid = baseTex && nrmTex && emiTex &&
            baseTex == whiteTex_.get() && ormTex == whiteTex_.get() && nrmTex == flatNormalTex_.get() &&
            (emiTex == whiteTex_.get() || emiTex == blackTex_.get()) &&
            cutoff <= 0.0f && tint.w == 0.0f &&
            effects.x == 0.0f && effects.y == 0.0f && effects.z == 0.0f && effects.w == 0.0f;
        if (solid && emiTex == blackTex_.get())
            emiFactor = Vector4f(0, 0, 0, 1);
    }
    auto& state = solid && regular.solid ? *regular.solid : regular;
    FrameCapture::Material(state.bucket);
    if (state.mobileSolidMaterial) state.material.Set(state.mobileSolidMaterial, solid ? 1.0f : 0.0f);
    if (state.paintTint) state.material.Set(state.paintTint,tint);
    if (state.geometryEffects) state.material.Set(state.geometryEffects,effects);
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
    if (state.lightReceiver) state.view.Set(state.lightReceiver, ViewLights::Receiver(factors.lightMask, factors.receiveShadow));
    if (state.disableShadowReceive) state.material.Set(state.disableShadowReceive, factors.receiveShadow ? 0.0f : 1.0f);
    if (state.normalScale) state.material.Set(state.normalScale, nrmScale);
    if (state.occlusionStrength) state.material.Set(state.occlusionStrength, occStrength);
    if (state.drawLodLevel) state.material.Set(state.drawLodLevel, static_cast<float>(lodIndex));
    return state;
}

void SceneDynamicRenderer::DrawModelEntry(PbrProgramState& state,
    const ExtractedModelDraw& draw,
    const GpuMeshEntry& entry,
    std::uint32_t lodIndex,
    const GPUBuffer* instanceBuffer,
    std::uint32_t instanceCount,
    CVertexFactory& factory)
{
    state.SetTransform(draw.world, draw.normalTransform);

    static constexpr RasterizerDesc kBackCull{true, CullMode::Back, FillMode::Solid};
    const GpuDrivenMaterialOverride factors{draw.model->overrideMaterial_,draw.model->baseColor_,draw.model->metallic_,
        draw.model->roughness_,draw.model->emissive_,draw.model->receiveShadow_,draw.model->lightMask_};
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
        bool useOverride;
        auto& bound = BindSubMaterial(state,entry,sm,factors,lodIndex,isNoCull,useOverride);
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
        if (bound.program->Draw(op, bound.view, bound.material, bound.object))
        {
            ++draw.submittedDraws;
            if (useOverride)
                ++draw.solidDraws;
        }
    }
    if (isNoCull)
        GRenderDevice->SetRasterizerState(kBackCull);
}

bool SceneDynamicRenderer::PrepareReflections(IShaderAssetLibrary& assets, std::string& error)
{
    if (reflective_.program) return true;
    auto asset = assets.Load("forward-pbr-reflections", error);
    if (!asset) return false;
    // BindSubMaterial selects the solid program only after resolving every
    // material slot. Textured and clipped receivers keep the full shader.
    PbrVariants variants;
    if (IsMobileRender())
    {
        variants.solid = LoadMobileVariant(assets, "forward-pbr-reflections-solid");
        variants.compact = LoadMobileVariant(assets, "forward-pbr-reflections-compact");
        variants.compactSolid = LoadMobileVariant(assets, "forward-pbr-reflections-compact-solid");
    }
    if (!reflective_.Bind(asset, error, &variants)) return false;
    reflective_.bucket = "reflection";
    if (reflective_.solid) reflective_.solid->bucket = "reflection-solid";
    if (reflective_.compact)
    {
        reflective_.compact->bucket = "reflection-compact";
        if (reflective_.compact->solid) reflective_.compact->solid->bucket = "reflection-compact-solid";
    }
    return true;
}

bool SceneDynamicRenderer::DrawOpaque(const ExtractedRenderScene& extracted,
    const StudioEnvironment& environment,
    const DirectionalShadowFrame* shadowFrame,
    const FogSettings* fog,
    RenderVisualizationMode vizMode,
    std::string& error, const ReflectionView* reflection, bool capture)
{
    if (!initialized_ || !GRenderDevice || !extracted.hasCamera)
        return true;

    const bool screen = reflection && reflection->IsScreen();
    const bool gpuActive = !capture && !screen && gpuDriven_.IsAvailable() && gpuDriven_.HasBatches() && instanced_.program;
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

    const bool compact = extracted.lighting.UseCompactPass();
    auto& standard = standard_.SelectLighting(compact);
    auto& reflective = reflective_.SelectLighting(compact);
    auto& instanced = instanced_.SelectLighting(compact);
    auto& masked = masked_.SelectLighting(compact);
    auto& maskedInstanced = maskedInstanced_.SelectLighting(compact);
    if (hasStandard && standard.program)
    {
        if (reflection)
        {
            if (!BindCommonViewState(reflective, extracted, environment, shadowFrame, fog, vizMode, error))
                return false;
            static constexpr SamplerDesc clamp{TextureFilter::Linear, TextureAddress::Clamp,
                TextureAddress::Clamp, TextureAddress::Clamp, 1};
            const auto bind = [&](PbrProgramState& p) {
                const auto set = [&](const char* name, const auto& value) {
                    auto handle = p.program->Find(ShaderScope::View, name);
                    return !handle || p.view.Set(handle, value);
                };
                const auto texture = [&](const char* name, Texture* value) {
                    auto handle = p.program->FindShaderResource(ShaderValueType::Texture2D, name);
                    return handle && value && p.material.SetTexture(handle, value);
                };
                return set("ReflectionViewProjection", reflection->viewProjection) &&
                    set("ReflectionInverse", reflection->inverse) &&
                    set("ReflectionParams", reflection->params) && set("ReflectionTrace", reflection->trace) &&
                    texture("ReflectionColor", reflection->color) && texture("ReflectionDepth", reflection->depth) &&
                    (!reflection->coarse || texture("ReflectionCoarse", reflection->coarse)) &&
                    p.material.SetSampler(p.program->FindShaderResource(ShaderValueType::Sampler, "ReflectionSampler"), &clamp);
            };
            if (!bind(reflective) || (reflective.solid && !bind(*reflective.solid)))
            {
                error = "PBR reflection parameter binding failed.";
                return false;
            }
        }
        if (!BindCommonViewState(standard, extracted, environment, shadowFrame, fog, vizMode, error) ||
            !BindCommonViewState(masked, extracted, environment, shadowFrame, fog, vizMode, error))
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
            const bool receiver = reflection && !entry->vertexMasks && (screen ?
                draw.model->ssrReceiver_ && !(reflection->planarActive && draw.model->planarReceiver_) :
                draw.model->planarReceiver_);
            if (screen && !receiver) continue;
            const std::uint32_t lodIdx = SelectModelLod(extracted.camera, draw, *entry);
            draw.lodCount = (std::max)(1u, static_cast<std::uint32_t>(entry->lods.size()));
            draw.activeLod = lodIdx;
            if (draw.mutableModel)
            {
                draw.mutableModel->lodCount_ = draw.lodCount;
                draw.mutableModel->activeLod_ = lodIdx;
            }
            if (!entry->vertexMasks && standard.markingLodScale)
            {
                float scale=0;
                if (draw.model->prefabGeometry_ && draw.model->prefabGeometry_->markingPage)
                {
                    const auto& m=draw.world;
                    const float size=(std::max)({Vector3f(m._11,m._12,m._13).Length(),
                        Vector3f(m._21,m._22,m._23).Length(),Vector3f(m._31,m._32,m._33).Length()});
                    const float fov=std::clamp(extracted.camera.fovRadians*.5f,.05f,1.5f);
                    scale=draw.model->forcedLod_>=0?-1.f:size*GetGpuDrivenSettings().lodBias/std::tan(fov);
                }
                (receiver ? reflective : standard).SetMarkingLodScale(scale);
            }
            DrawModelEntry(receiver ? reflective : entry->vertexMasks ? masked : standard,draw,*entry,lodIdx,nullptr,0u,
                           entry->vertexMasks ? maskedFactory_ : vertexFactory_);
        }
    }

    if (!screen && !capture && (hasInstancedFallback || gpuActive) && instanced.program)
    {
        if (!BindCommonViewState(instanced, extracted, environment, shadowFrame, fog, vizMode, error) ||
            !BindCommonViewState(maskedInstanced, extracted, environment, shadowFrame, fog, vizMode, error))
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
                DrawModelEntry(entry->vertexMasks ? maskedInstanced : instanced,draw,*entry,lodIdx,instIt->second.buffer.get(),
                    instIt->second.instanceCount, entry->vertexMasks ? maskedInstancedFactory_ : instancedVertexFactory_);
            }
        }

        // 2. GPU-driven DrawIndexedInstancedIndirect batches (world matrices pre-multiplied into GpuInstanceData)
        if (gpuActive)
        {
            const GPUBuffer* argsBuf = gpuDriven_.IndirectArgsBuffer();
            const GPUBuffer* visBuf = gpuDriven_.VisibleInstancesBuffer();
            if (argsBuf && visBuf)
            {
                maskedInstanced.SetTransform(Matrix4f::IDENTITY, Matrix4f::IDENTITY);
                instanced.SetTransform(Matrix4f::IDENTITY, Matrix4f::IDENTITY);

                static constexpr RasterizerDesc kBackCull{true, CullMode::Back, FillMode::Solid};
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

                    auto& state = entry.vertexMasks ? maskedInstanced : instanced;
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
                            bool useOverride;
                            auto& bound = BindSubMaterial(state,entry,sm,batch.materialOverride,lodIdx,isNoCull,useOverride);
                            IndirectDrawDesc ind{};
                            ind.geometryBuffer = batch.geometry;
                            ind.instanceBuffer = visBuf;
                            ind.instanceBufferByteOffset = visByteOffset;
                            ind.indirectArgsBuffer = argsBuf;
                            ind.indirectArgsOffset = (baseArg + s) * static_cast<std::uint32_t>(sizeof(DrawIndexedIndirectArgs));
                            ind.vertexFactory = meshCache_.at(batch.meshKey).vertexMasks ? &maskedInstancedFactory_ : &instancedVertexFactory_;
                            ind.primType = RenderOperator::PT_TRIANGLELIST;
                            ind.debugName = "GpuDrivenOpaqueIndirect";

                            if (bound.program->DrawIndirect(ind,bound.view,bound.material,bound.object))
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
