#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/SkinnedModel.h"
#include "Render/Renderer.h"
#include "Scene/CGeometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace Aurora
{
namespace
{

constexpr SamplerDesc DefaultBaseSampler{TextureFilter::Linear, TextureAddress::Wrap,
    TextureAddress::Wrap, TextureAddress::Wrap};

std::uint16_t FloatToHalf(float value)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const int exp = static_cast<int>((bits >> 23) & 0xFFu) - 127 + 15;
    std::uint32_t mant = bits & 0x7FFFFFu;
    if (exp <= 0)
        return static_cast<std::uint16_t>(sign);
    if (exp >= 31)
        return static_cast<std::uint16_t>(sign | 0x7C00u);
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exp) << 10) | (mant >> 13));
}

float SrgbToLinear(float c)
{
    if (c <= 0.04045f)
        return c / 12.92f;
    return std::pow((c + 0.055f) / 1.055f, 2.4f);
}

std::uint8_t LinearToSrgbByte(float c)
{
    const float clamped = std::clamp(c, 0.0f, 1.0f);
    const float srgb = (clamped <= 0.0031308f)
        ? (clamped * 12.92f)
        : (1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f);
    return static_cast<std::uint8_t>(std::lround(std::clamp(srgb, 0.0f, 1.0f) * 255.0f));
}

