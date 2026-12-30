#include "Core/stdheader.h"
#include "Render/Terrain/TerrainRenderer.h"
#include "Render/Common/GridPatch.h"
#include "Core/Log.h"
#include "Core/DeterministicRandom.h"
#include "Core/Profiler.h"
#include "Render/RHI/Renderer.h"
#include "Render/RHI/RenderProfile.h"
#include "Scene/SceneNode.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Aurora
{
namespace
{

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

bool UseDirectSplatUpload(const TerrainRecipe& recipe)
{
    const auto& source = recipe.splatSource;
    return !recipe.HasLandforms() && source.kind == TextureSourceKind::File && recipe.splatOps.empty() &&
        source.path.size() >= 5 && source.path.compare(source.path.size() - 5, 5, ".ktx2") == 0;
}

template<typename Field>
bool MatchesWorldOrigin(const Field& field, const Vector3f& position)
{
    return field.worldOriginXY.x == position.x && field.worldOriginXY.y == position.y &&
        field.worldOriginZ == position.z;
}

std::shared_ptr<ITextureSource> BuildLayerChannelSource(const TerrainLayerConfig& layer,
    const TextureSourceSpec& spec,
    TextureChannelRole channel,
    std::uint64_t baseSeed)
{
    if (spec.kind == TextureSourceKind::Procedural)
    {
        const TerrainLayerConfig layerCopy = layer;
        // std::hash differs between libc++ and MSVC. Keep legacy desktop seeds
        // while using an identical source key on Android and in its PC preview.
        const auto key = layer.name + ":" + layer.proceduralRecipe;
        const std::uint64_t channelSeed = baseSeed ^ (static_cast<std::uint64_t>(channel) * 0x9e3779b97f4a7c15ull) ^
            (IsMobileRender() ? HashString64(key) : std::hash<std::string>{}(key));
        // The generated pixels also depend on captured layer data outside the declarative source.
        TextureSourceSpec keyed = spec;
        keyed.proceduralParams = nlohmann::json{
            {"params", spec.proceduralParams}, {"name", layer.name}, {"recipe", layer.proceduralRecipe},
            {"seed", channelSeed}, {"channel", TextureChannelRoleName(channel)},
        };
        if (channel == TextureChannelRole::Albedo)
            keyed.proceduralParams["albedo"] = layer.fallbackAlbedo;
        if (channel == TextureChannelRole::Orm)
            keyed.proceduralParams["roughness"] = layer.fallbackRoughness;
        return CreateTextureSourceFromSpec(keyed,
            [layerCopy, channel, channelSeed](const TextureSourceSpec&, const TextureTargetSpec& target,
                TextureMipPayload& out, std::atomic<bool>& cancelled, std::string& error) -> bool {
                const uint32 res = ClampTerrainPowerOfTwo(target.width > 0 ? target.width : 512u, 32u, 2048u);
                std::vector<uint8_t> rgba;
                if (!GenerateProceduralTerrainLayerChannel(layerCopy, channel, res, channelSeed, rgba, &cancelled))
                {
                    error = "Cancelled.";
                    return false;
                }
                const bool srgb = (channel == TextureChannelRole::Albedo);
                const bool isNormal = (channel == TextureChannelRole::Normal);
                out.width = res;
                out.height = res;
                out.format = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
                if (target.generateMips)
                {
                    BuildRgba8MipChain(std::move(rgba), res, res, srgb, isNormal, false, out.mips);
                    out.mipLevels = static_cast<uint32>(out.mips.size());
                }
                else
                {
                    out.mipLevels = 1;
                    out.mips = {std::move(rgba)};
                }
                return out.IsValid();
            }, false);
    }
    return CreateTextureSourceFromSpec(spec);
}

Surface::Format PickSupportedFormat(Surface::Format preferred, Surface::Format fallback)
{
    if (GRenderDevice && GRenderDevice->SupportsTextureFormat(preferred))
        return preferred;
    return fallback;
}

} // namespace

// ============================================================================
// TerrainQuadtree (CDLOD)
// ============================================================================

void TerrainQuadtree::Clear()
{
    nodes_.clear();
    rootIndex_ = -1;
    leafGridDim_ = 0;
    maxLodLevel_ = 0;
    leafWorldSize_ = 16.0f;
}

void TerrainQuadtree::Build(const TerrainCpuField& field, uint32 patchGridSize)
{
    Clear();
    if (!field.IsValid())
        return;

    const uint32 g = (std::max)(8u, patchGridSize);
    const uint32 res = field.resolution;
    uint32 leafDim = (std::max)(1u, res / g);
    // Ensure leafDim is a power of two
    uint32 p2 = 1u;
    while ((p2 << 1) <= leafDim)
        p2 <<= 1;
    leafDim = p2;

    leafGridDim_ = leafDim;
    maxLodLevel_ = 0;
    for (uint32 d = leafDim; d > 1u; d >>= 1)
        ++maxLodLevel_;

    const Vector2f worldMin = field.WorldMinXY();
    const float leafSizeX = field.worldSizeXY.x / static_cast<float>(leafDim);
    const float leafSizeY = field.worldSizeXY.y / static_cast<float>(leafDim);
    leafWorldSize_ = (std::max)(leafSizeX, leafSizeY);

    // Pre-allocate all levels bottom-up: level 0 = leaves, level maxLodLevel_ = root
    std::vector<int> prevLevel(static_cast<size_t>(leafDim) * leafDim, -1);
    const float samplesPerLeaf = static_cast<float>(res - 1u) / static_cast<float>(leafDim);

    for (uint32 ly = 0; ly < leafDim; ++ly)
    {
        const uint32 sy0 = static_cast<uint32>(std::floor(static_cast<float>(ly) * samplesPerLeaf));
        const uint32 sy1 = (std::min)(res - 1u, static_cast<uint32>(std::ceil(static_cast<float>(ly + 1u) * samplesPerLeaf)));
        for (uint32 lx = 0; lx < leafDim; ++lx)
        {
            const uint32 sx0 = static_cast<uint32>(std::floor(static_cast<float>(lx) * samplesPerLeaf));
            const uint32 sx1 = (std::min)(res - 1u, static_cast<uint32>(std::ceil(static_cast<float>(lx + 1u) * samplesPerLeaf)));

            float minZ = (std::numeric_limits<float>::max)();
            float maxZ = (std::numeric_limits<float>::lowest)();
            for (uint32 sy = sy0; sy <= sy1; ++sy)
            {
                const float* row = field.heightMeters.data() + static_cast<size_t>(sy) * res;
                for (uint32 sx = sx0; sx <= sx1; ++sx)
                {
                    minZ = (std::min)(minZ, row[sx]);
                    maxZ = (std::max)(maxZ, row[sx]);
                }
            }
            Node n;
            n.minX = worldMin.x + static_cast<float>(lx) * leafSizeX;
            n.minY = worldMin.y + static_cast<float>(ly) * leafSizeY;
            n.sizeX = leafSizeX;
            n.sizeY = leafSizeY;
            n.minZ = minZ;
            n.maxZ = maxZ;
            n.lodLevel = 0;
            const int idx = static_cast<int>(nodes_.size());
            nodes_.push_back(n);
            prevLevel[static_cast<size_t>(ly) * leafDim + lx] = idx;
        }
    }

    uint32 curDim = leafDim;
    for (uint32 lod = 1; lod <= maxLodLevel_; ++lod)
    {
        const uint32 parentDim = curDim >> 1;
        std::vector<int> curLevel(static_cast<size_t>(parentDim) * parentDim, -1);
        for (uint32 py = 0; py < parentDim; ++py)
        {
            for (uint32 px = 0; px < parentDim; ++px)
            {
                const int c00 = prevLevel[static_cast<size_t>(py * 2u) * curDim + (px * 2u)];
                const int c10 = prevLevel[static_cast<size_t>(py * 2u) * curDim + (px * 2u + 1u)];
                const int c01 = prevLevel[static_cast<size_t>(py * 2u + 1u) * curDim + (px * 2u)];
                const int c11 = prevLevel[static_cast<size_t>(py * 2u + 1u) * curDim + (px * 2u + 1u)];

                Node parent;
                parent.children[0] = c00;
                parent.children[1] = c10;
                parent.children[2] = c01;
                parent.children[3] = c11;
                parent.minX = nodes_[c00].minX;
                parent.minY = nodes_[c00].minY;
                parent.sizeX = nodes_[c00].sizeX * 2.0f;
                parent.sizeY = nodes_[c00].sizeY * 2.0f;
                parent.minZ = (std::min)((std::min)(nodes_[c00].minZ, nodes_[c10].minZ),
                    (std::min)(nodes_[c01].minZ, nodes_[c11].minZ));
                parent.maxZ = (std::max)((std::max)(nodes_[c00].maxZ, nodes_[c10].maxZ),
                    (std::max)(nodes_[c01].maxZ, nodes_[c11].maxZ));
                parent.lodLevel = lod;

                const int idx = static_cast<int>(nodes_.size());
                nodes_.push_back(parent);
                curLevel[static_cast<size_t>(py) * parentDim + px] = idx;
            }
        }
        prevLevel = std::move(curLevel);
        curDim = parentDim;
    }

    rootIndex_ = prevLevel.empty() ? -1 : prevLevel[0];
}

void TerrainQuadtree::ExtractFrustumPlanes(const Matrix4f& vp, Plane outPlanes[6])
{
    // Aurora uses row-vector multiplication: clip = [x, y, z, 1] * VP with D3D/Vulkan depth z in [0, w].
    auto makeNorm = [](float a, float b, float c, float d) -> Plane {
        const float len = std::sqrt(a * a + b * b + c * c);
        if (len > 1e-8f)
            return {a / len, b / len, c / len, d / len};
        return {0.0f, 0.0f, 1.0f, 0.0f};
    };
    outPlanes[0] = makeNorm(vp._14 + vp._11, vp._24 + vp._21, vp._34 + vp._31, vp._44 + vp._41); // Left
    outPlanes[1] = makeNorm(vp._14 - vp._11, vp._24 - vp._21, vp._34 - vp._31, vp._44 - vp._41); // Right
    outPlanes[2] = makeNorm(vp._14 + vp._12, vp._24 + vp._22, vp._34 + vp._32, vp._44 + vp._42); // Bottom
    outPlanes[3] = makeNorm(vp._14 - vp._12, vp._24 - vp._22, vp._34 - vp._32, vp._44 - vp._42); // Top
    outPlanes[4] = makeNorm(vp._13,          vp._23,          vp._33,          vp._43);          // Near (z >= 0)
    outPlanes[5] = makeNorm(vp._14 - vp._13, vp._24 - vp._23, vp._34 - vp._33, vp._44 - vp._43); // Far  (z <= w)
}

bool TerrainQuadtree::AabbIntersectsFrustum(const Node& n, const Plane planes[6])
{
    const float maxX = n.minX + n.sizeX;
    const float maxY = n.minY + n.sizeY;
    for (int i = 0; i < 6; ++i)
    {
        const Plane& p = planes[i];
        const float px = p.a >= 0.0f ? maxX : n.minX;
        const float py = p.b >= 0.0f ? maxY : n.minY;
        const float pz = p.c >= 0.0f ? n.maxZ : n.minZ;
        if (p.a * px + p.b * py + p.c * pz + p.d < 0.0f)
            return false;
    }
    return true;
}

float TerrainQuadtree::DistanceSqPointToNode(const Vector3f& p, const Node& n)
{
    const float cx = std::clamp(p.x, n.minX, n.minX + n.sizeX);
    const float cy = std::clamp(p.y, n.minY, n.minY + n.sizeY);
    const float cz = std::clamp(p.z, n.minZ, n.maxZ);
    const float dx = p.x - cx;
    const float dy = p.y - cy;
    const float dz = p.z - cz;
    return dx * dx + dy * dy + dz * dz;
}

void TerrainQuadtree::SelectRecursive(int nodeIdx,
    const Plane planes[6],
    const Vector3f& cameraPos,
    const std::vector<float>& lodRanges,
    float morphStartRatio,
    uint32 minLodLevel,
    std::vector<GpuTerrainPatchInstance>& outPatches,
    std::vector<uint32>* outLodHistogram) const
{
    if (nodeIdx < 0)
        return;
    const Node& n = nodes_[static_cast<size_t>(nodeIdx)];
    if (!AabbIntersectsFrustum(n, planes))
        return;

    const auto emitNode = [&](const Node& target) {
        GpuTerrainPatchInstance inst{};
        inst.originAndSize[0] = target.minX;
        inst.originAndSize[1] = target.minY;
        inst.originAndSize[2] = target.sizeX;
        inst.morphParams[2] = target.sizeY;
        inst.originAndSize[3] = static_cast<float>(target.lodLevel);
        const float rangeEnd = lodRanges[target.lodLevel] * 0.98f;
        const float rangeStart = lodRanges[target.lodLevel] * morphStartRatio;
        inst.morphParams[0] = rangeStart;
        inst.morphParams[1] = (std::max)(rangeStart + 1.0f, rangeEnd);
        outPatches.push_back(inst);
        if (outLodHistogram && target.lodLevel < outLodHistogram->size())
            ++(*outLodHistogram)[target.lodLevel];
    };

    if (n.lodLevel <= minLodLevel || n.children[0] < 0)
    {
        emitNode(n);
        return;
    }

    const float childRange = lodRanges[n.lodLevel - 1u];
    const float distSq = DistanceSqPointToNode(cameraPos, n);
    if (distSq > childRange * childRange)
    {
        emitNode(n);
        return;
    }

    for (int i = 0; i < 4; ++i)
    {
        const int childIdx = n.children[i];
        if (childIdx < 0)
            continue;
        const Node& child = nodes_[static_cast<size_t>(childIdx)];
        if (!AabbIntersectsFrustum(child, planes))
            continue;
        const float childDistSq = DistanceSqPointToNode(cameraPos, child);
        if (child.lodLevel <= minLodLevel || child.children[0] < 0 ||
            childDistSq > lodRanges[child.lodLevel - 1u] * lodRanges[child.lodLevel - 1u])
        {
            emitNode(child);
        }
        else
        {
            SelectRecursive(childIdx, planes, cameraPos, lodRanges, morphStartRatio,
                minLodLevel, outPatches, outLodHistogram);
        }
    }
}

void TerrainQuadtree::SelectPatches(const Matrix4f& viewProj,
    const Vector3f& cameraPos,
    float lodDistanceScale,
    float morphStartRatio,
    uint32 minLodLevel,
    std::vector<GpuTerrainPatchInstance>& outPatches,
    std::vector<uint32>* outLodHistogram) const
{
    outPatches.clear();
    if (outLodHistogram)
        outLodHistogram->assign(maxLodLevel_ + 1u, 0u);
    if (rootIndex_ < 0)
        return;

    Plane planes[6];
    ExtractFrustumPlanes(viewProj, planes);

    // Guarantee R_{l-1} - R_{l-2} > sqrt(2) * S_l across all levels so adjacent leaf LOD delta never exceeds 1.
    const float safeScale = (std::max)(1.0f, lodDistanceScale);
    const float baseRange = safeScale * leafWorldSize_ * 3.0f;
    std::vector<float> lodRanges(maxLodLevel_ + 1u);
    for (uint32 l = 0; l <= maxLodLevel_; ++l)
        lodRanges[l] = baseRange * static_cast<float>(1u << l);

    const uint32 clampedMinLod = (std::min)(minLodLevel, maxLodLevel_);
    const float clampedMorphStart = std::clamp(morphStartRatio, 0.25f, 0.92f);
    SelectRecursive(rootIndex_, planes, cameraPos, lodRanges, clampedMorphStart,
        clampedMinLod, outPatches, outLodHistogram);
}

void TerrainQuadtree::SelectShadowRecursive(int nodeIdx,
    const Plane planes[6],
    uint32 targetLod,
    std::vector<GpuTerrainPatchInstance>& outPatches) const
{
    if (nodeIdx < 0)
        return;
    const Node& n = nodes_[static_cast<size_t>(nodeIdx)];
    if (!AabbIntersectsFrustum(n, planes))
        return;
    if (n.lodLevel <= targetLod || n.children[0] < 0)
    {
        GpuTerrainPatchInstance inst{};
        inst.originAndSize[0] = n.minX;
        inst.originAndSize[1] = n.minY;
        inst.originAndSize[2] = n.sizeX;
        inst.morphParams[2] = n.sizeY;
        inst.originAndSize[3] = static_cast<float>(n.lodLevel);
        inst.morphParams[0] = 1e9f;
        inst.morphParams[1] = 2e9f;
        outPatches.push_back(inst);
        return;
    }
    for (int i = 0; i < 4; ++i)
        SelectShadowRecursive(n.children[i], planes, targetLod, outPatches);
}

void TerrainQuadtree::SelectShadowPatches(const Matrix4f& lightWorldToClip,
    uint32 targetShadowLod,
    std::vector<GpuTerrainPatchInstance>& outPatches) const
{
    outPatches.clear();
    if (rootIndex_ < 0)
        return;
    Plane planes[6];
    ExtractFrustumPlanes(lightWorldToClip, planes);
    SelectShadowRecursive(rootIndex_, planes, (std::min)(targetShadowLod, maxLodLevel_), outPatches);
}

// ============================================================================
// Shader Program Bindings
// ============================================================================

bool TerrainRenderer::ForwardProgramState::Bind(const std::shared_ptr<const ShaderAsset>& asset, std::string& error)
{
    Reset();
    auto prog = std::make_unique<ShaderProgram>();
    if (!prog->Create(asset, error))
        return false;

    view = prog->MakeParameters(ShaderScope::View);
    material = prog->MakeParameters(ShaderScope::Material);
    object = prog->MakeParameters(ShaderScope::Draw);
    shadow.Find(*prog);
    fog.Find(*prog);
    rtao.Find(*prog);
    rtShadow.Find(*prog);
    viz.Find(*prog);

    viewProj = prog->Find(ShaderScope::View, "ViewProjection");
    lightDir = prog->Find(ShaderScope::View, "LightDirection");
    lightIntensity = prog->Find(ShaderScope::View, "LightIntensity");
    lightColor = prog->Find(ShaderScope::View, "LightColor");
    camPos = prog->Find(ShaderScope::View, "CameraPosition");

    minXYSizeXY = prog->Find(ShaderScope::Draw, "TerrainMinXY_SizeXY");
    heightParams = prog->Find(ShaderScope::Draw, "TerrainHeightParams");
    texelParams = prog->Find(ShaderScope::Draw, "TerrainTexelParams");
    morphCamera = prog->Find(ShaderScope::Draw, "TerrainMorphCamera");

    layerTileScales = prog->Find(ShaderScope::Material, "LayerTileScales");
    layerHeightContrasts = prog->Find(ShaderScope::Material, "LayerHeightContrasts");
    layerTriplanarMask = prog->Find(ShaderScope::Material, "LayerTriplanarMask");
    triplanarSlopeParams = prog->Find(ShaderScope::Material, "TriplanarSlopeParams");
    macroParams = prog->Find(ShaderScope::Material, "MacroParams");

    heightmapTex = prog->FindShaderResource(ShaderValueType::Texture2D, "TerrainHeightmap");
    splatmapTex = prog->FindShaderResource(ShaderValueType::Texture2D, "TerrainSplatMap");
    albedoArrayTex = prog->FindShaderResource(ShaderValueType::Texture2DArray, "LayerAlbedoArray");
    normalArrayTex = prog->FindShaderResource(ShaderValueType::Texture2DArray, "LayerNormalArray");
    ormArrayTex = prog->FindShaderResource(ShaderValueType::Texture2DArray, "LayerOrmArray");
    heightArrayTex = prog->FindShaderResource(ShaderValueType::Texture2DArray, "LayerHeightArray");
    macroTex = prog->FindShaderResource(ShaderValueType::Texture2D, "MacroVariationMap");
    clampSampler = prog->FindShaderResource(ShaderValueType::Sampler, "TerrainClampSampler");
    wrapSampler = prog->FindShaderResource(ShaderValueType::Sampler, "TerrainWrapSampler");

    if (!viewProj || !minXYSizeXY || !heightParams || !heightmapTex || !splatmapTex || !albedoArrayTex)
    {
        error = "Terrain forward shader is missing required CDLOD parameters.";
        return false;
    }

    program = std::move(prog);
    return true;
}

void TerrainRenderer::ForwardProgramState::Reset()
{
    program.reset();
    view = {};
    material = {};
    object = {};
}

bool TerrainRenderer::ShadowProgramState::Bind(const std::shared_ptr<const ShaderAsset>& asset, std::string& error)
{
    Reset();
    auto prog = std::make_unique<ShaderProgram>();
    if (!prog->Create(asset, error))
        return false;
    view = prog->MakeParameters(ShaderScope::View);
    material = prog->MakeParameters(ShaderScope::Material);
    object = prog->MakeParameters(ShaderScope::Draw);
    shadowViewProj = prog->Find(ShaderScope::View, "ShadowWorldToClip");
    minXYSizeXY = prog->Find(ShaderScope::Draw, "TerrainMinXY_SizeXY");
    heightParams = prog->Find(ShaderScope::Draw, "TerrainHeightParams");
    texelParams = prog->Find(ShaderScope::Draw, "TerrainTexelParams");
    morphCamera = prog->Find(ShaderScope::Draw, "TerrainMorphCamera");
    heightmapTex = prog->FindShaderResource(ShaderValueType::Texture2D, "TerrainHeightmap");
    clampSampler = prog->FindShaderResource(ShaderValueType::Sampler, "TerrainClampSampler");
    if (!shadowViewProj || !minXYSizeXY || !heightmapTex)
    {
        error = "Terrain shadow caster shader is missing required parameters.";
        return false;
    }
    program = std::move(prog);
    return true;
}

void TerrainRenderer::ShadowProgramState::Reset()
{
    program.reset();
    view = {};
    material = {};
    object = {};
}

bool TerrainRenderer::GBufferProgramState::Bind(const std::shared_ptr<const ShaderAsset>& asset, std::string& error)
{
    Reset();
    auto prog = std::make_unique<ShaderProgram>();
    if (!prog->Create(asset, error))
        return false;
    view = prog->MakeParameters(ShaderScope::View);
    material = prog->MakeParameters(ShaderScope::Material);
    object = prog->MakeParameters(ShaderScope::Draw);
    viewProj = prog->Find(ShaderScope::View, "ViewProjection");
    minXYSizeXY = prog->Find(ShaderScope::Draw, "TerrainMinXY_SizeXY");
    heightParams = prog->Find(ShaderScope::Draw, "TerrainHeightParams");
    texelParams = prog->Find(ShaderScope::Draw, "TerrainTexelParams");
    morphCamera = prog->Find(ShaderScope::Draw, "TerrainMorphCamera");
    heightmapTex = prog->FindShaderResource(ShaderValueType::Texture2D, "TerrainHeightmap");
    clampSampler = prog->FindShaderResource(ShaderValueType::Sampler, "TerrainClampSampler");
    if (!viewProj || !minXYSizeXY || !heightmapTex)
    {
        error = "Terrain RTAO GBuffer shader is missing required parameters.";
        return false;
    }
    program = std::move(prog);
    return true;
}

void TerrainRenderer::GBufferProgramState::Reset()
{
    program.reset();
    view = {};
    material = {};
    object = {};
}

// ============================================================================
// TerrainRenderer Lifecycle & Resource Setup
// ============================================================================

bool TerrainRenderer::Initialize(IShaderAssetLibrary& assets, std::string& error)
{
    Reset();
    error.clear();
    if (!GRenderDevice || GRenderDevice->GetDeviceGeneration() == 0)
    {
        error = "TerrainRenderer requires an active render device.";
        return false;
    }

    forwardAsset_ = assets.Load(ForwardShaderId, error);
    if (!forwardAsset_)
        return false;

    std::string shadowErr;
    if (assets.Contains(ShadowCasterShaderId))
    {
        shadowAsset_ = assets.Load(ShadowCasterShaderId, shadowErr);
        if (!shadowAsset_)
        {
            error = "Failed to load terrain-shadow-caster: " + shadowErr;
            Reset();
            return false;
        }
    }
    else
    {
        error = "Shader asset library does not contain terrain-shadow-caster.";
        Reset();
        return false;
    }
    std::string gbufErr;
    if (assets.Contains(RtaoGBufferShaderId))
        gbufferAsset_ = assets.Load(RtaoGBufferShaderId, gbufErr);

    vertexFactory_ = CVertexFactory{};
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0, 0, 0});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TEXCOORD, 1, 1, 1});
    vertexFactory_.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TEXCOORD, 2, 1, 1});
    vertexFactory_.mStride = sizeof(float) * 2u;
    vertexFactory_.mInstanceStride = sizeof(GpuTerrainPatchInstance);

    if (!forward_.Bind(forwardAsset_, error) || !forward_.program->Prepare(vertexFactory_))
    {
        if (error.empty())
            error = "TerrainRenderer forward vertex layout mismatch.";
        Reset();
        return false;
    }

    if (IsMobileRender() && assets.Contains("terrain-cdlod-compact"))
    {
        std::string detail;
        const auto asset = assets.Load("terrain-cdlod-compact", detail);
        compact_ = std::make_unique<ForwardProgramState>();
        if (!asset || !compact_->Bind(asset, detail) || !compact_->program->Prepare(vertexFactory_))
        {
            compact_.reset();
            if (GLog) GLog->Warning("Terrain compact lighting unavailable: %s", detail.c_str());
        }
    }

    if (shadowAsset_)
    {
        if (!shadow_.Bind(shadowAsset_, shadowErr) || !shadow_.program->Prepare(vertexFactory_))
        {
            error = shadowErr.empty() ? "Terrain shadow caster vertex layout mismatch." : shadowErr;
            Reset();
            return false;
        }
    }

    if (gbufferAsset_)
    {
        if (!gbuffer_.Bind(gbufferAsset_, gbufErr) || !gbuffer_.program->Prepare(vertexFactory_))
        {
            gbuffer_.Reset();
            if (GLog && !gbufErr.empty())
                GLog->Warning("Terrain RTAO GBuffer unavailable: %s", gbufErr.c_str());
        }
    }

    EnsureFallbackTextures();
    deviceGeneration_ = GRenderDevice->GetDeviceGeneration();
    initialized_ = true;
    return true;
}

