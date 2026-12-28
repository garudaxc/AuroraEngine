#include "DigitalHumanModel.h"
#include "Resource/Ktx2Loader.h"
#include "stb/stb_image.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace DigitalHuman
{
namespace
{
using namespace Aurora;

std::string LowerExt(const std::filesystem::path& p)
{
    std::string ext = p.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

std::unique_ptr<Texture> UploadRgba8Mipped(int w, int h, const uint8_t* rgba, bool srgb)
{
    Texture::Desc desc{};
    desc.nWidth = static_cast<uint>(w);
    desc.nHeight = static_cast<uint>(h);
    desc.nDepth = 1;
    desc.nMipLevels = 0; // full chain
    desc.nFormat = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
    desc.nUsage = Surface::USAGE_DEFAULT;
    const uint rowPitch = static_cast<uint>(w) * 4u;
    Texture::InitialData init{rgba, static_cast<size_t>(rowPitch) * static_cast<size_t>(h), rowPitch};
    auto tex = GRenderDevice->CreateTexture2DMips(desc, &init, 1, true);
    if (!tex)
    {
        desc.nMipLevels = 1;
        tex = GRenderDevice->CreateTexture2D(desc, init);
    }
    return tex;
}

std::unique_ptr<Texture> MakeSolidTexture(uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool srgb)
{
    const std::array<uint8_t, 4> px{r, g, b, a};
    Texture::Desc desc{};
    desc.nWidth = 1;
    desc.nHeight = 1;
    desc.nDepth = 1;
    desc.nMipLevels = 1;
    desc.nFormat = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
    desc.nUsage = Surface::USAGE_DEFAULT;
    return GRenderDevice->CreateTexture2D(desc, {px.data(), 4, 4});
}

void AddFocusSurface(SurfaceFocus& focus, const GltfStaticScene& mesh, const GltfStaticSubMesh& sub)
{
    const auto point = [&](size_t i) {
        const auto& p = mesh.vertices[mesh.indices[i]].position;
        return Vector3f(p[0], p[1], p[2]);
    };
    const size_t end = size_t(sub.firstIndex) + sub.indexCount;
    for (size_t i = sub.firstIndex; i + 2 < end; i += 3)
        focus.AddTriangle(point(i), point(i + 1), point(i + 2));
}

} // namespace

Texture* DigitalHumanModel::LoadTextureCached(const std::filesystem::path& path, bool srgb, std::string& error)
{
    const std::string key = path.u8string() + (srgb ? "|srgb" : "|lin");
    if (const auto it = textureCache_.find(key); it != textureCache_.end())
        return it->second;

    std::unique_ptr<Texture> tex;
    if (LowerExt(path) == ".ktx2")
    {
        tex = LoadKtx2Texture(path, error);
    }
    else
    {
        int w = 0, h = 0, comp = 0;
        const std::string filepath = path.u8string();
        stbi_uc* pixels = stbi_load(filepath.c_str(), &w, &h, &comp, 4);
        if (!pixels || w <= 0 || h <= 0)
        {
            if (pixels)
                stbi_image_free(pixels);
            error = "Could not load texture image: " + filepath;
            return nullptr;
        }
        tex = UploadRgba8Mipped(w, h, pixels, srgb);
        stbi_image_free(pixels);
        if (!tex)
        {
            error = "Failed to upload mipmapped texture: " + filepath;
            return nullptr;
        }
    }

    if (!tex)
        return nullptr;
    Texture* raw = tex.get();
    ownedTextures_.push_back(std::move(tex));
    textureCache_.emplace(key, raw);
    return raw;
}

bool DigitalHumanModel::Load(const std::filesystem::path& profilePath, std::string& error)
{
    error.clear();
    Reset();

    if (!GRenderDevice || GRenderDevice->GetDeviceGeneration() == 0)
    {
        error = "Render device is missing for DigitalHumanModel::Load.";
        return false;
    }

    DigitalHumanProfile profile;
    if (LowerExt(profilePath) != ".json")
    {
        error = "Expected a portrait studio JSON profile.";
        return false;
    }
    if (!LoadDigitalHumanProfile(profilePath, profile, error))
        return false;
    const auto& gltfPath = profile.modelPath;
    name_ = profile.name.empty() ? gltfPath.stem().u8string() : profile.name;
    environmentHdrPath_ = profile.environmentHdrPath;
    studioPath_ = profile.studioPath;

    GltfStaticScene scene;
    if (!LoadGltfStaticScene(gltfPath, scene, error))
        return false;

    // Create default 1x1 fallback textures.
    defaultWhite_ = MakeSolidTexture(255, 255, 255, 255, false);
    defaultMidGray_ = MakeSolidTexture(128, 128, 128, 255, false);
    defaultFlatNormal_ = MakeSolidTexture(128, 128, 255, 255, false);
    defaultHairFlow_ = MakeSolidTexture(128, 255, 255, 255, false);
    defaultHairData0_ = MakeSolidTexture(255, 128, 128, 255, false);
    if (!defaultWhite_ || !defaultMidGray_ || !defaultFlatNormal_ || !defaultHairFlow_ || !defaultHairData0_)
    {
        error = "Failed to create default fallback textures.";
        Reset();
        return false;
    }

    fallbackMaterial_.name = "Fallback";
    fallbackMaterial_.role = MaterialRole::Skin;
    fallbackMaterial_.base = defaultWhite_.get();
    fallbackMaterial_.normal = defaultFlatNormal_.get();
    fallbackMaterial_.roughness = defaultMidGray_.get();
    fallbackMaterial_.ao = defaultWhite_.get();
    fallbackMaterial_.detailNormal = defaultFlatNormal_.get();
    fallbackMaterial_.thickness = defaultMidGray_.get();
    fallbackMaterial_.cavity = defaultWhite_.get();
    fallbackMaterial_.irisHeight = defaultMidGray_.get();
    fallbackMaterial_.eyelidAo = defaultWhite_.get();
    fallbackMaterial_.hairData0 = defaultHairData0_.get();
    fallbackMaterial_.hairFlow = defaultHairFlow_.get();

    // Build GPU vertex/index buffer matching pbr.vs.hlsl.
    vertexFactory_ = {};
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TANGENT, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0});
    vertexFactory_.mStride = sizeof(GltfStaticVertex);

    const size_t vertCount = scene.vertices.size();
    const size_t triCount = scene.indices.size() / 3;
    CGeometry geometry(static_cast<uint>(vertCount), static_cast<uint>(triCount));
    auto* pos = geometry.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3);
    auto* nrm = geometry.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3);
    auto* tan = geometry.AddStream(Vertex::USAGE_TANGENT, Vertex::TYPE_FLOAT4);
    auto* uv0 = geometry.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2);
    auto* idx = geometry.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT);
    for (size_t i = 0; i < vertCount; ++i)
    {
        const auto& v = scene.vertices[i];
        std::memcpy(pos + i * sizeof(v.position), v.position.data(), sizeof(v.position));
        std::memcpy(nrm + i * sizeof(v.normal), v.normal.data(), sizeof(v.normal));
        std::memcpy(tan + i * sizeof(v.tangent), v.tangent.data(), sizeof(v.tangent));
        std::memcpy(uv0 + i * sizeof(v.uv0), v.uv0.data(), sizeof(v.uv0));
    }
    std::memcpy(idx, scene.indices.data(), scene.indices.size() * sizeof(uint32_t));

    GeometryBufferDesc gbDesc{};
    geometryBuffer_ = GRenderDevice->CreateGeometryBuffer(&geometry, &vertexFactory_, gbDesc);
    if (!geometryBuffer_)
    {
        error = "Failed to create static GPU geometry buffer for DigitalHumanModel.";
        Reset();
        return false;
    }

    bounds_ = scene.bounds;
    totalIndices_ = scene.indices.size();

    // Upload embedded glTF images lazily when referenced.
    std::vector<Texture*> embeddedSrgb(scene.images.size(), nullptr);
    std::vector<Texture*> embeddedLin(scene.images.size(), nullptr);
    auto getEmbedded = [&](int imageIdx, bool srgb) -> Texture* {
        if (imageIdx < 0 || static_cast<size_t>(imageIdx) >= scene.images.size())
            return nullptr;
        auto& slot = srgb ? embeddedSrgb[imageIdx] : embeddedLin[imageIdx];
        if (slot)
            return slot;
        const auto& img = scene.images[imageIdx];
        if (img.width <= 0 || img.height <= 0 || img.rgba.empty())
            return nullptr;
        auto tex = UploadRgba8Mipped(img.width, img.height, img.rgba.data(), srgb);
        if (!tex)
            return nullptr;
        slot = tex.get();
        ownedTextures_.push_back(std::move(tex));
        return slot;
    };

    auto loadSlot = [&](const std::string& filename, bool srgb, Texture* embeddedFallback, Texture* defaultTex) -> Texture* {
        if (!filename.empty())
        {
            std::string texErr;
            if (Texture* t = LoadTextureCached(profile.baseDir / std::filesystem::u8path(filename), srgb, texErr))
                return t;
            if (error.empty())
                error = texErr.empty() ? "Missing texture: " + filename : texErr;
        }
        return embeddedFallback ? embeddedFallback : defaultTex;
    };

    // Build material array.
    materials_.resize(scene.materials.size());
    for (size_t i = 0; i < scene.materials.size(); ++i)
    {
        const auto& src = scene.materials[i];
        auto& dst = materials_[i];
        dst.name = src.name;
        const MaterialProfileEntry* entry = profile.FindMaterial(src.name);
        if (!entry)
        {
            error = "Missing studio material mapping: " + src.name;
            return false;
        }
        dst.role = entry->role;
        dst.params = *entry;

        const auto& p = dst.params;
        dst.base = loadSlot(p.baseColorFile, true, getEmbedded(src.baseColorImage, true), defaultWhite_.get());
        dst.normal = loadSlot(p.normalFile, false, getEmbedded(src.normalImage, false), defaultFlatNormal_.get());
        dst.roughness = loadSlot(p.roughnessFile, false, getEmbedded(src.metallicRoughnessImage, false), defaultMidGray_.get());
        dst.ao = loadSlot(p.aoFile, false, getEmbedded(src.occlusionImage, false), defaultWhite_.get());
        dst.detailNormal = loadSlot(p.detailNormalFile, false, nullptr, defaultFlatNormal_.get());
        dst.thickness = loadSlot(p.thicknessFile, false, nullptr, defaultMidGray_.get());
        dst.cavity = loadSlot(p.cavityFile, false, nullptr, defaultWhite_.get());
        dst.irisHeight = loadSlot(p.irisHeightFile, false, nullptr, defaultMidGray_.get());
        dst.eyelidAo = loadSlot(p.eyelidAoFile, false, nullptr, defaultWhite_.get());
        dst.hairData0 = loadSlot(p.hairData0File, false, nullptr, defaultHairData0_.get());
        dst.hairFlow = loadSlot(p.hairFlowFile, false, nullptr, defaultHairFlow_.get());
    }

    if (!error.empty()) return false;

    // Partition submeshes into explicit render buckets.
    for (const auto& sub : scene.subMeshes)
    {
        DigitalHumanDrawItem item;
        item.name = sub.name;
        item.firstIndex = sub.firstIndex;
        item.indexCount = sub.indexCount;
        item.materialIndex = sub.materialIndex;
        if (sub.materialIndex < 0 || size_t(sub.materialIndex) >= materials_.size())
        {
            error = "Portrait primitive has no material: " + item.name;
            return false;
        }
        item.bounds = sub.bounds;

        const MaterialRole role = materials_[sub.materialIndex].role;
        // Hair cards, brows and wet shells have coverage outside the solid
        // surface. Focusing on those triangles would move the plane in front
        // of an otherwise perfectly sharp eye.
        if (role == MaterialRole::Skin || role == MaterialRole::EyeInner || role == MaterialRole::Teeth)
            AddFocusSurface(focus_, scene, sub);
        switch (role)
        {
        case MaterialRole::Skin: skinDraws_.push_back(item); break;
        case MaterialRole::Teeth: oralDraws_.push_back(item); break;
        case MaterialRole::EyeInner: eyeInnerDraws_.push_back(item); break;
        case MaterialRole::EyeCornea: eyeCorneaDraws_.push_back(item); break;
        case MaterialRole::EyeWetness: eyeWetnessDraws_.push_back(item); break;
        case MaterialRole::Hair:
            hairCoreDraws_.push_back(item);
            hairFringeDraws_.push_back(item);
            break;
        case MaterialRole::Lashes: lashesDraws_.push_back(item); break;
        default:
            error = "Unsupported portrait material: " + item.name;
            return false;
        }
    }

    return true;
}