std::uint8_t FloatToByte(float v)
{
    return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

std::unique_ptr<Texture> UploadRgba8(int width, int height, const std::uint8_t* rgba, bool srgb)
{
    Texture::Desc desc{};
    desc.nWidth = static_cast<uint>(width);
    desc.nHeight = static_cast<uint>(height);
    desc.nDepth = 1;
    desc.nMipLevels = 1;
    desc.nFormat = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
    return GRenderDevice->CreateTexture2D(desc, {rgba, rowBytes * static_cast<std::size_t>(height),
        static_cast<uint>(rowBytes)});
}

std::unique_ptr<Texture> UploadSingleRgba8(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a, bool srgb)
{
    const std::array<std::uint8_t, 4> px{r, g, b, a};
    return UploadRgba8(1, 1, px.data(), srgb);
}

std::unique_ptr<Texture> UploadNormalRgba16F(const GltfTextureImage& image, float normalScale)
{
    std::vector<std::uint16_t> pixels(static_cast<std::size_t>(image.width) * image.height * 4);
    for (std::size_t i = 0; i < static_cast<std::size_t>(image.width) * image.height; ++i)
    {
        float nx = (image.rgba[i * 4 + 0] / 255.0f) * 2.0f - 1.0f;
        float ny = (image.rgba[i * 4 + 1] / 255.0f) * 2.0f - 1.0f;
        float nz = (image.rgba[i * 4 + 2] / 255.0f) * 2.0f - 1.0f;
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
    desc.nWidth = static_cast<uint>(image.width);
    desc.nHeight = static_cast<uint>(image.height);
    desc.nDepth = 1;
    desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_A16B16G16R16F;
    const std::size_t rowBytes = static_cast<std::size_t>(image.width) * 4 * sizeof(std::uint16_t);
    return GRenderDevice->CreateTexture2D(desc, {pixels.data(),
        rowBytes * static_cast<std::size_t>(image.height), static_cast<uint>(rowBytes)});
}

} // namespace

void PbrMaterialBindingHandles::Find(const ShaderProgram& program)
{
    baseTexture = program.FindShaderResource(ShaderValueType::Texture2D, "BaseTexture");
    normalMap = program.FindShaderResource(ShaderValueType::Texture2D, "NormalMap");
    metallicMap = program.FindShaderResource(ShaderValueType::Texture2D, "MetallicMap");
    roughnessMap = program.FindShaderResource(ShaderValueType::Texture2D, "RoughnessMap");
    opacityMap = program.FindShaderResource(ShaderValueType::Texture2D, "OpacityMap");
    emissiveMap = program.FindShaderResource(ShaderValueType::Texture2D, "EmissiveMap");
    aoMap = program.FindShaderResource(ShaderValueType::Texture2D, "AmbientOcclusionMap");
    alphaCutoff = program.Find(ShaderScope::Material, "AlphaCutoff");
    baseSampler = program.FindShaderResource(ShaderValueType::Sampler, "BaseSampler");
}

bool SkinnedModel::CreateFromGltf(const GltfSkinnedScene& scene, std::string& error)
{
    Reset();
    error.clear();

    if (!GRenderDevice || GRenderDevice->GetDeviceGeneration() == 0)
    {
        error = "SkinnedModel requires an active render device.";
        return false;
    }
    if (!scene.skeleton || scene.vertices.empty() || scene.indices.empty())
    {
        error = "Invalid GltfSkinnedScene input.";
        return false;
    }

    vertexFactory_ = {};
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TANGENT, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0});
    vertexFactory_.mStride = sizeof(GltfVertexData);

    const std::size_t vertCount = scene.vertices.size();
    const std::size_t triCount = scene.indices.size() / 3;
    CGeometry geometry(static_cast<uint>(vertCount), static_cast<uint>(triCount));
    auto* pos = geometry.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3);
    auto* nrm = geometry.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3);
    auto* tan = geometry.AddStream(Vertex::USAGE_TANGENT, Vertex::TYPE_FLOAT4);
    auto* uv0 = geometry.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2);
    auto* idx = geometry.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT);

    for (std::size_t i = 0; i < vertCount; ++i)
    {
        const auto& v = scene.vertices[i];
        std::memcpy(pos + i * sizeof(v.position), v.position.data(), sizeof(v.position));
        std::memcpy(nrm + i * sizeof(v.normal), v.normal.data(), sizeof(v.normal));
        std::memcpy(tan + i * sizeof(v.tangent), v.tangent.data(), sizeof(v.tangent));
        std::memcpy(uv0 + i * sizeof(v.uv0), v.uv0.data(), sizeof(v.uv0));
    }
    std::memcpy(idx, scene.indices.data(), scene.indices.size() * sizeof(std::uint32_t));

    skinnedGeometry_ = SkinnedGeometry::Create(&geometry, &vertexFactory_,
        scene.skinVertices, scene.skinWeights, scene.totalSkinBones, error);
    if (!skinnedGeometry_)
        return false;

    skeleton_ = scene.skeleton;
    skinBindings_ = scene.skinBindings;
    bindingBoneOffsets_ = scene.bindingBoneOffsets;
    totalSkinBones_ = scene.totalSkinBones;
    boneMatrices_.assign(totalSkinBones_, Matrix4f::IDENTITY);
    subMeshes_ = scene.subMeshes;
    totalVertexCount_ = static_cast<std::uint32_t>(vertCount);
    totalIndexCount_ = static_cast<std::uint32_t>(scene.indices.size());
    restBounds_ = scene.restBounds;
    groundOffsetZ_ = scene.groundOffsetZ;
    characterHeight_ = scene.characterHeight;

    // Default shared 1x1 fallback textures
    defaultWhite_ = UploadSingleRgba8(255, 255, 255, 255, false);
    defaultBlack_ = UploadSingleRgba8(0, 0, 0, 255, true);
    {
        Texture::Desc desc{};
        desc.nWidth = desc.nHeight = desc.nDepth = desc.nMipLevels = 1;
        desc.nFormat = Surface::FMT_A16B16G16R16F;
        constexpr std::uint16_t neutralNormal[4]{0, 0, 0x3C00, 0x3C00};
        defaultFlatNormal_ = GRenderDevice->CreateTexture2D(desc,
            {neutralNormal, sizeof(neutralNormal), sizeof(neutralNormal)});
    }
    if (!defaultWhite_ || !defaultBlack_ || !defaultFlatNormal_)
    {
        error = "Could not create default material fallback textures.";
        Reset();
        return false;
    }

    fallbackMaterial_.base = defaultWhite_.get();
    fallbackMaterial_.normal = defaultFlatNormal_.get();
    fallbackMaterial_.metallic = defaultBlack_.get();
    fallbackMaterial_.roughness = defaultWhite_.get();
    fallbackMaterial_.opacity = defaultWhite_.get();
    fallbackMaterial_.emissive = defaultBlack_.get();
    fallbackMaterial_.ao = defaultWhite_.get();

    materials_.resize(scene.materials.size());
    for (std::size_t m = 0; m < scene.materials.size(); ++m)
    {
        const auto& src = scene.materials[m];
        auto& dst = materials_[m];
        dst.alphaCutoff = src.alphaMask ? src.alphaCutoff : 0.0f;

        // BaseColor + Opacity
        if (src.baseColorImage >= 0 && !scene.images[src.baseColorImage].rgba.empty())
        {
            const auto& img = scene.images[src.baseColorImage];
            std::vector<std::uint8_t> scaled = img.rgba;
            const bool needScale = src.baseColorFactor[0] != 1.0f || src.baseColorFactor[1] != 1.0f ||
                src.baseColorFactor[2] != 1.0f || src.baseColorFactor[3] != 1.0f;
            if (needScale)
            {
                for (std::size_t p = 0; p < scaled.size(); p += 4)
                {
                    scaled[p + 0] = LinearToSrgbByte(SrgbToLinear(scaled[p + 0] / 255.0f) * src.baseColorFactor[0]);
                    scaled[p + 1] = LinearToSrgbByte(SrgbToLinear(scaled[p + 1] / 255.0f) * src.baseColorFactor[1]);
                    scaled[p + 2] = LinearToSrgbByte(SrgbToLinear(scaled[p + 2] / 255.0f) * src.baseColorFactor[2]);
                    scaled[p + 3] = FloatToByte((scaled[p + 3] / 255.0f) * src.baseColorFactor[3]);
                }
            }
            dst.ownedBase = UploadRgba8(img.width, img.height, scaled.data(), true);
            if (src.alphaMask)
            {
                std::vector<std::uint8_t> op(scaled.size(), 255);
                for (std::size_t p = 0; p < scaled.size(); p += 4)
                    op[p + 0] = op[p + 1] = op[p + 2] = scaled[p + 3];
                dst.ownedOpacity = UploadRgba8(img.width, img.height, op.data(), false);
            }
        }
        else
        {
            dst.ownedBase = UploadSingleRgba8(
                LinearToSrgbByte(src.baseColorFactor[0]),
                LinearToSrgbByte(src.baseColorFactor[1]),
                LinearToSrgbByte(src.baseColorFactor[2]),
                FloatToByte(src.baseColorFactor[3]),
                true);
        }

        // Normal
        if (src.normalImage >= 0 && !scene.images[src.normalImage].rgba.empty())
            dst.ownedNormal = UploadNormalRgba16F(scene.images[src.normalImage], src.normalScale);

        // Metallic & Roughness (glTF stores roughness in G, metallic in B; forward-pbr reads .r)
        if (src.metallicRoughnessImage >= 0 && !scene.images[src.metallicRoughnessImage].rgba.empty())
        {
            const auto& img = scene.images[src.metallicRoughnessImage];
            const std::size_t pxCount = static_cast<std::size_t>(img.width) * img.height;
            std::vector<std::uint8_t> met(pxCount * 4, 255);
            std::vector<std::uint8_t> rgh(pxCount * 4, 255);
            for (std::size_t i = 0; i < pxCount; ++i)
            {
                const std::uint8_t mVal = FloatToByte((img.rgba[i * 4 + 2] / 255.0f) * src.metallicFactor);
                const std::uint8_t rVal = FloatToByte((img.rgba[i * 4 + 1] / 255.0f) * src.roughnessFactor);
                met[i * 4 + 0] = met[i * 4 + 1] = met[i * 4 + 2] = mVal;
                rgh[i * 4 + 0] = rgh[i * 4 + 1] = rgh[i * 4 + 2] = rVal;
            }
            dst.ownedMetallic = UploadRgba8(img.width, img.height, met.data(), false);
            dst.ownedRoughness = UploadRgba8(img.width, img.height, rgh.data(), false);
        }
        else
        {
            const std::uint8_t mVal = FloatToByte(src.metallicFactor);
            const std::uint8_t rVal = FloatToByte(src.roughnessFactor);
            dst.ownedMetallic = UploadSingleRgba8(mVal, mVal, mVal, 255, false);
            dst.ownedRoughness = UploadSingleRgba8(rVal, rVal, rVal, 255, false);
        }

        // Emissive
        if (src.emissiveImage >= 0 && !scene.images[src.emissiveImage].rgba.empty())
        {
            const auto& img = scene.images[src.emissiveImage];
            std::vector<std::uint8_t> em = img.rgba;
            for (std::size_t p = 0; p < em.size(); p += 4)
            {
                em[p + 0] = LinearToSrgbByte(SrgbToLinear(em[p + 0] / 255.0f) * src.emissiveFactor[0]);
                em[p + 1] = LinearToSrgbByte(SrgbToLinear(em[p + 1] / 255.0f) * src.emissiveFactor[1]);
                em[p + 2] = LinearToSrgbByte(SrgbToLinear(em[p + 2] / 255.0f) * src.emissiveFactor[2]);
            }
            dst.ownedEmissive = UploadRgba8(img.width, img.height, em.data(), true);
        }
        else if (src.emissiveFactor[0] > 0.0f || src.emissiveFactor[1] > 0.0f || src.emissiveFactor[2] > 0.0f)
        {
            dst.ownedEmissive = UploadSingleRgba8(
                LinearToSrgbByte(src.emissiveFactor[0]),
                LinearToSrgbByte(src.emissiveFactor[1]),
                LinearToSrgbByte(src.emissiveFactor[2]),
                255, true);
        }

        // AO
        if (src.occlusionImage >= 0 && !scene.images[src.occlusionImage].rgba.empty())
        {
            const auto& img = scene.images[src.occlusionImage];
            std::vector<std::uint8_t> ao(img.rgba.size(), 255);
            for (std::size_t p = 0; p < ao.size(); p += 4)
            {
                const float v = 1.0f + src.occlusionStrength * ((img.rgba[p] / 255.0f) - 1.0f);
                ao[p + 0] = ao[p + 1] = ao[p + 2] = FloatToByte(v);
            }
            dst.ownedAo = UploadRgba8(img.width, img.height, ao.data(), false);
        }

        dst.base = dst.ownedBase ? dst.ownedBase.get() : defaultWhite_.get();
        dst.normal = dst.ownedNormal ? dst.ownedNormal.get() : defaultFlatNormal_.get();
        dst.metallic = dst.ownedMetallic ? dst.ownedMetallic.get() : defaultBlack_.get();
        dst.roughness = dst.ownedRoughness ? dst.ownedRoughness.get() : defaultWhite_.get();
        dst.opacity = dst.ownedOpacity ? dst.ownedOpacity.get() : defaultWhite_.get();
        dst.emissive = dst.ownedEmissive ? dst.ownedEmissive.get() : defaultBlack_.get();
        dst.ao = dst.ownedAo ? dst.ownedAo.get() : defaultWhite_.get();
    }

    // Evaluate initial rest pose into GPU vertex buffer
    std::vector<Animation::LocalTransform> restLocal(skeleton_->Joints().size());
    for (std::size_t i = 0; i < restLocal.size(); ++i)
        restLocal[i] = skeleton_->Joints()[i].rest;
    std::vector<Matrix4f> jointWorld;
    if (Animation::LocalToSkeleton(*skeleton_, restLocal, jointWorld))
    {
        for (std::size_t b = 0; b < skinBindings_.size(); ++b)
        {
            std::vector<Matrix4f> seg;
            if (Animation::BuildSkinMatrices(*skinBindings_[b], *skeleton_, jointWorld, seg))
                std::copy(seg.begin(), seg.end(), boneMatrices_.begin() + bindingBoneOffsets_[b]);
        }
    }

    return true;
}