void TerrainRenderer::Reset()
{
    entries_.clear();
    patchMeshes_.clear();
    forward_.Reset();
    compact_.reset();
    shadow_.Reset();
    gbuffer_.Reset();
    forwardAsset_.reset();
    shadowAsset_.reset();
    gbufferAsset_.reset();
    fallbackHeightTex_.reset();
    fallbackSplatTex_.reset();
    fallbackMacroTex_.reset();
    fallbackAlbedoArray_.reset();
    fallbackNormalArray_.reset();
    fallbackOrmArray_.reset();
    fallbackHeightArray_.reset();
    initialized_ = false;
    deviceGeneration_ = 0;
    lastStats_ = {};
}

void TerrainRenderer::EnsureFallbackTextures()
{
    if (!GRenderDevice)
        return;

    auto make2D = [](Surface::Format fmt, const void* pixels, size_t size, uint rowPitch) {
        Texture::Desc d{};
        d.nWidth = d.nHeight = d.nDepth = d.nMipLevels = 1;
        d.nFormat = fmt;
        d.nUsage = Surface::USAGE_DEFAULT;
        return GRenderDevice->CreateTexture2D(d, {pixels, size, rowPitch});
    };
    auto makeArray4 = [](Surface::Format fmt, const std::array<uint8_t, 4>& px) {
        Texture::Desc d{};
        d.nWidth = d.nHeight = 1;
        d.nDepth = 4;
        d.nMipLevels = 1;
        d.nFormat = fmt;
        d.nUsage = Surface::USAGE_DEFAULT;
        std::array<Texture::InitialData, 4> subs{};
        for (auto& s : subs)
            s = {px.data(), 4u, 4u};
        return GRenderDevice->CreateTexture2DArray(d, subs.data(), subs.size());
    };

    const uint16_t zeroH = 0;
    fallbackHeightTex_ = make2D(Surface::FMT_R16_UNORM, &zeroH, sizeof(zeroH), sizeof(zeroH));
    const std::array<uint8_t, 4> splat0{255, 0, 0, 0};
    fallbackSplatTex_ = make2D(Surface::FMT_R8G8B8A8, splat0.data(), 4u, 4u);
    const std::array<uint8_t, 4> midGray{128, 128, 128, 255};
    fallbackMacroTex_ = make2D(Surface::FMT_R8G8B8A8, midGray.data(), 4u, 4u);
    const std::array<uint8_t, 4> defaultAlb{96, 118, 76, 255};
    fallbackAlbedoArray_ = makeArray4(Surface::FMT_R8G8B8A8_SRGB, defaultAlb);
    const std::array<uint8_t, 4> flatNormal{128, 128, 255, 255};
    fallbackNormalArray_ = makeArray4(Surface::FMT_R8G8B8A8, flatNormal);
    const std::array<uint8_t, 4> defaultOrm{255, 217, 0, 255};
    fallbackOrmArray_ = makeArray4(Surface::FMT_R8G8B8A8, defaultOrm);
    fallbackHeightArray_ = makeArray4(Surface::FMT_R8G8B8A8, midGray);
}

