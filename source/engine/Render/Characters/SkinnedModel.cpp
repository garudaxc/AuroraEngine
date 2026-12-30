#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/Textures/GpuTextureCache.h"
#include "Render/Characters/SkinnedModel.h"
#include "Render/RHI/Renderer.h"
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

std::unique_ptr<Texture> UploadRgba8Mips(int width, int height, const std::uint8_t* rgba, bool srgb)
{
    Texture::Desc desc{};
    desc.nWidth = static_cast<uint>(width);
    desc.nHeight = static_cast<uint>(height);
    desc.nDepth = 1;
    desc.nMipLevels = 0;
    desc.nFormat = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
    const Texture::InitialData init{rgba, rowBytes * static_cast<std::size_t>(height), static_cast<uint>(rowBytes)};
    if (auto tex = GRenderDevice->CreateTexture2DMips(desc, &init, 1, true))
        return tex;
    return UploadRgba8(width, height, rgba, srgb);
}

std::unique_ptr<Texture> UploadSingleRgba8(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a, bool srgb)
{
    const std::array<std::uint8_t, 4> px{r, g, b, a};
    return UploadRgba8(1, 1, px.data(), srgb);
}

std::uint8_t SampleChannelNearest(const GltfTextureImage& image, int x, int y, int outW, int outH, int ch)
{
    if (image.rgba.empty() || image.width <= 0 || image.height <= 0)
        return 255;
    const int sx = (std::min)(image.width - 1, (x * image.width) / (std::max)(1, outW));
    const int sy = (std::min)(image.height - 1, (y * image.height) / (std::max)(1, outH));
    return image.rgba[(static_cast<std::size_t>(sy) * image.width + sx) * 4 + static_cast<std::size_t>(ch)];
}

} // namespace