void SkinnedModel::Reset()
{
    skinnedGeometry_.reset();
    materials_.clear();
    defaultWhite_.reset();
    defaultBlack_.reset();
    defaultFlatNormal_.reset();
    skeleton_.reset();
    skinBindings_.clear();
    bindingBoneOffsets_.clear();
    boneMatrices_.clear();
    subMeshes_.clear();
    totalSkinBones_ = 0;
    totalVertexCount_ = 0;
    totalIndexCount_ = 0;
}

bool SkinnedModel::UpdateSkinning(SkinningPass& pass, const std::shared_ptr<const ShaderAsset>& skinningShader,
    const std::vector<Matrix4f>& jointToSkeleton, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("SkinnedModel::UpdateSkinning", ProfileCategory::Skinning);
    if (!skinnedGeometry_ || !skeleton_)
    {
        error = "SkinnedModel is not initialized.";
        return false;
    }
    if (jointToSkeleton.size() == skeleton_->Joints().size())
    {
        for (std::size_t b = 0; b < skinBindings_.size(); ++b)
        {
            std::vector<Matrix4f> seg;
            if (!Animation::BuildSkinMatrices(*skinBindings_[b], *skeleton_, jointToSkeleton, seg))
            {
                error = "Failed to build skin matrices.";
                return false;
            }
            std::copy(seg.begin(), seg.end(), boneMatrices_.begin() + bindingBoneOffsets_[b]);
        }
    }
    return pass.Execute(skinningShader, *skinnedGeometry_, boneMatrices_, 1.0f, error);
}