TerrainRenderer::PatchMesh* TerrainRenderer::GetOrCreatePatchMesh(uint32 gridSize)
{
    const uint32 g = gridSize >= 24u ? 32u : (gridSize <= 12u ? 8u : 16u);
    if (const auto it = patchMeshes_.find(g); it != patchMeshes_.end())
        return &it->second;

    PatchMesh mesh;
    mesh.gridSize = g;
    mesh.indexCount = g * g * 6u;
    mesh.geometry = CreateGridPatch(g);
    if (!mesh.geometry)
        return nullptr;

    auto [it, _] = patchMeshes_.emplace(g, std::move(mesh));
    return &it->second;
}

bool TerrainRenderer::EnsurePatchInstanceBuffer(std::unique_ptr<GPUBuffer>& buffer,
    std::uint32_t& capacity,
    const std::vector<GpuTerrainPatchInstance>& patches)
{
    if (patches.empty() || !GRenderDevice)
        return false;
    const uint32 count = static_cast<uint32>(patches.size());
    if (!buffer || capacity < count)
    {
        const uint32 cap = (std::max)(256u, count + (count >> 1));
        GPUBufferDesc desc{};
        desc.byteSize = cap * sizeof(GpuTerrainPatchInstance);
        desc.elementStride = sizeof(GpuTerrainPatchInstance);
        desc.usage = GPUBufferUsage::Dynamic;
        desc.bindFlags = GPU_BUFFER_BIND_VERTEX;
        buffer = GRenderDevice->CreateBuffer(desc, nullptr);
        if (!buffer)
        {
            capacity = 0;
            return false;
        }
        capacity = cap;
    }
    const size_t fullByteSize = static_cast<size_t>(capacity) * sizeof(GpuTerrainPatchInstance);
    if (count == capacity)
        return GRenderDevice->UpdateBuffer(*buffer, patches.data(), fullByteSize);

    // RHI UpdateBuffer requires exact byteSize matching buffer capacity.
    std::vector<GpuTerrainPatchInstance> padded(capacity);
    std::memcpy(padded.data(), patches.data(), static_cast<size_t>(count) * sizeof(GpuTerrainPatchInstance));
    return GRenderDevice->UpdateBuffer(*buffer, padded.data(), fullByteSize);
}