bool DigitalHumanModel::BuildFocus(const std::filesystem::path& costumePath, std::string& error)
{
    error.clear();
    if (focus_.Ready()) return true;
    if (!costumePath.empty())
    {
        GltfStaticScene costume;
        if (!LoadGltfStaticGeometry(costumePath, costume, error)) return false;
        // The costume and subject share an authored local origin and transform.
        for (const auto& sub : costume.subMeshes)
            AddFocusSurface(focus_, costume, sub);
    }
    focus_.Build();
    if (!focus_.Ready()) error = "No opaque portrait geometry available for focus.";
    return focus_.Ready();
}

void DigitalHumanModel::Reset()
{
    focus_ = {};
    name_.clear();
    environmentHdrPath_.clear();
    studioPath_.clear();
    bounds_ = {};
    totalIndices_ = 0;
    geometryBuffer_.reset();
    textureCache_.clear();
    ownedTextures_.clear();
    defaultWhite_.reset();
    defaultMidGray_.reset();
    defaultFlatNormal_.reset();
    defaultHairFlow_.reset();
    defaultHairData0_.reset();
    materials_.clear();
    skinDraws_.clear();
    oralDraws_.clear();
    eyeInnerDraws_.clear();
    eyeCorneaDraws_.clear();
    eyeWetnessDraws_.clear();
    hairCoreDraws_.clear();
    hairFringeDraws_.clear();
    lashesDraws_.clear();
}