std::vector<ShadowCasterDraw> SkinnedModel::BuildShadowCasters(const Matrix4f& world) const
{
    std::vector<ShadowCasterDraw> casters;
    if (!skinnedGeometry_ || !skinnedGeometry_->GeometryBuffer() || totalIndexCount_ == 0)
        return casters;

    const bool hasMasked = std::any_of(materials_.begin(), materials_.end(),
        [](const MaterialSlotGpu& m) { return m.alphaCutoff > 0.0f; });

    if (!hasMasked)
    {
        RenderOperator op(skinnedGeometry_->GeometryBuffer(), RenderOperator::PT_TRIANGLELIST,
            0, 0, static_cast<int32>(totalIndexCount_), const_cast<CVertexFactory*>(&vertexFactory_));
        casters.push_back({op, world, nullptr, 0.0f});
        return casters;
    }

    casters.reserve(subMeshes_.size());
    for (const auto& sub : subMeshes_)
    {
        const MaterialSlotGpu& mat = (sub.materialIndex >= 0 &&
            static_cast<std::size_t>(sub.materialIndex) < materials_.size())
            ? materials_[sub.materialIndex]
            : fallbackMaterial_;
        RenderOperator op(skinnedGeometry_->GeometryBuffer(), RenderOperator::PT_TRIANGLELIST,
            0, sub.firstIndex, static_cast<int32>(sub.indexCount), const_cast<CVertexFactory*>(&vertexFactory_));
        casters.push_back({op, world, mat.alphaCutoff > 0.0f ? mat.opacity : nullptr, mat.alphaCutoff});
    }
    return casters;
}