// ============================================================================
// Async Terrain Build Orchestration
// ============================================================================

void TerrainRenderer::KickHeightBuild(TerrainGpuEntry& entry)
{
    entry.heightTex.SetFallbackTexture(fallbackHeightTex_.get());
    entry.heightTex.SetDynamicGpuUpdate(true);
    entry.heightTex.SetRetainCpuPayload(true);
    entry.splatTex.SetFallbackTexture(fallbackSplatTex_.get());
    entry.macroTex.SetFallbackTexture(fallbackMacroTex_.get());
    entry.albedoArray.SetFallbackTexture(fallbackAlbedoArray_.get());
    entry.normalArray.SetFallbackTexture(fallbackNormalArray_.get());
    entry.ormArray.SetFallbackTexture(fallbackOrmArray_.get());
    entry.heightArray.SetFallbackTexture(fallbackHeightArray_.get());
    entry.layersRequested = false;

    auto pending = std::make_shared<TerrainGpuEntry::PendingField>();
    entry.pendingCpuField = pending;
    const TerrainRecipe recipeCopy = entry.recipe;

    // The callback produces the CPU field as well as the mip payload. A cached mip alone
    // would leave the quadtree and physics empty after eviction, so use an anonymous source.
    TextureSourceSpec heightSpec;
    heightSpec.kind = TextureSourceKind::Procedural;
    auto heightSource = CreateTextureSourceFromSpec(heightSpec,
        [recipeCopy, pending](const TextureSourceSpec&, const TextureTargetSpec&,
            TextureMipPayload& out, std::atomic<bool>& cancelled, std::string& error) -> bool {
            if (recipeCopy.HasLandforms())
                pending->value = BuildSharedTerrainField(recipeCopy, &cancelled, error);
            else
            {
                auto field = std::make_shared<TerrainCpuField>();
                if (!GenerateTerrainHeightFieldFromSource(recipeCopy, *field, &cancelled, error) ||
                    (!UseDirectSplatUpload(recipeCopy) &&
                     !GenerateTerrainSplatFromSource(recipeCopy, *field, &cancelled, error))) return false;
                pending->value = std::move(field);
            }
            const auto& pendingField = pending->value;
            if (!pendingField) return false;

            out.width = pendingField->resolution;
            out.height = pendingField->resolution;
            out.format = Surface::FMT_R16_UNORM;
            out.mipLevels = 1;
            std::vector<uint8_t> bytes(pendingField->heightUnorm16.size() * 2u);
            std::memcpy(bytes.data(), pendingField->heightUnorm16.data(), bytes.size());
            out.mips = {std::move(bytes)};
            return out.IsValid();
        }, false);

    TextureTargetSpec hTarget;
    hTarget.width = recipeCopy.heightmapResolution;
    hTarget.height = recipeCopy.heightmapResolution;
    hTarget.targetFormat = Surface::FMT_R16_UNORM;
    hTarget.generateMips = false;
    entry.heightTex.Request(std::move(heightSource), hTarget);
}