RenderOperator DigitalHumanModel::MakeDrawOp(const DigitalHumanDrawItem& item) const
{
    RenderOperator op(geometryBuffer_.get(), RenderOperator::PT_TRIANGLELIST, 0,
        item.firstIndex, static_cast<int32>(item.indexCount),
        const_cast<CVertexFactory*>(&vertexFactory_));
    return op;
}

const DigitalHumanMaterialGpu& DigitalHumanModel::GetMaterial(int index) const
{
    if (index >= 0 && static_cast<size_t>(index) < materials_.size())
        return materials_[index];
    return fallbackMaterial_;
}

std::vector<ShadowCasterDraw> DigitalHumanModel::BuildShadowCasters(float coreCutoff) const
{
    std::vector<ShadowCasterDraw> casters;
    casters.reserve(skinDraws_.size() + eyeInnerDraws_.size());
    for (const auto& item : skinDraws_)
        casters.push_back({MakeDrawOp(item), Matrix4f::IDENTITY, nullptr, 0.0f});
    for (const auto& item : eyeInnerDraws_)
        casters.push_back({MakeDrawOp(item), Matrix4f::IDENTITY, nullptr, 0.0f});
    // Coverage uses the original GLB UVs, not the PBR opacity router's flipped V.
    const auto cards = [&](const auto& draws, float threshold) {
        for (const auto& item : draws)
        {
            const auto& mat = GetMaterial(item.materialIndex);
            if (!mat.hairData0 || mat.params.hairData0File.empty()) continue;
            ShadowCasterDraw caster{MakeDrawOp(item), Matrix4f::IDENTITY, mat.hairData0,
                threshold < 0.0f ? mat.params.alphaCutoff : threshold};
            caster.opacityRed = true;
            casters.push_back(caster);
        }
    };
    cards(hairCoreDraws_, coreCutoff);
    cards(lashesDraws_, -1.0f);
    return casters;
}

} // namespace DigitalHuman