bool SkinnedModel::Draw(ShaderProgram& program, const ShaderProgram::Parameters& viewParams,
    ShaderProgram::Parameters& materialParams, ShaderProgram::Parameters& objectParams,
    const PbrMaterialBindingHandles& handles, const ShaderProgram::Parameter& worldParam,
    const ShaderProgram::Parameter& normalParam, const Matrix4f& world) const
{
    GA_PROFILE_SCOPE_CAT("SkinnedModel::Draw", ProfileCategory::Render);
    if (!skinnedGeometry_ || !skinnedGeometry_->GeometryBuffer())
        return false;

    if (handles.baseSampler)
        materialParams.SetSampler(handles.baseSampler, &DefaultBaseSampler);
    if (worldParam)
        objectParams.Set(worldParam, world);
    if (normalParam)
        objectParams.Set(normalParam, world);

    for (const auto& sub : subMeshes_)
    {
        const MaterialSlotGpu& mat = (sub.materialIndex >= 0 &&
            static_cast<std::size_t>(sub.materialIndex) < materials_.size())
            ? materials_[sub.materialIndex]
            : fallbackMaterial_;

        if (handles.baseTexture) materialParams.SetTexture(handles.baseTexture, mat.base);
        if (handles.normalMap) materialParams.SetTexture(handles.normalMap, mat.normal);
        if (handles.metallicMap) materialParams.SetTexture(handles.metallicMap, mat.metallic);
        if (handles.roughnessMap) materialParams.SetTexture(handles.roughnessMap, mat.roughness);
        if (handles.opacityMap) materialParams.SetTexture(handles.opacityMap, mat.opacity);
        if (handles.emissiveMap) materialParams.SetTexture(handles.emissiveMap, mat.emissive);
        if (handles.aoMap) materialParams.SetTexture(handles.aoMap, mat.ao);
        if (handles.alphaCutoff) materialParams.Set(handles.alphaCutoff, mat.alphaCutoff);

        const RenderOperator op(skinnedGeometry_->GeometryBuffer(), RenderOperator::PT_TRIANGLELIST,
            0, sub.firstIndex, static_cast<int32>(sub.indexCount), const_cast<CVertexFactory*>(&vertexFactory_));
        if (!program.Draw(op, viewParams, materialParams, objectParams))
            return false;
    }
    return true;
}