void TerrainRenderer::KickSplatAndLayerBuilds(TerrainGpuEntry& entry)
{
    if (!entry.cpuField || !entry.cpuField->IsValid())
        return;

    const TerrainRecipe recipeCopy = entry.recipe;
    // 1. SplatMap (external or procedural -> BC7_UNORM on background worker)
    {
        TextureTargetSpec sTarget;
        sTarget.width = recipeCopy.splatmapResolution;
        sTarget.height = recipeCopy.splatmapResolution;
        sTarget.targetFormat = PickSupportedFormat(Surface::FMT_BC7_UNORM, Surface::FMT_R8G8B8A8);
        sTarget.generateMips = true;
        sTarget.isSplatWeights = true;

        if (UseDirectSplatUpload(recipeCopy))
        {
            entry.splatTex.Request(CreateTextureSourceFromSpec(recipeCopy.splatSource), sTarget);
        }
        else
        {
            TextureSourceSpec procSplat;
            procSplat.kind = TextureSourceKind::Procedural;
            auto src = CreateTextureSourceFromSpec(procSplat,
                [field = entry.cpuField](const TextureSourceSpec&, const TextureTargetSpec&,
                    TextureMipPayload& out, std::atomic<bool>& cancelled, std::string& error) -> bool {
                    if (cancelled.load(std::memory_order_relaxed))
                    {
                        error = "Cancelled.";
                        return false;
                    }
                    out.width = out.height = field->splatResolution;
                    out.format = Surface::FMT_R8G8B8A8;
                    BuildRgba8MipChain(field->splatRgba8, out.width, out.height, false, false, true, out.mips);
                    out.mipLevels = static_cast<uint32>(out.mips.size());
                    return out.IsValid();
                });
            entry.splatTex.Request(std::move(src), sTarget);
        }
    }

    // 2. Macro variation texture (256x256 BC4_UNORM)
    {
        TextureTargetSpec mTarget;
        mTarget.width = 256u;
        mTarget.height = 256u;
        mTarget.targetFormat = PickSupportedFormat(Surface::FMT_BC4_UNORM, Surface::FMT_R8G8B8A8);
        mTarget.generateMips = true;

        if (recipeCopy.macro.source.kind == TextureSourceKind::File && !recipeCopy.macro.source.path.empty())
        {
            entry.macroTex.Request(CreateTextureSourceFromSpec(recipeCopy.macro.source), mTarget);
        }
        else
        {
            TextureSourceSpec mSpec;
            mSpec.kind = TextureSourceKind::Procedural;
            mSpec.proceduralRecipe = "terrain_macro";
            mSpec.proceduralParams = nlohmann::json{{"seed", recipeCopy.seed}};
            const std::uint64_t seed = recipeCopy.seed;
            auto mSrc = CreateTextureSourceFromSpec(mSpec,
                [seed](const TextureSourceSpec&, const TextureTargetSpec& target,
                    TextureMipPayload& out, std::atomic<bool>& cancelled, std::string& error) -> bool {
                    if (cancelled.load(std::memory_order_relaxed))
                    {
                        error = "Cancelled.";
                        return false;
                    }
                    std::vector<uint8_t> rgba;
                    GenerateMacroVariationRgba8(target.width > 0 ? target.width : 256u, seed, rgba);
                    out.width = target.width > 0 ? target.width : 256u;
                    out.height = target.height > 0 ? target.height : 256u;
                    out.format = Surface::FMT_R8G8B8A8;
                    BuildRgba8MipChain(std::move(rgba), out.width, out.height, false, false, false, out.mips);
                    out.mipLevels = static_cast<uint32>(out.mips.size());
                    return out.IsValid();
                }, false);
            entry.macroTex.Request(std::move(mSrc), mTarget);
        }
    }

    // 3. Four heterogeneous Texture2DArrays (Albedo BC7_SRGB, Normal BC5_UNORM, ORM BC7_UNORM, Height BC4_UNORM)
    std::vector<std::shared_ptr<ITextureSource>> albedoSlices(4);
    std::vector<std::shared_ptr<ITextureSource>> normalSlices(4);
    std::vector<std::shared_ptr<ITextureSource>> ormSlices(4);
    std::vector<std::shared_ptr<ITextureSource>> heightSlices(4);

    for (size_t i = 0; i < 4; ++i)
    {
        const auto& layer = recipeCopy.layers[i];
        const std::uint64_t layerSeed = recipeCopy.seed ^ ((static_cast<std::uint64_t>(i) + 17ull) * 0xbf58476d1ce4e5b9ull);
        albedoSlices[i] = BuildLayerChannelSource(layer, layer.albedoSource, TextureChannelRole::Albedo, layerSeed);
        normalSlices[i] = BuildLayerChannelSource(layer, layer.normalSource, TextureChannelRole::Normal, layerSeed);
        ormSlices[i] = BuildLayerChannelSource(layer, layer.ormSource, TextureChannelRole::Orm, layerSeed);
        heightSlices[i] = BuildLayerChannelSource(layer, layer.heightSource, TextureChannelRole::Height, layerSeed);
    }

    const uint32 layerRes = recipeCopy.layerTextureResolution;

    TextureTargetSpec albTarget;
    albTarget.width = albTarget.height = layerRes;
    albTarget.targetFormat = PickSupportedFormat(Surface::FMT_BC7_SRGB, Surface::FMT_R8G8B8A8_SRGB);
    albTarget.generateMips = true;
    albTarget.isSrgb = true;
    entry.albedoArray.Request(std::move(albedoSlices), albTarget);

    TextureTargetSpec nrmTarget;
    nrmTarget.width = nrmTarget.height = layerRes;
    nrmTarget.targetFormat = PickSupportedFormat(Surface::FMT_BC5_UNORM, Surface::FMT_R8G8B8A8);
    nrmTarget.generateMips = true;
    nrmTarget.isNormalMap = true;
    entry.normalArray.Request(std::move(normalSlices), nrmTarget);

    TextureTargetSpec ormTarget;
    ormTarget.width = ormTarget.height = layerRes;
    ormTarget.targetFormat = PickSupportedFormat(Surface::FMT_BC7_UNORM, Surface::FMT_R8G8B8A8);
    ormTarget.generateMips = true;
    entry.ormArray.Request(std::move(ormSlices), ormTarget);

    TextureTargetSpec hTarget;
    hTarget.width = hTarget.height = layerRes;
    hTarget.targetFormat = PickSupportedFormat(Surface::FMT_BC4_UNORM, Surface::FMT_R8G8B8A8);
    hTarget.generateMips = true;
    entry.heightArray.Request(std::move(heightSlices), hTarget);

    entry.layersRequested = true;
}

void TerrainRenderer::PublishHeight(TerrainGpuEntry& entry)
{
    if (!entry.pendingCpuField)
        return;
    entry.cpuField = std::move(entry.pendingCpuField->value);
    entry.pendingCpuField.reset();
    entry.quadtree.Build(*entry.cpuField, entry.recipe.patchGridSize);
    entry.heightUploadedRevision = entry.requestedRevision;
    KickSplatAndLayerBuilds(entry);
}

bool TerrainRenderer::WaitForBuild(TerrainGpuEntry& entry, std::string& error)
{
    if (!entry.heightTex.WaitReady(error))
        return false;
    PublishHeight(entry);

    // Drain every submitted child even when a sibling fails. Preserve the first useful error.
    auto wait = [&error](auto& texture, const char* label) {
        std::string detail;
        if (!texture.WaitReady(detail) && error.empty())
            error = std::string(label) + ": " + detail;
    };
    wait(entry.splatTex, "Terrain splat");
    wait(entry.macroTex, "Terrain macro");
    wait(entry.albedoArray, "Terrain albedo");
    wait(entry.normalArray, "Terrain normal");
    wait(entry.ormArray, "Terrain ORM");
    wait(entry.heightArray, "Terrain height layers");
    return error.empty();
}

void TerrainRenderer::UpdateEntryComponentStats(TerrainComponent& comp, const TerrainGpuEntry& entry) const
{
    if (entry.cpuField && entry.heightUploadedRevision == entry.requestedRevision)
        comp.UpdateRuntimeBounds(entry.cpuField->actualMinZ, entry.cpuField->actualMaxZ, entry.cpuField->worldOriginZ);
    int readyCount = 0;
    const int totalStages = 7;
    if (entry.heightTex.State() == ManagedTextureState::Ready) ++readyCount;
    if (entry.splatTex.State() == ManagedTextureState::Ready) ++readyCount;
    if (entry.macroTex.State() == ManagedTextureState::Ready) ++readyCount;
    if (entry.albedoArray.State() == ManagedTextureState::Ready) ++readyCount;
    if (entry.normalArray.State() == ManagedTextureState::Ready) ++readyCount;
    if (entry.ormArray.State() == ManagedTextureState::Ready) ++readyCount;
    if (entry.heightArray.State() == ManagedTextureState::Ready) ++readyCount;

    const bool anyFailed =
        entry.heightTex.State() == ManagedTextureState::Failed ||
        entry.splatTex.State() == ManagedTextureState::Failed ||
        entry.macroTex.State() == ManagedTextureState::Failed ||
        entry.albedoArray.State() == ManagedTextureState::Failed ||
        entry.normalArray.State() == ManagedTextureState::Failed ||
        entry.ormArray.State() == ManagedTextureState::Failed ||
        entry.heightArray.State() == ManagedTextureState::Failed;

    if (anyFailed)
        comp.buildState_ = "failed";
    else if (readyCount == totalStages)
        comp.buildState_ = "ready";
    else if (entry.heightTex.State() != ManagedTextureState::Ready)
        comp.buildState_ = "generating_height";
    else
        comp.buildState_ = "compressing_textures";

    comp.buildProgress_ = static_cast<float>(readyCount) / static_cast<float>(totalStages);
    comp.estimatedVramBytes_ =
        entry.heightTex.EstimatedVramBytes() +
        entry.splatTex.EstimatedVramBytes() +
        entry.macroTex.EstimatedVramBytes() +
        entry.albedoArray.EstimatedVramBytes() +
        entry.normalArray.EstimatedVramBytes() +
        entry.ormArray.EstimatedVramBytes() +
        entry.heightArray.EstimatedVramBytes();
    comp.uncompressedEquivalentBytes_ =
        entry.heightTex.UncompressedEquivalentBytes() +
        entry.splatTex.UncompressedEquivalentBytes() +
        entry.macroTex.UncompressedEquivalentBytes() +
        entry.albedoArray.UncompressedEquivalentBytes() +
        entry.normalArray.UncompressedEquivalentBytes() +
        entry.ormArray.UncompressedEquivalentBytes() +
        entry.heightArray.UncompressedEquivalentBytes();
}

void TerrainRenderer::EvictUnusedEntries()
{
    for (auto it = entries_.begin(); it != entries_.end(); )
    {
        if (frameCounter_ > it->second->lastUseFrame + 120u)
            it = entries_.erase(it);
        else
            ++it;
    }
}