void PbrMaterialBindingHandles::Find(const ShaderProgram& program)
{
    baseTexture = program.FindShaderResource(ShaderValueType::Texture2D, "BaseTexture");
    normalMap = program.FindShaderResource(ShaderValueType::Texture2D, "NormalMap");
    ormMap = program.FindShaderResource(ShaderValueType::Texture2D, "OrmMap");
    emissiveMap = program.FindShaderResource(ShaderValueType::Texture2D, "EmissiveMap");
    alphaCutoff = program.Find(ShaderScope::Material, "AlphaCutoff");
    normalScale = program.Find(ShaderScope::Material, "NormalScale");
    occlusionStrength = program.Find(ShaderScope::Material, "OcclusionStrength");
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

    // Default shared 1x1 fallback textures (UNORM normal + unified 4-slot ORM layout)
    defaultWhite_ = UploadSingleRgba8(255, 255, 255, 255, false);
    defaultBlack_ = UploadSingleRgba8(0, 0, 0, 255, true);
    defaultFlatNormal_ = UploadSingleRgba8(128, 128, 255, 255, false);
    if (!defaultWhite_ || !defaultBlack_ || !defaultFlatNormal_)
    {
        error = "Could not create default material fallback textures.";
        Reset();
        return false;
    }

    fallbackMaterial_.base = defaultWhite_.get();
    fallbackMaterial_.normal = defaultFlatNormal_.get();
    fallbackMaterial_.orm = defaultWhite_.get();
    fallbackMaterial_.emissive = defaultBlack_.get();

    materials_.resize(scene.materials.size());
    for (std::size_t m = 0; m < scene.materials.size(); ++m)
    {
        const auto& src = scene.materials[m];
        auto& dst = materials_[m];
        dst.alphaCutoff = src.alphaMask ? src.alphaCutoff : 0.0f;
        dst.normalScale = src.normalScale;
        dst.occlusionStrength = src.occlusionStrength;

        // BaseColor (alpha kept inline for unified BaseTexture.a mask clipping)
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
            dst.ownedBase = UploadRgba8Mips(img.width, img.height, scaled.data(), true);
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

        // Normal (standard UNORM [0,1] tangent-space XY; decoded in shader with NormalScale)
        if (src.normalImage >= 0 && !scene.images[src.normalImage].rgba.empty())
        {
            const auto& img = scene.images[src.normalImage];
            dst.ownedNormal = UploadRgba8Mips(img.width, img.height, img.rgba.data(), false);
        }

        // Unified ORM (R=AO, G=Roughness, B=Metallic)
        const bool hasAo = src.occlusionImage >= 0 && !scene.images[src.occlusionImage].rgba.empty();
        const bool hasMr = src.metallicRoughnessImage >= 0 && !scene.images[src.metallicRoughnessImage].rgba.empty();
        if (hasAo || hasMr)
        {
            int outW = 1, outH = 1;
            if (hasAo)
            {
                outW = (std::max)(outW, scene.images[src.occlusionImage].width);
                outH = (std::max)(outH, scene.images[src.occlusionImage].height);
            }
            if (hasMr)
            {
                outW = (std::max)(outW, scene.images[src.metallicRoughnessImage].width);
                outH = (std::max)(outH, scene.images[src.metallicRoughnessImage].height);
            }
            std::vector<std::uint8_t> orm(static_cast<std::size_t>(outW) * outH * 4, 255);
            for (int y = 0; y < outH; ++y)
            {
                for (int x = 0; x < outW; ++x)
                {
                    const std::size_t dstIdx = (static_cast<std::size_t>(y) * outW + x) * 4;
                    float aoVal = 1.0f;
                    if (hasAo)
                    {
                        const float rawAo = SampleChannelNearest(scene.images[src.occlusionImage], x, y, outW, outH, 0) / 255.0f;
                        aoVal = 1.0f + src.occlusionStrength * (rawAo - 1.0f);
                    }
                    const float roughVal = hasMr
                        ? (SampleChannelNearest(scene.images[src.metallicRoughnessImage], x, y, outW, outH, 1) / 255.0f) * src.roughnessFactor
                        : src.roughnessFactor;
                    const float metalVal = hasMr
                        ? (SampleChannelNearest(scene.images[src.metallicRoughnessImage], x, y, outW, outH, 2) / 255.0f) * src.metallicFactor
                        : src.metallicFactor;
                    orm[dstIdx + 0] = FloatToByte(aoVal);
                    orm[dstIdx + 1] = FloatToByte(roughVal);
                    orm[dstIdx + 2] = FloatToByte(metalVal);
                    orm[dstIdx + 3] = 255;
                }
            }
            dst.ownedOrm = UploadRgba8Mips(outW, outH, orm.data(), false);
            dst.occlusionStrength = 1.0f; // Already applied during packing.
        }
        else
        {
            dst.ownedOrm = UploadSingleRgba8(255, FloatToByte(src.roughnessFactor), FloatToByte(src.metallicFactor), 255, false);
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
            dst.ownedEmissive = UploadRgba8Mips(img.width, img.height, em.data(), true);
        }
        else if (src.emissiveFactor[0] > 0.0f || src.emissiveFactor[1] > 0.0f || src.emissiveFactor[2] > 0.0f)
        {
            dst.ownedEmissive = UploadSingleRgba8(
                LinearToSrgbByte(src.emissiveFactor[0]),
                LinearToSrgbByte(src.emissiveFactor[1]),
                LinearToSrgbByte(src.emissiveFactor[2]),
                255, true);
        }

        dst.base = dst.ownedBase ? dst.ownedBase.get() : defaultWhite_.get();
        dst.normal = dst.ownedNormal ? dst.ownedNormal.get() : defaultFlatNormal_.get();
        dst.orm = dst.ownedOrm ? dst.ownedOrm.get() : defaultWhite_.get();
        dst.emissive = dst.ownedEmissive ? dst.ownedEmissive.get() : defaultBlack_.get();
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
        casters.push_back({op, world, mat.alphaCutoff > 0.0f ? mat.base : nullptr, mat.alphaCutoff});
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
        if (handles.ormMap) materialParams.SetTexture(handles.ormMap, mat.orm);
        if (handles.emissiveMap) materialParams.SetTexture(handles.emissiveMap, mat.emissive);
        if (handles.alphaCutoff) materialParams.Set(handles.alphaCutoff, mat.alphaCutoff);
        if (handles.normalScale) materialParams.Set(handles.normalScale, mat.normalScale);
        if (handles.occlusionStrength) materialParams.Set(handles.occlusionStrength, mat.occlusionStrength);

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

        if (handles.baseTexture) materialParams.SetTexture(handles.baseTexture, mat.base);
        if (handles.normalMap) materialParams.SetTexture(handles.normalMap, mat.normal);
        if (handles.alphaCutoff) materialParams.Set(handles.alphaCutoff, mat.alphaCutoff);
        if (handles.normalScale) materialParams.Set(handles.normalScale, mat.normalScale);

        const RenderOperator op(skinnedGeometry_->GeometryBuffer(), RenderOperator::PT_TRIANGLELIST,
            0, sub.firstIndex, static_cast<int32>(sub.indexCount), const_cast<CVertexFactory*>(&vertexFactory_));
        if (!program.Draw(op, viewParams, materialParams, objectParams))
            return false;
    }
    return true;
}

void SkinnedModel::AccumulateTextureStats(std::uint32_t& outCount, std::uint32_t& outCompressed, std::uint64_t& outBytes) const
{
    auto add = [&](const Texture* tex) {
        if (!tex)
            return;
        ++outCount;
        if (Surface::IsCompressed(tex->GetDesc().nFormat))
            ++outCompressed;
        outBytes += GpuTextureCache::EstimateTextureBytes(tex);
    };
    add(defaultWhite_.get());
    add(defaultBlack_.get());
    add(defaultFlatNormal_.get());
    for (const auto& mat : materials_)
    {
        add(mat.ownedBase.get());
        add(mat.ownedNormal.get());
        add(mat.ownedOrm.get());
        add(mat.ownedEmissive.get());
    }
}

} // namespace Aurora