bool SkinnedModel::DrawGBuffer(ShaderProgram& program, const ShaderProgram::Parameters& viewParams,
    ShaderProgram::Parameters& materialParams, ShaderProgram::Parameters& objectParams,
    const PbrMaterialBindingHandles& handles, const ShaderProgram::Parameter& worldParam,
    const ShaderProgram::Parameter& normalParam, const Matrix4f& world) const
{
    GA_PROFILE_SCOPE_CAT("SkinnedModel::DrawGBuffer", ProfileCategory::Render);
    if (!skinnedGeometry_ || !skinnedGeometry_->GeometryBuffer())
        return false;

    if (handles.baseSampler)
        materialParams.SetSampler(handles.baseSampler, &DefaultBaseSampler);
    if (worldParam)
        objectParams.Set(worldParam, world);
    if (normalParam)
        objectParams.Set(normalParam, world);

    for (const auto& sub : subMeshes_)
    {
        const MaterialSlotGpu& mat = (sub.materialIndex >= 0 &&
            static_cast<std::size_t>(sub.materialIndex) < materials_.size())
            ? materials_[sub.materialIndex]
            : fallbackMaterial_;

        if (handles.normalMap) materialParams.SetTexture(handles.normalMap, mat.normal);
        if (handles.opacityMap) materialParams.SetTexture(handles.opacityMap, mat.opacity);
        if (handles.alphaCutoff) materialParams.Set(handles.alphaCutoff, mat.alphaCutoff);

        const RenderOperator op(skinnedGeometry_->GeometryBuffer(), RenderOperator::PT_TRIANGLELIST,
            0, sub.firstIndex, static_cast<int32>(sub.indexCount), const_cast<CVertexFactory*>(&vertexFactory_));
        if (!program.Draw(op, viewParams, materialParams, objectParams))
            return false;
    }
    return true;
}

} // namespace Aurora