bool TerrainRenderer::Prepare(ExtractedRenderScene& extracted, bool syncBuild, std::string& error,
    bool staging)
{
    GA_PROFILE_SCOPE_CAT("TerrainRenderer::Prepare", ProfileCategory::Render);
    error.clear();
    if (!initialized_)
        return true;

    ++frameCounter_;
    lastStats_ = {};
    lastStats_.terrainCount = static_cast<std::uint32_t>(extracted.terrains.size());

    // Candidate entries share one frame's upload allowance. Keep a bounded
    // number of heightfields and their texture arrays in flight at a time.
    int stagedUploads = 2;
    unsigned building = 0;
    for (auto& draw : extracted.terrains)
    {
        if (!draw.terrain)
            continue;
        if (staging && building >= 2 && !entries_.count(draw.nodeId))
            continue;
        auto& slot = entries_[draw.nodeId];
        if (!slot)
            slot = std::make_shared<TerrainGpuEntry>();
        auto& entry = *slot;
        entry.lastUseFrame = frameCounter_;

        const Vector3f nodeWorldPos = draw.node ? draw.node->WorldPosition() : Vector3f::ZERO;
        if (entry.requestedRevision != draw.terrain->terrainRevision_ || draw.terrain->terrainDirty_ ||
            !MatchesWorldOrigin(entry.recipe, nodeWorldPos))
        {
            TerrainRecipe parsed;
            if (!ParseTerrainRecipe(*draw.terrain, nodeWorldPos, parsed, error))
                return false;
            entry.recipe = std::move(parsed);
            entry.requestedRevision = draw.terrain->terrainRevision_;
            draw.terrain->terrainDirty_ = false;
            KickHeightBuild(entry);
        }

        if (syncBuild)
        {
            if (!WaitForBuild(entry, error))
            {
                if (draw.mutableTerrain)
                    UpdateEntryComponentStats(*draw.mutableTerrain, entry);
                return false;
            }
        }
        else
        {
            // Non-blocking frame-budgeted GPU upload polling (max 2 GPU uploads per frame)
            int perTerrain = 2;
            auto& uploadsLeft = staging ? stagedUploads : perTerrain;
            if (uploadsLeft > 0 && entry.heightTex.PollUpload())
                --uploadsLeft;
            if (entry.heightTex.State() == ManagedTextureState::Ready)
                PublishHeight(entry);

            if (entry.layersRequested)
            {
                if (uploadsLeft > 0 && entry.splatTex.PollUpload()) --uploadsLeft;
                if (uploadsLeft > 0 && entry.macroTex.PollUpload()) --uploadsLeft;
                if (uploadsLeft > 0 && entry.albedoArray.PollUpload()) --uploadsLeft;
                if (uploadsLeft > 0 && entry.normalArray.PollUpload()) --uploadsLeft;
                if (uploadsLeft > 0 && entry.ormArray.PollUpload()) --uploadsLeft;
                if (uploadsLeft > 0 && entry.heightArray.PollUpload()) --uploadsLeft;
            }
        }

        draw.ready = entry.quadtree.IsBuilt() && entry.heightTex.ActiveTexture() != nullptr;
        if (draw.mutableTerrain)
            UpdateEntryComponentStats(*draw.mutableTerrain, entry);

        if (staging && draw.terrain->buildState_ != "ready")
        {
            ++building;
            if (draw.terrain->buildState_ == "failed")
            {
                for (const auto* detail : {&entry.heightTex.LastError(), &entry.splatTex.LastError(),
                         &entry.macroTex.LastError(), &entry.albedoArray.LastError(), &entry.normalArray.LastError(),
                         &entry.ormArray.LastError(), &entry.heightArray.LastError()})
                {
                    if (detail->empty()) continue;
                    error = draw.node->Path() + ": " + *detail;
                    return false;
                }
                error = draw.node->Path() + ": terrain preparation failed.";
                return false;
            }
        }

        if (entry.cpuField && entry.cpuField->IsValid())
        {
            const Vector2f lo = entry.cpuField->WorldMinXY();
            const Vector2f hi = entry.cpuField->WorldMaxXY();
            draw.worldBounds = AABB(
                Vector3f(lo.x, lo.y, entry.cpuField->actualMinZ),
                Vector3f(hi.x, hi.y, entry.cpuField->actualMaxZ));
        }

        lastStats_.vramBytes += draw.mutableTerrain ? draw.mutableTerrain->estimatedVramBytes_ : 0;
        lastStats_.uncompressedEquivalentBytes += draw.mutableTerrain ? draw.mutableTerrain->uncompressedEquivalentBytes_ : 0;
        if (draw.mutableTerrain)
        {
            lastStats_.buildState = draw.mutableTerrain->buildState_;
            lastStats_.buildProgress = draw.mutableTerrain->buildProgress_;
        }
    }

    EvictUnusedEntries();
    return true;
}

bool TerrainRenderer::FlushAll(std::string& error)
{
    error.clear();
    for (auto& [_, entry] : entries_)
    {
        // Entries for hidden or deleted nodes may remain cached for a few frames.
        if (entry->lastUseFrame == frameCounter_ && !WaitForBuild(*entry, error))
            return false;
    }
    return true;
}

bool TerrainRenderer::PrepareEdit(TerrainComponent& candidate, const Vector3f& worldPos,
    std::shared_ptr<const TerrainCpuField>& field,
    std::function<void(NodeId, TerrainComponent&)>& commit, std::string& error)
{
    commit = {};
    field.reset();
    if (!initialized_)
    {
        error = "Terrain renderer is not initialized.";
        return false;
    }
    auto staged = std::make_shared<TerrainGpuEntry>();
    if (!ParseTerrainRecipe(candidate, worldPos, staged->recipe, error))
        return false;
    staged->requestedRevision = candidate.terrainRevision_;
    KickHeightBuild(*staged);
    if (!WaitForBuild(*staged, error))
        return false;
    UpdateEntryComponentStats(candidate, *staged);
    field = staged->cpuField;
    // The request owns the staged resources until commit. Any early return
    // (including failed node creation or physics rollback) releases them.
    commit = [this, staged = std::move(staged)](NodeId id, TerrainComponent& component) {
        staged->lastUseFrame = frameCounter_;
        component.terrainDirty_ = false;
        entries_[id] = staged;
    };
    return true;
}

std::shared_ptr<const TerrainCpuField> TerrainRenderer::GetCpuField(NodeId nodeId) const
{
    const auto it = entries_.find(nodeId);
    if (it != entries_.end() && !it->second->pendingCpuField)
        return it->second->cpuField;
    return {};
}

std::shared_ptr<const TerrainCpuField> TerrainRenderer::GetCpuField(const SceneNode& node) const
{
    const auto* terrain = node.GetComponent<TerrainComponent>();
    if (!terrain || terrain->terrainDirty_)
        return {};
    const auto it = entries_.find(node.Id());
    if (it == entries_.end() || it->second->heightUploadedRevision != terrain->terrainRevision_)
        return {};
    const auto& field = it->second->cpuField;
    if (!field || !MatchesWorldOrigin(*field, node.WorldPosition()))
        return {};
    return field;
}

// ============================================================================
// Rendering Passes (Forward HDR, Directional Shadow, Vulkan RTAO G-Buffer)
// ============================================================================

bool TerrainRenderer::DrawDepth(const ExtractedRenderScene& extracted, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("TerrainRenderer::DrawDepth", ProfileCategory::Render);
    error.clear();
    if (!initialized_ || !shadow_.program || extracted.terrains.empty() || !extracted.hasCamera)
        return true;

    shadow_.view.Set(shadow_.shadowViewProj, extracted.camera.viewProj);
    static constexpr SamplerDesc kClampSampler{TextureFilter::Linear, TextureAddress::Clamp};
    if (shadow_.clampSampler) shadow_.material.SetSampler(shadow_.clampSampler, &kClampSampler);

    for (const auto& draw : extracted.terrains)
    {
        if (draw.terrain && draw.terrain->wireframe_)
            continue;
        const auto it = entries_.find(draw.nodeId);
        if (it == entries_.end() || !it->second->quadtree.IsBuilt() || !it->second->cpuField)
            continue;
        auto& entry = *it->second;
        PatchMesh* patch = GetOrCreatePatchMesh(entry.recipe.patchGridSize);
        if (!patch || !patch->geometry)
            continue;

        entry.quadtree.SelectPatches(extracted.camera.viewProj, extracted.camera.eye,
            entry.recipe.lodDistanceScale, entry.recipe.lodMorphStart, 0u, entry.visiblePatches);
        if (entry.visiblePatches.empty() ||
            !EnsurePatchInstanceBuffer(entry.patchInstanceBuffer, entry.patchBufferCapacity, entry.visiblePatches))
            continue;
        entry.depthPreparedFrame = frameCounter_;

        const TerrainCpuField& field = *entry.cpuField;
        const Vector2f worldMin = field.WorldMinXY();
        shadow_.object.Set(shadow_.minXYSizeXY, Vector4f(worldMin.x, worldMin.y, field.worldSizeXY.x, field.worldSizeXY.y));
        shadow_.object.Set(shadow_.heightParams, Vector4f(field.worldOriginZ + field.minHeight,
            field.maxHeight - field.minHeight, static_cast<float>(patch->gridSize),
            static_cast<float>(entry.quadtree.MaxLodLevel())));
        shadow_.object.Set(shadow_.texelParams, Vector4f(static_cast<float>(field.resolution),
            1.0f / static_cast<float>(field.resolution), field.CellSizeX(), field.CellSizeY()));
        // Match DrawOpaque morphing identically (w = 1.0f) so Early-Z LessEqual passes bit-for-bit.
        shadow_.object.Set(shadow_.morphCamera, Vector4f(extracted.camera.eye.x, extracted.camera.eye.y, extracted.camera.eye.z, 1.0f));
        shadow_.material.SetTexture(shadow_.heightmapTex, entry.heightTex.ActiveTexture());

        RenderOperator op(patch->geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0,
            static_cast<int32>(patch->indexCount), &vertexFactory_);
        op.InstanceBuffer = entry.patchInstanceBuffer.get();
        op.InstanceCount = static_cast<uint32>(entry.visiblePatches.size());
        op.FirstInstance = 0;
        op.debugName = "TerrainDepthPrepass";

        if (!shadow_.program->Draw(op, shadow_.view, shadow_.material, shadow_.object))
        {
            error = "Terrain depth prepass draw failed.";
            return false;
        }
    }
    return true;
}

bool TerrainRenderer::DrawOpaque(const ExtractedRenderScene& extracted,
    const StudioEnvironment& environment,
    const DirectionalShadowFrame* shadowFrame,
    const FogSettings* fog,
    const RtaoFrame* rtaoFrame,
    const RtShadowFrame* rtShadowFrame,
    RenderVisualizationMode vizMode,
    std::string& error,
    bool depthPrepassed)
{
    GA_PROFILE_SCOPE_CAT("TerrainRenderer::DrawOpaque", ProfileCategory::Render);
    error.clear();
    if (!initialized_ || !forward_.program || extracted.terrains.empty() || !extracted.hasCamera)
        return true;

    auto& pass = compact_ && extracted.lighting.UseCompactPass() ? *compact_ : forward_;
    if (!environment.BindLighting(*pass.program, pass.view, pass.material, error))
        return false;

    const AnalyticLight sun = extracted.primaryLight;
    if (pass.viewProj) pass.view.Set(pass.viewProj, extracted.camera.viewProj);
    if (pass.lightDir) pass.view.Set(pass.lightDir, sun.directionToLight);
    if (pass.lightIntensity) pass.view.Set(pass.lightIntensity, sun.intensity);
    if (pass.lightColor) pass.view.Set(pass.lightColor, sun.color);
    if (pass.camPos) pass.view.Set(pass.camPos, extracted.camera.eye);
    if (!extracted.lighting.Bind(*pass.program, pass.view, pass.material, extracted.lightRig))
    {
        error = "Failed to bind analytic and clustered lighting.";
        return false;
    }
    if (shadowFrame) pass.shadow.Apply(pass.view, pass.material, *shadowFrame);
    else pass.shadow.Apply(pass.view, pass.material, DirectionalShadowFrame{});
    if (fog) pass.fog.Apply(pass.view, *fog);
    else pass.fog.Apply(pass.view, FogSettings{});
    if (rtaoFrame) pass.rtao.Apply(pass.view, pass.material, *rtaoFrame);
    else pass.rtao.Apply(pass.view, pass.material, RtaoFrame{});
    if (rtShadowFrame) pass.rtShadow.Apply(pass.view, pass.material, *rtShadowFrame);
    else pass.rtShadow.Apply(pass.view, pass.material, RtShadowFrame{});
    pass.viz.Apply(pass.view, vizMode);

    static constexpr SamplerDesc kClampSampler{TextureFilter::Linear, TextureAddress::Clamp};
    static constexpr SamplerDesc kWrapSampler{TextureFilter::Linear, TextureAddress::Wrap};
    if (pass.clampSampler) pass.material.SetSampler(pass.clampSampler, &kClampSampler);
    if (pass.wrapSampler) pass.material.SetSampler(pass.wrapSampler, &kWrapSampler);

    lastStats_.visiblePatches = 0;
    lastStats_.renderedTriangles = 0;

    for (const auto& draw : extracted.terrains)
    {
        const auto it = entries_.find(draw.nodeId);
        if (it == entries_.end() || !it->second->quadtree.IsBuilt() || !it->second->cpuField)
            continue;
        auto& entry = *it->second;
        PatchMesh* patch = GetOrCreatePatchMesh(entry.recipe.patchGridSize);
        if (!patch || !patch->geometry)
            continue;

        if (entry.depthPreparedFrame != frameCounter_ || entry.visiblePatches.empty() || !entry.patchInstanceBuffer)
        {
            entry.quadtree.SelectPatches(extracted.camera.viewProj, extracted.camera.eye,
                entry.recipe.lodDistanceScale, entry.recipe.lodMorphStart, 0u, entry.visiblePatches);
            if (entry.visiblePatches.empty() ||
                !EnsurePatchInstanceBuffer(entry.patchInstanceBuffer, entry.patchBufferCapacity, entry.visiblePatches))
                continue;
        }

        const TerrainCpuField& field = *entry.cpuField;
        const Vector2f worldMin = field.WorldMinXY();
        const float heightSpan = field.maxHeight - field.minHeight;
        pass.object.Set(pass.minXYSizeXY, Vector4f(worldMin.x, worldMin.y, field.worldSizeXY.x, field.worldSizeXY.y));
        pass.object.Set(pass.heightParams, Vector4f(field.worldOriginZ + field.minHeight, heightSpan,
            static_cast<float>(patch->gridSize), static_cast<float>(entry.quadtree.MaxLodLevel())));
        pass.object.Set(pass.texelParams, Vector4f(static_cast<float>(field.resolution),
            1.0f / static_cast<float>(field.resolution), field.CellSizeX(), field.CellSizeY()));
        pass.object.Set(pass.morphCamera, Vector4f(extracted.camera.eye.x, extracted.camera.eye.y, extracted.camera.eye.z, 1.0f));

        const auto& L = entry.recipe.layers;
        if (pass.layerTileScales)
            pass.material.Set(pass.layerTileScales, Vector4f(
                1.0f / L[0].tileSizeM, 1.0f / L[1].tileSizeM, 1.0f / L[2].tileSizeM, 1.0f / L[3].tileSizeM));
        if (pass.layerHeightContrasts)
            pass.material.Set(pass.layerHeightContrasts, Vector4f(
                L[0].heightContrast, L[1].heightContrast, L[2].heightContrast, L[3].heightContrast));
        if (pass.layerTriplanarMask)
            pass.material.Set(pass.layerTriplanarMask, Vector4f(
                L[0].triplanar ? 1.0f : 0.0f, L[1].triplanar ? 1.0f : 0.0f,
                L[2].triplanar ? 1.0f : 0.0f, L[3].triplanar ? 1.0f : 0.0f));
        const float minSlopeDeg = draw.terrain ? draw.terrain->triplanarSlopeMinDeg_ : 30.0f;
        const float maxSlopeDeg = draw.terrain ? (std::max)(minSlopeDeg + 1.0f, draw.terrain->triplanarSlopeMaxDeg_) : 50.0f;
        if (pass.triplanarSlopeParams)
            pass.material.Set(pass.triplanarSlopeParams, Vector4f(
                std::cos(minSlopeDeg * kDegToRad),
                std::cos(maxSlopeDeg * kDegToRad),
                (draw.terrain && !draw.terrain->receiveShadow_) ? 1.0f : 0.0f,
                entry.recipe.macro.tintStrength));
        if (pass.macroParams)
            pass.material.Set(pass.macroParams, Vector4f(
                1.0f / entry.recipe.macro.nearScaleM,
                1.0f / entry.recipe.macro.farScaleM,
                entry.recipe.macro.roughnessStrength,
                0.35f));

        pass.material.SetTexture(pass.heightmapTex, entry.heightTex.ActiveTexture());
        pass.material.SetTexture(pass.splatmapTex, entry.splatTex.ActiveTexture());
        pass.material.SetTexture(pass.albedoArrayTex, entry.albedoArray.ActiveTexture());
        pass.material.SetTexture(pass.normalArrayTex, entry.normalArray.ActiveTexture());
        pass.material.SetTexture(pass.ormArrayTex, entry.ormArray.ActiveTexture());
        pass.material.SetTexture(pass.heightArrayTex, entry.heightArray.ActiveTexture());
        pass.material.SetTexture(pass.macroTex, entry.macroTex.ActiveTexture());

        const bool wire = draw.terrain && draw.terrain->wireframe_;
        GRenderDevice->SetRasterizerState(RasterizerDesc{true, CullMode::Back, wire ? FillMode::WireFrame : FillMode::Solid});
        const bool reuseEarlyZ = depthPrepassed && !wire && entry.depthPreparedFrame == frameCounter_;
        if (reuseEarlyZ)
            GRenderDevice->SetDepthStencilState(DepthStencilDesc{true, false, CompareFunc::LessEqual});

        RenderOperator op(patch->geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0,
            static_cast<int32>(patch->indexCount), &vertexFactory_);
        op.InstanceBuffer = entry.patchInstanceBuffer.get();
        op.InstanceCount = static_cast<uint32>(entry.visiblePatches.size());
        op.FirstInstance = 0;
        op.debugName = "TerrainCDLOD";

        if (!pass.program->Draw(op, pass.view, pass.material, pass.object))
        {
            if (reuseEarlyZ)
                GRenderDevice->SetDepthStencilState(DepthStencilDesc{true, true, CompareFunc::Less});
            error = "Terrain CDLOD forward draw failed.";
            return false;
        }
        if (reuseEarlyZ)
            GRenderDevice->SetDepthStencilState(DepthStencilDesc{true, true, CompareFunc::Less});

        const uint32 patchCount = static_cast<uint32>(entry.visiblePatches.size());
        const uint64 tris = static_cast<uint64>(patchCount) * (patch->indexCount / 3u);
        draw.submittedDraws = 1;
        draw.visiblePatches = patchCount;
        draw.renderedTriangles = tris;
        if (draw.mutableTerrain)
        {
            draw.mutableTerrain->visiblePatches_ = patchCount;
            draw.mutableTerrain->renderedTriangles_ = tris;
        }
        lastStats_.visiblePatches += patchCount;
        lastStats_.renderedTriangles += tris;
    }

    GRenderDevice->SetRasterizerState(RasterizerDesc{true, CullMode::Back, FillMode::Solid});
    return true;
}

bool TerrainRenderer::DrawShadow(const ExtractedRenderScene& extracted,
    const Matrix4f& lightWorldToClip,
    std::string& error, unsigned cascade, float worldTexel)
{
    GA_PROFILE_SCOPE_CAT("TerrainRenderer::DrawShadow", ProfileCategory::Shadow);
    error.clear();
    if (!initialized_ || !shadow_.program || extracted.terrains.empty())
        return true;

    shadow_.view.Set(shadow_.shadowViewProj, lightWorldToClip);
    static constexpr SamplerDesc kClampSampler{TextureFilter::Linear, TextureAddress::Clamp};
    if (shadow_.clampSampler) shadow_.material.SetSampler(shadow_.clampSampler, &kClampSampler);

    for (const auto& draw : extracted.terrains)
    {
        if (!draw.terrain || !draw.terrain->castShadow_)
            continue;
        const auto it = entries_.find(draw.nodeId);
        if (it == entries_.end() || !it->second->quadtree.IsBuilt() || !it->second->cpuField)
            continue;
        auto& entry = *it->second;
        PatchMesh* patch = GetOrCreatePatchMesh(entry.recipe.patchGridSize);
        if (!patch || !patch->geometry)
            continue;

        // Cull against the light so off-screen terrain still casts. LOD and
        // morph must follow the receiver's camera, or a finer caster can sit
        // above the visible surface and shadow it along triangle edges.
        const auto& eye = extracted.camera.eye;
        if (extracted.hasCamera)
        {
            entry.quadtree.SelectPatches(lightWorldToClip, eye, entry.recipe.lodDistanceScale,
                entry.recipe.lodMorphStart, 0u, entry.shadowPatches);
        }
        else
        {
            uint32 shadowLod = (std::min)(1u, entry.quadtree.MaxLodLevel());
            if (worldTexel > 0)
            {
                float step = (std::max)(entry.cpuField->CellSizeX(), entry.cpuField->CellSizeY());
                shadowLod = 0;
                while (step > 0 && step * 2 <= worldTexel && shadowLod < entry.quadtree.MaxLodLevel())
                {
                    ++shadowLod;
                    step *= 2;
                }
            }
            entry.quadtree.SelectShadowPatches(lightWorldToClip, shadowLod, entry.shadowPatches);
        }
        if (entry.shadowPatches.empty()) continue;
        if (cascade >= entry.shadowPatchInstanceBuffer.size() ||
            !EnsurePatchInstanceBuffer(entry.shadowPatchInstanceBuffer[cascade],
                entry.shadowPatchBufferCapacity[cascade], entry.shadowPatches))
        {
            error = "Cannot update terrain shadow patch buffer.";
            return false;
        }

        const TerrainCpuField& field = *entry.cpuField;
        const Vector2f worldMin = field.WorldMinXY();
        shadow_.object.Set(shadow_.minXYSizeXY, Vector4f(worldMin.x, worldMin.y, field.worldSizeXY.x, field.worldSizeXY.y));
        shadow_.object.Set(shadow_.heightParams, Vector4f(field.worldOriginZ + field.minHeight,
            field.maxHeight - field.minHeight, static_cast<float>(patch->gridSize),
            static_cast<float>(entry.quadtree.MaxLodLevel())));
        shadow_.object.Set(shadow_.texelParams, Vector4f(static_cast<float>(field.resolution),
            1.0f / static_cast<float>(field.resolution), field.CellSizeX(), field.CellSizeY()));
        shadow_.object.Set(shadow_.morphCamera, extracted.hasCamera
            ? Vector4f(eye.x, eye.y, eye.z, 1.0f) : Vector4f(0.0f, 0.0f, 0.0f, 0.0f));
        shadow_.material.SetTexture(shadow_.heightmapTex, entry.heightTex.ActiveTexture());

        RenderOperator op(patch->geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0,
            static_cast<int32>(patch->indexCount), &vertexFactory_);
        op.InstanceBuffer = entry.shadowPatchInstanceBuffer[cascade].get();
        op.InstanceCount = static_cast<uint32>(entry.shadowPatches.size());
        op.FirstInstance = 0;
        op.debugName = "TerrainShadowCaster";

        if (!shadow_.program->Draw(op, shadow_.view, shadow_.material, shadow_.object))
        {
            error = "Terrain shadow caster draw failed.";
            return false;
        }
        draw.shadowCaster = true;
    }
    return true;
}

bool TerrainRenderer::DrawGBuffer(const ExtractedRenderScene& extracted, std::string& error)
{
    error.clear();
    if (!initialized_ || !gbuffer_.program || extracted.terrains.empty() || !extracted.hasCamera)
        return true;

    gbuffer_.view.Set(gbuffer_.viewProj, extracted.camera.viewProj);
    static constexpr SamplerDesc kClampSampler{TextureFilter::Linear, TextureAddress::Clamp};
    if (gbuffer_.clampSampler) gbuffer_.material.SetSampler(gbuffer_.clampSampler, &kClampSampler);

    for (const auto& draw : extracted.terrains)
    {
        const auto it = entries_.find(draw.nodeId);
        if (it == entries_.end() || !it->second->quadtree.IsBuilt() || !it->second->cpuField)
            continue;
        auto& entry = *it->second;
        PatchMesh* patch = GetOrCreatePatchMesh(entry.recipe.patchGridSize);
        if (!patch || !patch->geometry)
            continue;

        if (entry.depthPreparedFrame != frameCounter_ || entry.visiblePatches.empty() || !entry.patchInstanceBuffer)
        {
            entry.quadtree.SelectPatches(extracted.camera.viewProj, extracted.camera.eye,
                entry.recipe.lodDistanceScale, entry.recipe.lodMorphStart, 0u, entry.visiblePatches);
            if (entry.visiblePatches.empty() ||
                !EnsurePatchInstanceBuffer(entry.patchInstanceBuffer, entry.patchBufferCapacity, entry.visiblePatches))
                continue;
        }

        const TerrainCpuField& field = *entry.cpuField;
        const Vector2f worldMin = field.WorldMinXY();
        gbuffer_.object.Set(gbuffer_.minXYSizeXY, Vector4f(worldMin.x, worldMin.y, field.worldSizeXY.x, field.worldSizeXY.y));
        gbuffer_.object.Set(gbuffer_.heightParams, Vector4f(field.worldOriginZ + field.minHeight,
            field.maxHeight - field.minHeight, static_cast<float>(patch->gridSize),
            static_cast<float>(entry.quadtree.MaxLodLevel())));
        gbuffer_.object.Set(gbuffer_.texelParams, Vector4f(static_cast<float>(field.resolution),
            1.0f / static_cast<float>(field.resolution), field.CellSizeX(), field.CellSizeY()));
        gbuffer_.object.Set(gbuffer_.morphCamera, Vector4f(extracted.camera.eye.x, extracted.camera.eye.y, extracted.camera.eye.z, 1.0f));
        gbuffer_.material.SetTexture(gbuffer_.heightmapTex, entry.heightTex.ActiveTexture());

        RenderOperator op(patch->geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0,
            static_cast<int32>(patch->indexCount), &vertexFactory_);
        op.InstanceBuffer = entry.patchInstanceBuffer.get();
        op.InstanceCount = static_cast<uint32>(entry.visiblePatches.size());
        op.FirstInstance = 0;
        op.debugName = "TerrainRtaoGBuffer";

        if (!gbuffer_.program->Draw(op, gbuffer_.view, gbuffer_.material, gbuffer_.object))
        {
            error = "Terrain RTAO GBuffer draw failed.";
            return false;
        }
    }
    return true;
}

} // namespace Aurora
