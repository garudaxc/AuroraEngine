#include "Core/stdheader.h"
#include "Core/CmdSystem.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/Visibility/GpuDrivenScene.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace Aurora
{
namespace
{

bool ValidateReadbackMode(const std::string& mode)
{
    return mode == "auto" || mode == "sync" || mode == "async";
}

struct GpuDrivenCVars
{
    CVar<bool> enabled{"r.GpuDriven.Enabled", true, CVarFlags::Engine,
        "Enable GPU-driven culling and indirect instanced drawing."};
    CVar<bool> hiZEnabled{"r.GpuDriven.HiZEnabled", true, CVarFlags::Engine,
        "Enable same-frame conservative Hi-Z occlusion culling in GPU-driven pipeline."};
    CVar<bool> freezeCulling{"r.GpuDriven.FreezeCulling", false, CVarFlags::Engine,
        "Freeze GPU culling frustum and Hi-Z results to inspect culled regions from another angle."};
    CVar<float> lodBias{"r.GpuDriven.LodBias", 1.0f, CVarFlags::Engine, {0.05f, 16.0f},
        "Global multiplier applied to projected screen-size during GPU LOD selection."};
    CVar<bool> occluderInstances{"r.GpuDriven.OccluderInstances", true, CVarFlags::Engine,
        "Render large occluder instance clusters in the Depth Pre-pass before Hi-Z pyramid generation."};
    CVar<float> occluderMinRadius{"r.GpuDriven.OccluderMinRadius", 2.5f, CVarFlags::Engine, {0.1f, 500.0f},
        "Minimum world bounding sphere radius (meters) for automatic Depth Pre-pass occluders."};
    CVar<std::string> readbackMode{"r.GpuDriven.ReadbackMode", "auto", CVarFlags::Engine, ValidateReadbackMode,
        "GPU cull statistics readback mode: auto (ring async interactively, sync in headless/refresh), sync, or async."};
    CVar<int> maxTotalInstances{"r.GpuDriven.MaxTotalInstances", 1000000, CVarFlags::Engine, {1024, 2000000},
        "Global maximum instance budget handled by GpuDrivenScene."};
};

GpuDrivenCVars& GetGpuDrivenCVars()
{
    static GpuDrivenCVars vars;
    return vars;
}

std::atomic<bool> gExactReadbackRequested{false};

std::uint64_t HashCombine(std::uint64_t h, std::uint64_t v) noexcept
{
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h;
}

std::uint64_t HashBytes(std::uint64_t h, const void* data, std::size_t size) noexcept
{
    const auto* p = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i)
    {
        h ^= static_cast<std::uint64_t>(p[i]);
        h *= 1099511628211ull;
    }
    return h;
}

std::uint32_t ExpandBits10(std::uint32_t v) noexcept
{
    v = (v & 0x000003FFu);
    v = (v | (v << 16)) & 0x030000FFu;
    v = (v | (v << 8)) & 0x0300F00Fu;
    v = (v | (v << 4)) & 0x030C30C3u;
    v = (v | (v << 2)) & 0x09249249u;
    return v;
}

std::uint32_t DivRoundUp(std::uint32_t v, std::uint32_t g) noexcept
{
    return (v + g - 1u) / g;
}

std::uint64_t HashMaterialOverride(const GpuDrivenMaterialOverride& m) noexcept
{
    std::uint64_t h = 14695981039346656037ull;
    h = HashCombine(h, m.overrideMaterial ? 1ull : 0ull);
    h = HashCombine(h, m.receiveShadow ? 1ull : 0ull);
    h = HashCombine(h, m.lightMask);
    if (m.overrideMaterial)
    {
        h = HashBytes(h, &m.baseColor, sizeof(m.baseColor));
        h = HashBytes(h, &m.metallic, sizeof(m.metallic));
        h = HashBytes(h, &m.roughness, sizeof(m.roughness));
        h = HashBytes(h, &m.emissive, sizeof(m.emissive));
    }
    return h;
}

struct BatchKey
{
    std::string meshKey;
    std::uint64_t materialHash = 0u;
    std::uint64_t lodHash = 0u;
    bool receiveShadow = true;
    bool castShadow = true;
    bool hasAlphaMask = false;

    bool operator==(const BatchKey& o) const
    {
        return meshKey == o.meshKey &&
               materialHash == o.materialHash &&
               lodHash == o.lodHash &&
               receiveShadow == o.receiveShadow &&
               castShadow == o.castShadow &&
               hasAlphaMask == o.hasAlphaMask;
    }
};

struct BatchKeyHasher
{
    std::size_t operator()(const BatchKey& k) const noexcept
    {
        std::uint64_t h = std::hash<std::string>{}(k.meshKey);
        h = HashCombine(h, k.materialHash);
        h = HashCombine(h, k.lodHash);
        h = HashCombine(h, (k.receiveShadow ? 1ull : 0ull) |
                           (k.castShadow ? 2ull : 0ull) |
                           (k.hasAlphaMask ? 4ull : 0ull));
        return static_cast<std::size_t>(h);
    }
};

struct ResolvedLodConfig
{
    int forcedLod = -1;
    float lodBias = 1.0f;
    float cullDistanceM = 0.0f;
    float minScreenSize = 0.004f;
    float thresholds[4]{1.0f, 0.25f, 0.10f, 0.03f};
    OccluderRole occluderRole = OccluderRole::Auto;
};

ResolvedLodConfig ResolveNodeLodConfig(const GpuDrivenNodeInput& input)
{
    ResolvedLodConfig cfg{};
    std::vector<float> meshDefaults;
    meshDefaults.reserve(input.mesh.lods.size());
    for (const auto& l : input.mesh.lods)
        meshDefaults.push_back(l.screenSizeThreshold);

    cfg.forcedLod = ResolveEffectiveForcedLod(input.lodGroup, input.model ? input.model->forcedLod_ : -1);
    if (input.lodGroup && input.lodGroup->IsEnabled())
    {
        cfg.lodBias = input.lodGroup->lodBias_;
        cfg.cullDistanceM = input.lodGroup->cullDistanceM_;
        cfg.minScreenSize = input.lodGroup->minScreenSize_;
        cfg.occluderRole = input.lodGroup->occluderRole_;
        input.lodGroup->ResolveThresholds(meshDefaults, cfg.thresholds);
    }
    else
    {
        static constexpr float kFallback[4] = {1.0f, 0.25f, 0.10f, 0.03f};
        for (int i = 0; i < 4; ++i)
        {
            if (static_cast<std::size_t>(i) < meshDefaults.size() && meshDefaults[static_cast<std::size_t>(i)] > 0.0f)
                cfg.thresholds[i] = meshDefaults[static_cast<std::size_t>(i)];
            else
                cfg.thresholds[i] = kFallback[i];
        }
        for (int i = 1; i < 4; ++i)
            cfg.thresholds[i] = (std::min)(cfg.thresholds[i], cfg.thresholds[i - 1]);
        // Default: no aggressive min-screen-size cull unless LODGroup explicitly configures it.
        cfg.minScreenSize = 0.0f;
    }
    return cfg;
}

std::uint64_t HashLodConfig(const ResolvedLodConfig& cfg) noexcept
{
    std::uint64_t h = 14695981039346656037ull;
    h = HashBytes(h, &cfg.forcedLod, sizeof(cfg.forcedLod));
    h = HashBytes(h, &cfg.lodBias, sizeof(cfg.lodBias));
    h = HashBytes(h, &cfg.cullDistanceM, sizeof(cfg.cullDistanceM));
    h = HashBytes(h, &cfg.minScreenSize, sizeof(cfg.minScreenSize));
    h = HashBytes(h, cfg.thresholds, sizeof(cfg.thresholds));
    const auto role = static_cast<std::uint8_t>(cfg.occluderRole);
    h = HashCombine(h, role);
    return h;
}

GpuInstanceData PackWorldMatrixInstance(const Matrix4f& m, const float color[4])
{
    GpuInstanceData out{};
    out.row0[0] = m._11; out.row0[1] = m._21; out.row0[2] = m._31; out.row0[3] = m._41;
    out.row1[0] = m._12; out.row1[1] = m._22; out.row1[2] = m._32; out.row1[3] = m._42;
    out.row2[0] = m._13; out.row2[1] = m._23; out.row2[2] = m._33; out.row2[3] = m._43;
    out.color[0] = color[0];
    out.color[1] = color[1];
    out.color[2] = color[2];
    out.color[3] = color[3];
    return out;
}

Matrix4f UnpackInstanceMatrix(const GpuInstanceData& d)
{
    // Reverse of PackGpuInstanceData: row0/1/2 store columns 0/1/2 of the row-vector affine matrix.
    return Matrix4f(
        d.row0[0], d.row1[0], d.row2[0], 0.0f,
        d.row0[1], d.row1[1], d.row2[1], 0.0f,
        d.row0[2], d.row1[2], d.row2[2], 0.0f,
        d.row0[3], d.row1[3], d.row2[3], 1.0f);
}

} // namespace

void RegisterGpuDrivenCVars()
{
    GetGpuDrivenCVars();
}

GpuDrivenSettings GetGpuDrivenSettings()
{
    const auto& v = GetGpuDrivenCVars();
    GpuDrivenSettings s{};
    s.enabled = v.enabled.Get();
    s.hiZEnabled = v.hiZEnabled.Get();
    s.freezeCulling = v.freezeCulling.Get();
    s.lodBias = v.lodBias.Get();
    s.occluderInstances = v.occluderInstances.Get();
    s.occluderMinRadius = v.occluderMinRadius.Get();
    s.readbackMode = v.readbackMode.Get();
    s.maxTotalInstances = static_cast<std::uint32_t>((std::max)(1024, v.maxTotalInstances.Get()));
    return s;
}

std::uint32_t GpuDrivenScene::ComputeMortonCode30(float nx, float ny, float nz)
{
    const float cx = std::clamp(nx, 0.0f, 1.0f);
    const float cy = std::clamp(ny, 0.0f, 1.0f);
    const float cz = std::clamp(nz, 0.0f, 1.0f);
    const std::uint32_t ix = (std::min)(1023u, static_cast<std::uint32_t>(cx * 1023.0f));
    const std::uint32_t iy = (std::min)(1023u, static_cast<std::uint32_t>(cy * 1023.0f));
    const std::uint32_t iz = (std::min)(1023u, static_cast<std::uint32_t>(cz * 1023.0f));
    return ExpandBits10(ix) | (ExpandBits10(iy) << 1u) | (ExpandBits10(iz) << 2u);
}

GpuSceneInstance GpuDrivenScene::TransformInstanceToWorld(const GpuInstanceData& localData,
    const Matrix4f& nodeWorld,
    const Vector4f& localSphere)
{
    const Matrix4f instLocal = UnpackInstanceMatrix(localData);
    Matrix4f combined;
    MatrixMultiply(combined, instLocal, nodeWorld);

    GpuSceneInstance out{};
    out.xformAndColor = PackWorldMatrixInstance(combined, localData.color);

    const Vector3f localCenter(localSphere.x, localSphere.y, localSphere.z);
    const Vector3f worldCenter = localCenter * combined;

    const float sx = std::sqrt(combined._11 * combined._11 + combined._12 * combined._12 + combined._13 * combined._13);
    const float sy = std::sqrt(combined._21 * combined._21 + combined._22 * combined._22 + combined._23 * combined._23);
    const float sz = std::sqrt(combined._31 * combined._31 + combined._32 * combined._32 + combined._33 * combined._33);
    const float maxScale = (std::max)({sx, sy, sz, 1e-4f});
    const float worldRadius = (std::max)(localSphere.w * maxScale, 0.01f);

    out.worldSphere[0] = worldCenter.x;
    out.worldSphere[1] = worldCenter.y;
    out.worldSphere[2] = worldCenter.z;
    out.worldSphere[3] = worldRadius;
    return out;
}

void GpuDrivenScene::SortAndClusterInstances(std::vector<GpuSceneInstance>& instances,
    std::uint32_t firstInstanceOffset,
    std::uint32_t batchIndex,
    std::uint32_t clusterFlags,
    std::vector<GpuInstanceCluster>& outClusters)
{
    const std::size_t count = instances.size();
    if (count == 0u)
        return;

    // 30-bit Morton sorting brings spatially adjacent instances into the same 64-wide GPU workgroup.
    if (count > kClusterSize)
    {
        Vector3f bMin(instances[0].worldSphere[0], instances[0].worldSphere[1], instances[0].worldSphere[2]);
        Vector3f bMax = bMin;
        for (std::size_t i = 1u; i < count; ++i)
        {
            const float* s = instances[i].worldSphere;
            bMin.x = (std::min)(bMin.x, s[0]);
            bMin.y = (std::min)(bMin.y, s[1]);
            bMin.z = (std::min)(bMin.z, s[2]);
            bMax.x = (std::max)(bMax.x, s[0]);
            bMax.y = (std::max)(bMax.y, s[1]);
            bMax.z = (std::max)(bMax.z, s[2]);
        }
        // Use isotropic max-axis scaling so flat outdoor terrains preserve high XY spatial coherence.
        const float maxExtent = (std::max)({bMax.x - bMin.x, bMax.y - bMin.y, bMax.z - bMin.z});
        const float invExtent = maxExtent > 1e-5f ? (1.0f / maxExtent) : 0.0f;

        struct MortonKey
        {
            std::uint32_t code;
            std::uint32_t index;
        };
        std::vector<MortonKey> keys(count);
        for (std::size_t i = 0u; i < count; ++i)
        {
            const float* s = instances[i].worldSphere;
            keys[i].code = ComputeMortonCode30(
                (s[0] - bMin.x) * invExtent,
                (s[1] - bMin.y) * invExtent,
                (s[2] - bMin.z) * invExtent);
            keys[i].index = static_cast<std::uint32_t>(i);
        }
        std::sort(keys.begin(), keys.end(), [](const MortonKey& a, const MortonKey& b) {
            return a.code < b.code;
        });

        std::vector<GpuSceneInstance> sorted(count);
        for (std::size_t i = 0u; i < count; ++i)
            sorted[i] = instances[keys[i].index];
        instances.swap(sorted);
    }

    for (std::size_t base = 0u; base < count; base += kClusterSize)
    {
        const std::size_t n = (std::min<std::size_t>)(kClusterSize, count - base);
        Vector3f cMin(instances[base].worldSphere[0], instances[base].worldSphere[1], instances[base].worldSphere[2]);
        Vector3f cMax = cMin;
        for (std::size_t i = 1u; i < n; ++i)
        {
            const float* s = instances[base + i].worldSphere;
            cMin.x = (std::min)(cMin.x, s[0]);
            cMin.y = (std::min)(cMin.y, s[1]);
            cMin.z = (std::min)(cMin.z, s[2]);
            cMax.x = (std::max)(cMax.x, s[0]);
            cMax.y = (std::max)(cMax.y, s[1]);
            cMax.z = (std::max)(cMax.z, s[2]);
        }
        const Vector3f center = (cMin + cMax) * 0.5f;
        float radius = 0.01f;
        for (std::size_t i = 0u; i < n; ++i)
        {
            const float* s = instances[base + i].worldSphere;
            const Vector3f d(s[0] - center.x, s[1] - center.y, s[2] - center.z);
            radius = (std::max)(radius, d.Length() + s[3]);
        }

        GpuInstanceCluster cluster{};
        cluster.boundSphere[0] = center.x;
        cluster.boundSphere[1] = center.y;
        cluster.boundSphere[2] = center.z;
        cluster.boundSphere[3] = radius;
        cluster.firstInstance = firstInstanceOffset + static_cast<std::uint32_t>(base);
        cluster.instanceCount = static_cast<std::uint32_t>(n);
        cluster.batchIndex = batchIndex;
        cluster.flags = clusterFlags;
        outClusters.push_back(cluster);
    }
}

bool GpuDrivenScene::Initialize(IShaderAssetLibrary& assets, std::string& error)
{
    error.clear();
    Reset();
    if (!GRenderDevice)
    {
        error = "GpuDrivenScene: render device unavailable.";
        return false;
    }
    const RenderDeviceCaps caps = GRenderDevice->GetCapabilities();
    if (!caps.compute || !caps.drawIndirect)
    {
        error = "GpuDrivenScene: render device lacks compute or drawIndirect support.";
        return false;
    }

    clearShaderAsset_ = assets.Load(ClearShaderId, error);
    if (!clearShaderAsset_ || clearShaderAsset_->compute.bytecode.empty())
    {
        if (error.empty())
            error = "GpuDrivenScene: missing compute stage in gpu-cull-clear.";
        return false;
    }
    cullShaderAsset_ = assets.Load(CullShaderId, error);
    if (!cullShaderAsset_ || cullShaderAsset_->compute.bytecode.empty())
    {
        if (error.empty())
            error = "GpuDrivenScene: missing compute stage in gpu-cull.";
        return false;
    }

    clearShader_ = GRenderDevice->CreateShaderStage(
        ShaderStage::Compute, clearShaderAsset_->id,
        clearShaderAsset_->compute.bytecode.data(), clearShaderAsset_->compute.bytecode.size());
    cullShader_ = GRenderDevice->CreateShaderStage(
        ShaderStage::Compute, cullShaderAsset_->id,
        cullShaderAsset_->compute.bytecode.data(), cullShaderAsset_->compute.bytecode.size());
    if (!clearShader_ || !cullShader_)
    {
        error = "GpuDrivenScene: failed to create compute shader stages.";
        Reset();
        return false;
    }

    for (std::size_t i = 0; i < 3; ++i)
    {
        GPUBufferDesc clearDesc{};
        clearDesc.byteSize = sizeof(ClearCbData);
        clearDesc.usage = GPUBufferUsage::Dynamic;
        clearDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
        cbClear_[i] = GRenderDevice->CreateBuffer(clearDesc);

        GPUBufferDesc cullDesc{};
        cullDesc.byteSize = sizeof(CullCbData);
        cullDesc.usage = GPUBufferUsage::Dynamic;
        cullDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
        cbCull_[i] = GRenderDevice->CreateBuffer(cullDesc);
        if (!cbClear_[i] || !cbCull_[i])
        {
            error = "GpuDrivenScene: failed to create compute constant buffers.";
            Reset();
            return false;
        }
    }

    const GpuCullStats zeroStats{};
    for (std::size_t i = 0; i < 2; ++i)
    {
        GPUBufferDesc statsDesc{};
        statsDesc.byteSize = sizeof(GpuCullStats);
        statsDesc.elementStride = 4u;
        statsDesc.usage = GPUBufferUsage::Default;
        statsDesc.bindFlags = GPU_BUFFER_BIND_UNORDERED_ACCESS;
        statsDesc.viewType = GPUBufferViewType::Raw;
        cullStatsBuffers_[i] = GRenderDevice->CreateBuffer(statsDesc, &zeroStats);
        if (!cullStatsBuffers_[i])
        {
            error = "GpuDrivenScene: failed to create cull stats buffer.";
            Reset();
            return false;
        }
    }

    // 1x1 fallback Hi-Z texture (depth = 1.0f) ensures descriptor bindings are always valid when Hi-Z is disabled.
    Texture::Desc fbDesc{};
    fbDesc.nWidth = 1u;
    fbDesc.nHeight = 1u;
    fbDesc.nDepth = 1u;
    fbDesc.nMipLevels = 1u;
    fbDesc.nFormat = Surface::FMT_R32F;
    fallbackHiZTexture_ = GRenderDevice->CreateComputeTexture(fbDesc);
    if (!fallbackHiZTexture_)
    {
        error = "GpuDrivenScene: failed to create fallback Hi-Z texture.";
        Reset();
        return false;
    }

    deviceGeneration_ = GRenderDevice->GetDeviceGeneration();
    initialized_ = true;
    return true;
}

void GpuDrivenScene::Reset()
{
    initialized_ = false;
    deviceGeneration_ = 0u;
    clearShader_.reset();
    cullShader_.reset();
    clearShaderAsset_.reset();
    cullShaderAsset_.reset();
    for (auto& b : cbClear_) b.reset();
    for (auto& b : cbCull_) b.reset();
    for (auto& b : cullStatsBuffers_) b.reset();
    fallbackHiZTexture_.reset();

    sceneInstancesBuffer_.reset();
    clustersBuffer_.reset();
    batchDescsBuffer_.reset();
    frozenShadowArgs_.reset();
    frozenShadowInstances_.reset();
    indirectArgsBuffer_.reset();
    visibleInstancesBuffer_.reset();

    instanceCapacity_ = 0u;
    clusterCapacity_ = 0u;
    batchCapacity_ = 0u;
    argCapacity_ = 0u;
    visibleCapacity_ = 0u;
    visibleQuotaMultiplier_ = 1.0f;

    batches_.clear();
    cpuBaseArgs_.clear();
    managedNodes_.clear();
    totalInstances_ = 0u;
    totalClusters_ = 0u;
    totalArgs_ = 0u;
    hasOccluderClusters_ = false;
    hasShadowClusters_ = false;

    lastSyncHash_ = 0u;
    hasSyncedOnce_ = false;
    statsWriteCursor_ = 0u;
    statsWritten_[0] = statsWritten_[1] = false;
    hasFrozenMainResult_ = false;
    mainCulledThisFrame_ = false;
    mainStatsPendingReadback_ = false;
    lastStats_ = {};
}

bool GpuDrivenScene::IsAvailable() const
{
    if (!initialized_ || !GRenderDevice)
        return false;
    if (!GetGpuDrivenSettings().enabled)
        return false;
    const RenderDeviceCaps caps = GRenderDevice->GetCapabilities();
    return caps.compute && caps.drawIndirect;
}

bool GpuDrivenScene::EnsureCapacityBuffers(std::uint32_t instanceCount,
    std::uint32_t clusterCount,
    std::uint32_t batchCount,
    std::uint32_t argCount,
    std::uint32_t visibleSlotCount,
    std::string& error)
{
    auto growCap = [](std::uint32_t current, std::uint32_t required, std::uint32_t minCap) {
        std::uint32_t cap = (std::max)(current, minCap);
        while (cap < required)
            cap = cap < (required / 2u) ? (cap * 2u) : (required + required / 4u + 64u);
        return cap;
    };

    if (!sceneInstancesBuffer_ || instanceCount != instanceCapacity_)
    {
        GPUBufferDesc d{};
        d.byteSize = instanceCount * static_cast<std::uint32_t>(sizeof(GpuSceneInstance));
        d.elementStride = static_cast<std::uint32_t>(sizeof(GpuSceneInstance));
        d.usage = GPUBufferUsage::Default;
        d.bindFlags = GPU_BUFFER_BIND_SHADER_RESOURCE;
        d.viewType = GPUBufferViewType::Structured;
        sceneInstancesBuffer_ = GRenderDevice->CreateBuffer(d);
        if (!sceneInstancesBuffer_)
        {
            error = "GpuDrivenScene: failed to allocate SceneInstances buffer.";
            return false;
        }
        instanceCapacity_ = instanceCount;
    }

    if (!clustersBuffer_ || clusterCount != clusterCapacity_)
    {
        GPUBufferDesc d{};
        d.byteSize = clusterCount * static_cast<std::uint32_t>(sizeof(GpuInstanceCluster));
        d.elementStride = static_cast<std::uint32_t>(sizeof(GpuInstanceCluster));
        d.usage = GPUBufferUsage::Default;
        d.bindFlags = GPU_BUFFER_BIND_SHADER_RESOURCE;
        d.viewType = GPUBufferViewType::Structured;
        clustersBuffer_ = GRenderDevice->CreateBuffer(d);
        if (!clustersBuffer_)
        {
            error = "GpuDrivenScene: failed to allocate Clusters buffer.";
            return false;
        }
        clusterCapacity_ = clusterCount;
    }

    if (!batchDescsBuffer_ || batchCount != batchCapacity_)
    {
        GPUBufferDesc d{};
        d.byteSize = batchCount * static_cast<std::uint32_t>(sizeof(GpuDrawBatchDesc));
        d.elementStride = static_cast<std::uint32_t>(sizeof(GpuDrawBatchDesc));
        d.usage = GPUBufferUsage::Default;
        d.bindFlags = GPU_BUFFER_BIND_SHADER_RESOURCE;
        d.viewType = GPUBufferViewType::Structured;
        batchDescsBuffer_ = GRenderDevice->CreateBuffer(d);
        if (!batchDescsBuffer_)
        {
            error = "GpuDrivenScene: failed to allocate BatchDescs buffer.";
            return false;
        }
        batchCapacity_ = batchCount;
    }

    if (!indirectArgsBuffer_ || argCount != argCapacity_)
    {
        GPUBufferDesc d{};
        d.byteSize = argCount * static_cast<std::uint32_t>(sizeof(DrawIndexedIndirectArgs));
        d.elementStride = 4u;
        d.usage = GPUBufferUsage::Default;
        d.bindFlags = GPU_BUFFER_BIND_INDIRECT_ARGS | GPU_BUFFER_BIND_UNORDERED_ACCESS;
        d.viewType = GPUBufferViewType::Raw;
        indirectArgsBuffer_ = GRenderDevice->CreateBuffer(d);
        if (!indirectArgsBuffer_)
        {
            error = "GpuDrivenScene: failed to allocate IndirectArgs buffer.";
            return false;
        }
        argCapacity_ = argCount;
    }

    if (!visibleInstancesBuffer_ || visibleSlotCount > visibleCapacity_)
    {
        const std::uint32_t cap = growCap(visibleCapacity_, visibleSlotCount, 256u);
        GPUBufferDesc d{};
        d.byteSize = cap * static_cast<std::uint32_t>(sizeof(GpuInstanceData));
        d.elementStride = 4u;
        d.usage = GPUBufferUsage::Default;
        d.bindFlags = GPU_BUFFER_BIND_VERTEX | GPU_BUFFER_BIND_UNORDERED_ACCESS;
        d.viewType = GPUBufferViewType::Raw;
        visibleInstancesBuffer_ = GRenderDevice->CreateBuffer(d);
        if (!visibleInstancesBuffer_)
        {
            error = "GpuDrivenScene: failed to allocate VisibleInstances buffer.";
            return false;
        }
        visibleCapacity_ = cap;
    }
    return true;
}

bool GpuDrivenScene::SyncInputs(const std::vector<GpuDrivenNodeInput>& inputs, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("GpuDrivenScene::SyncInputs", ProfileCategory::Render);
    error.clear();
    mainCulledThisFrame_ = false;
    mainStatsPendingReadback_ = false;
    if (!IsAvailable())
    {
        batches_.clear();
        managedNodes_.clear();
        totalInstances_ = 0u;
        totalClusters_ = 0u;
        totalArgs_ = 0u;
        hasOccluderClusters_ = false;
        hasShadowClusters_ = false;
        hasSyncedOnce_ = false;
        hasFrozenMainResult_ = false;
        lastSyncHash_ = 0u;
        lastStats_ = {};
        return true;
    }

    const GpuDrivenSettings settings = GetGpuDrivenSettings();
    const std::uint64_t devGen = GRenderDevice->GetDeviceGeneration();
    if (devGen != deviceGeneration_)
    {
        sceneInstancesBuffer_.reset();
        clustersBuffer_.reset();
        batchDescsBuffer_.reset();
        frozenShadowArgs_.reset();
        frozenShadowInstances_.reset();
        indirectArgsBuffer_.reset();
        visibleInstancesBuffer_.reset();
        clearShader_.reset();
        cullShader_.reset();
        for (auto& b : cbClear_) b.reset();
        for (auto& b : cbCull_) b.reset();
        for (auto& b : cullStatsBuffers_) b.reset();
        fallbackHiZTexture_.reset();
        instanceCapacity_ = clusterCapacity_ = batchCapacity_ = argCapacity_ = visibleCapacity_ = 0u;
        hasSyncedOnce_ = false;
        hasFrozenMainResult_ = false;
        statsWritten_[0] = statsWritten_[1] = false;
        deviceGeneration_ = devGen;

        if (clearShaderAsset_ && !clearShaderAsset_->compute.bytecode.empty())
            clearShader_ = GRenderDevice->CreateShaderStage(ShaderStage::Compute, clearShaderAsset_->id,
                clearShaderAsset_->compute.bytecode.data(), clearShaderAsset_->compute.bytecode.size());
        if (cullShaderAsset_ && !cullShaderAsset_->compute.bytecode.empty())
            cullShader_ = GRenderDevice->CreateShaderStage(ShaderStage::Compute, cullShaderAsset_->id,
                cullShaderAsset_->compute.bytecode.data(), cullShaderAsset_->compute.bytecode.size());
        if (!clearShader_ || !cullShader_)
        {
            error = "GpuDrivenScene: failed to recreate compute shaders after device reset.";
            return false;
        }
        for (std::size_t i = 0; i < 3; ++i)
        {
            GPUBufferDesc clearDesc{};
            clearDesc.byteSize = sizeof(ClearCbData);
            clearDesc.usage = GPUBufferUsage::Dynamic;
            clearDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
            cbClear_[i] = GRenderDevice->CreateBuffer(clearDesc);

            GPUBufferDesc cullDesc{};
            cullDesc.byteSize = sizeof(CullCbData);
            cullDesc.usage = GPUBufferUsage::Dynamic;
            cullDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
            cbCull_[i] = GRenderDevice->CreateBuffer(cullDesc);
            if (!cbClear_[i] || !cbCull_[i])
            {
                error = "GpuDrivenScene: failed to recreate constant buffers after device reset.";
                return false;
            }
        }
        const GpuCullStats zeroStats{};
        for (std::size_t i = 0; i < 2; ++i)
        {
            GPUBufferDesc statsDesc{};
            statsDesc.byteSize = sizeof(GpuCullStats);
            statsDesc.elementStride = 4u;
            statsDesc.usage = GPUBufferUsage::Default;
            statsDesc.bindFlags = GPU_BUFFER_BIND_UNORDERED_ACCESS;
            statsDesc.viewType = GPUBufferViewType::Raw;
            cullStatsBuffers_[i] = GRenderDevice->CreateBuffer(statsDesc, &zeroStats);
            if (!cullStatsBuffers_[i])
            {
                error = "GpuDrivenScene: failed to recreate cull stats buffers after device reset.";
                return false;
            }
        }
        Texture::Desc fbDesc{};
        fbDesc.nWidth = 1u;
        fbDesc.nHeight = 1u;
        fbDesc.nDepth = 1u;
        fbDesc.nMipLevels = 1u;
        fbDesc.nFormat = Surface::FMT_R32F;
        fallbackHiZTexture_ = GRenderDevice->CreateComputeTexture(fbDesc);
        if (!fallbackHiZTexture_)
        {
            error = "GpuDrivenScene: failed to recreate fallback Hi-Z texture after device reset.";
            return false;
        }
    }

    // While FreezeCulling holds a valid frozen main-view result, preserve the frozen GPU batches
    // so flying the camera to inspect culled regions never resets or overwrites the frozen state.
    if (settings.freezeCulling && hasFrozenMainResult_ && hasSyncedOnce_ &&
        sceneInstancesBuffer_ && indirectArgsBuffer_ && visibleInstancesBuffer_)
    {
        return true;
    }

    // Count non-instanced nodes sharing each BatchKey so repeated static nodes (>= 2) also auto-batch.
    std::unordered_map<BatchKey, std::uint32_t, BatchKeyHasher> staticKeyCounts;
    std::vector<BatchKey> inputKeys(inputs.size());
    std::vector<ResolvedLodConfig> inputLodCfgs(inputs.size());
    for (std::size_t i = 0; i < inputs.size(); ++i)
    {
        const auto& in = inputs[i];
        if (!in.mesh.geometry || in.mesh.subMeshes.empty())
            continue;
        inputLodCfgs[i] = ResolveNodeLodConfig(in);
        inputKeys[i].meshKey = in.mesh.meshKey;
        inputKeys[i].materialHash = HashMaterialOverride(in.materialOverride);
        inputKeys[i].lodHash = HashLodConfig(inputLodCfgs[i]);
        inputKeys[i].receiveShadow = in.materialOverride.receiveShadow;
        inputKeys[i].castShadow = in.castShadow;
        inputKeys[i].hasAlphaMask = in.mesh.hasAlphaMask;
        if (!in.instances)
            ++staticKeyCounts[inputKeys[i]];
    }

    // Filter eligible inputs: all active InstanceComponent nodes + shared static prototypes (count >= 2).
    std::vector<std::size_t> activeIndices;
    activeIndices.reserve(inputs.size());
    for (std::size_t i = 0; i < inputs.size(); ++i)
    {
        const auto& in = inputs[i];
        if (!in.mesh.geometry || in.mesh.subMeshes.empty())
            continue;
        if (in.instances)
        {
            if (in.instances->InstanceCount() > 0u)
                activeIndices.push_back(i);
        }
        else if (staticKeyCounts[inputKeys[i]] >= 2u)
        {
            activeIndices.push_back(i);
        }
    }

    if (activeIndices.empty())
    {
        batches_.clear();
        managedNodes_.clear();
        totalInstances_ = 0u;
        totalClusters_ = 0u;
        totalArgs_ = 0u;
        hasOccluderClusters_ = false;
        hasShadowClusters_ = false;
        hasSyncedOnce_ = false;
        hasFrozenMainResult_ = false;
        lastStats_ = {};
        return true;
    }

    // Compute fast deterministic fingerprint to skip rebuild/upload on static frames (0 bytes uploaded).
    std::uint64_t syncHash = 14695981039346656037ull;
    syncHash = HashCombine(syncHash, static_cast<std::uint64_t>(activeIndices.size()));
    syncHash = HashBytes(syncHash, &settings.occluderMinRadius, sizeof(settings.occluderMinRadius));
    syncHash = HashCombine(syncHash, settings.maxTotalInstances);
    syncHash = HashBytes(syncHash, &visibleQuotaMultiplier_, sizeof(visibleQuotaMultiplier_));
    for (std::size_t idx : activeIndices)
    {
        const auto& in = inputs[idx];
        syncHash = HashCombine(syncHash, in.nodeId);
        syncHash = HashCombine(syncHash, std::hash<std::string>{}(in.mesh.meshKey));
        syncHash = HashCombine(syncHash, reinterpret_cast<std::uintptr_t>(in.mesh.geometry));
        syncHash = HashCombine(syncHash, in.geometryRevision);
        syncHash = HashCombine(syncHash, in.castShadow ? 1ull : 0ull);
        syncHash = HashCombine(syncHash, in.mesh.hasAlphaMask ? 1ull : 0ull);
        syncHash = HashBytes(syncHash, &in.mesh.localBoundingSphere, sizeof(in.mesh.localBoundingSphere));
        syncHash = HashCombine(syncHash, static_cast<std::uint64_t>(in.mesh.lods.size()));
        for (const auto& l : in.mesh.lods)
            syncHash = HashBytes(syncHash, &l, sizeof(l));
        syncHash = HashCombine(syncHash, inputKeys[idx].materialHash);
        syncHash = HashCombine(syncHash, inputKeys[idx].lodHash);
        syncHash = HashBytes(syncHash, in.world.m, sizeof(in.world.m));
        if (in.instances)
        {
            syncHash = HashCombine(syncHash, in.instances->GenerationToken());
            syncHash = HashCombine(syncHash, in.instances->InstanceCount());
        }
    }

    if (hasSyncedOnce_ && syncHash == lastSyncHash_ && sceneInstancesBuffer_ && indirectArgsBuffer_)
    {
        // Keep opaqueMeshPtr refreshed in case cache pointers remained valid.
        return true;
    }

    // Group active inputs into Material+Mesh+LOD batches.
    struct PendingBatch
    {
        std::size_t firstInputIdx = 0u;
        std::vector<std::size_t> inputIndices;
    };
    std::unordered_map<BatchKey, std::size_t, BatchKeyHasher> batchMap;
    std::vector<PendingBatch> pendingBatches;
    managedNodes_.clear();

    for (std::size_t idx : activeIndices)
    {
        const BatchKey& key = inputKeys[idx];
        auto it = batchMap.find(key);
        if (it == batchMap.end())
        {
            const std::size_t bi = pendingBatches.size();
            batchMap.emplace(key, bi);
            pendingBatches.push_back(PendingBatch{idx, {idx}});
        }
        else
        {
            pendingBatches[it->second].inputIndices.push_back(idx);
        }
    }

    std::vector<GpuSceneInstance> allInstances;
    std::vector<GpuInstanceCluster> allClusters;
    std::vector<GpuDrawBatchDesc> allBatchDescs;
    std::vector<DrawIndexedIndirectArgs> allBaseArgs;
    std::vector<BatchRuntime> runtimes;

    allBatchDescs.reserve(pendingBatches.size());
    runtimes.reserve(pendingBatches.size());

    std::uint32_t totalBudgetLeft = settings.maxTotalInstances;
    std::uint32_t nextVisibleOffset = 0u;
    hasOccluderClusters_ = false;
    hasShadowClusters_ = false;

    for (std::size_t bi = 0; bi < pendingBatches.size(); ++bi)
    {
        if (totalBudgetLeft == 0u)
            break;

        const auto& pb = pendingBatches[bi];
        const auto& firstIn = inputs[pb.firstInputIdx];
        const ResolvedLodConfig& lodCfg = inputLodCfgs[pb.firstInputIdx];

        std::vector<GpuSceneInstance> batchInstances;
        std::vector<NodeId> acceptedNodes;
        bool anyCastShadow = false;
        float maxInstanceRadius = 0.0f;

        for (std::size_t idx : pb.inputIndices)
        {
            const auto& in = inputs[idx];
            if (in.instances)
            {
                const auto& srcGpu = in.instances->GpuData();
                const std::uint32_t take = (std::min)(static_cast<std::uint32_t>(srcGpu.size()), totalBudgetLeft);
                if (take == 0u)
                    break;
                if (in.castShadow)
                    anyCastShadow = true;
                batchInstances.reserve(batchInstances.size() + take);
                for (std::uint32_t k = 0u; k < take; ++k)
                {
                    GpuSceneInstance inst = TransformInstanceToWorld(srcGpu[k], in.world, in.mesh.localBoundingSphere);
                    maxInstanceRadius = (std::max)(maxInstanceRadius, inst.worldSphere[3]);
                    batchInstances.push_back(inst);
                }
                totalBudgetLeft -= take;
                acceptedNodes.push_back(in.nodeId);
                managedNodes_.insert(in.nodeId);
            }
            else
            {
                if (totalBudgetLeft == 0u)
                    break;
                if (in.castShadow)
                    anyCastShadow = true;
                static constexpr float kWhite[4] = {1.0f, 1.0f, 1.0f, 1.0f};
                GpuInstanceData identityLocal{};
                GpuSceneInstance inst = TransformInstanceToWorld(identityLocal, in.world, in.mesh.localBoundingSphere);
                inst.xformAndColor = PackWorldMatrixInstance(in.world, kWhite);
                maxInstanceRadius = (std::max)(maxInstanceRadius, inst.worldSphere[3]);
                batchInstances.push_back(inst);
                --totalBudgetLeft;
                acceptedNodes.push_back(in.nodeId);
                managedNodes_.insert(in.nodeId);
            }
            if (totalBudgetLeft == 0u)
                break;
        }

        if (batchInstances.empty())
            continue;

        const std::uint32_t batchIdx = static_cast<std::uint32_t>(runtimes.size());
        const std::uint32_t firstInstOffset = static_cast<std::uint32_t>(allInstances.size());

        bool isOccluder = false;
        if (!firstIn.mesh.hasAlphaMask)
        {
            if (lodCfg.occluderRole == OccluderRole::ForceOccluder)
                isOccluder = true;
            else if (lodCfg.occluderRole == OccluderRole::Auto && maxInstanceRadius >= settings.occluderMinRadius)
                isOccluder = true;
        }

        std::uint32_t clusterFlags = 0u;
        if (anyCastShadow)
        {
            clusterFlags |= kClusterFlagCastShadow;
            hasShadowClusters_ = true;
        }
        if (isOccluder)
        {
            clusterFlags |= kClusterFlagIsOccluder;
            hasOccluderClusters_ = true;
        }

        const std::size_t clustersBefore = allClusters.size();
        SortAndClusterInstances(batchInstances, firstInstOffset, batchIdx, clusterFlags, allClusters);
        const std::uint32_t batchClusterCount = static_cast<std::uint32_t>(allClusters.size() - clustersBefore);

        allInstances.insert(allInstances.end(), batchInstances.begin(), batchInstances.end());

        const std::uint32_t lodCount = std::clamp<std::uint32_t>(
            static_cast<std::uint32_t>(firstIn.mesh.lods.empty() ? 1u : firstIn.mesh.lods.size()), 1u, 4u);

        GpuDrawBatchDesc desc{};
        desc.lodCount = lodCount;
        desc.forcedLod = lodCfg.forcedLod;
        desc.minLod = 0u;
        desc.lodBias = lodCfg.lodBias;
        desc.cullDistanceSq = lodCfg.cullDistanceM > 0.0f ? (lodCfg.cullDistanceM * lodCfg.cullDistanceM) : 0.0f;
        desc.minScreenSize = lodCfg.minScreenSize;
        for (int i = 0; i < 4; ++i)
            desc.lodThresholds[i] = lodCfg.thresholds[i];

        const std::uint32_t batchInstCount = static_cast<std::uint32_t>(batchInstances.size());
        // Allocate per-LOD visible instance capacity cleanly (100% up to 250k or when forcedLod locks one bucket).
        const bool fullPerLodQuota = (lodCount == 1u) || (lodCfg.forcedLod >= 0) ||
            (batchInstCount <= 250000u) || (visibleQuotaMultiplier_ >= 2.0f);

        for (std::uint32_t l = 0u; l < lodCount; ++l)
        {
            const std::uint32_t baseArg = static_cast<std::uint32_t>(allBaseArgs.size());
            std::uint32_t subBegin = 0u;
            std::uint32_t subCount = static_cast<std::uint32_t>(firstIn.mesh.subMeshes.size());
            if (!firstIn.mesh.lods.empty() && l < firstIn.mesh.lods.size())
            {
                subBegin = firstIn.mesh.lods[l].firstSubMesh;
                subCount = firstIn.mesh.lods[l].subMeshCount;
            }
            subCount = (std::min)(subCount,
                subBegin < firstIn.mesh.subMeshes.size()
                    ? static_cast<std::uint32_t>(firstIn.mesh.subMeshes.size() - subBegin)
                    : 0u);

            for (std::uint32_t s = 0u; s < subCount; ++s)
            {
                const auto& sm = firstIn.mesh.subMeshes[subBegin + s];
                DrawIndexedIndirectArgs arg{};
                arg.indexCountPerInstance = sm.indexCount;
                arg.instanceCount = 0u;
                arg.startIndexLocation = sm.firstIndex;
                arg.baseVertexLocation = sm.baseVertex;
                arg.startInstanceLocation = 0u; // Base offset applied via instanceBufferByteOffset (DX11/VK universal)
                allBaseArgs.push_back(arg);
            }

            std::uint32_t cap = subCount ? batchInstCount : 0u;
            if (subCount && !fullPerLodQuota)
            {
                static constexpr float kLodShare[4] = {0.35f, 0.60f, 1.0f, 1.0f};
                const float share = (std::min)(1.0f, kLodShare[l] * visibleQuotaMultiplier_);
                cap = (std::min)(batchInstCount,
                    (std::max)(4096u, static_cast<std::uint32_t>(std::ceil(static_cast<float>(batchInstCount) * share))));
            }

            desc.lodArgIndices[l] = baseArg;
            desc.lodSubMeshCounts[l] = subCount;
            desc.lodVisibleOffsets[l] = nextVisibleOffset;
            desc.lodVisibleCapacities[l] = cap;
            nextVisibleOffset += cap;
        }

        allBatchDescs.push_back(desc);

        BatchRuntime rt{};
        rt.meshKey = firstIn.mesh.meshKey;
        rt.geometry = firstIn.mesh.geometry;
        rt.opaqueMeshPtr = firstIn.mesh.opaqueMeshPtr;
        rt.materialOverride = firstIn.materialOverride;
        rt.subMeshes = firstIn.mesh.subMeshes;
        rt.lods = firstIn.mesh.lods;
        rt.desc = desc;
        rt.inputInstances = batchInstCount;
        rt.clusterCount = batchClusterCount;
        rt.isOccluder = isOccluder;
        rt.castsShadow = anyCastShadow;
        rt.sourceNodes = std::move(acceptedNodes);
        runtimes.push_back(std::move(rt));
    }

    if (runtimes.empty() || allInstances.empty() || allClusters.empty() || allBaseArgs.empty())
    {
        batches_.clear();
        managedNodes_.clear();
        totalInstances_ = totalClusters_ = totalArgs_ = 0u;
        hasSyncedOnce_ = false;
        return true;
    }

    if (!EnsureCapacityBuffers(
            static_cast<std::uint32_t>(allInstances.size()),
            static_cast<std::uint32_t>(allClusters.size()),
            static_cast<std::uint32_t>(allBatchDescs.size()),
            static_cast<std::uint32_t>(allBaseArgs.size()),
            nextVisibleOffset,
            error))
    {
        return false;
    }

    if (!GRenderDevice->UpdateBuffer(*sceneInstancesBuffer_, allInstances.data(),
            allInstances.size() * sizeof(GpuSceneInstance)) ||
        !GRenderDevice->UpdateBuffer(*clustersBuffer_, allClusters.data(),
            allClusters.size() * sizeof(GpuInstanceCluster)) ||
        !GRenderDevice->UpdateBuffer(*batchDescsBuffer_, allBatchDescs.data(),
            allBatchDescs.size() * sizeof(GpuDrawBatchDesc)) ||
        !GRenderDevice->UpdateBuffer(*indirectArgsBuffer_, allBaseArgs.data(),
            allBaseArgs.size() * sizeof(DrawIndexedIndirectArgs)))
    {
        error = "GpuDrivenScene: failed to upload scene/cluster/batch/indirect GPU buffers.";
        return false;
    }

    batches_ = std::move(runtimes);
    frozenShadowArgs_.reset();
    frozenShadowInstances_.reset();
    cpuBaseArgs_ = std::move(allBaseArgs);
    totalInstances_ = static_cast<std::uint32_t>(allInstances.size());
    totalClusters_ = static_cast<std::uint32_t>(allClusters.size());
    totalArgs_ = static_cast<std::uint32_t>(cpuBaseArgs_.size());
    lastSyncHash_ = syncHash;
    hasSyncedOnce_ = true;
    hasFrozenMainResult_ = false;
    return true;
}

bool GpuDrivenScene::ExecuteCulling(CullPassKind kind,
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
    GA_PROFILE_SCOPE_CAT("GpuDrivenScene::ExecuteCulling", ProfileCategory::Render);
    error.clear();
    if (!IsAvailable() || !HasBatches())
        return true;

    const GpuDrivenSettings settings = GetGpuDrivenSettings();
    const std::size_t slot = static_cast<std::size_t>(kind);

    if (kind == CullPassKind::OccluderPrepass)
    {
        if (!settings.occluderInstances || !hasOccluderClusters_ || (settings.freezeCulling && hasFrozenMainResult_))
            return true;
    }
    else if (kind == CullPassKind::ShadowPass)
    {
        if (!hasShadowClusters_)
            return true;
    }
    else if (kind == CullPassKind::MainView)
    {
        if (settings.freezeCulling && hasFrozenMainResult_)
        {
            lastStats_.freezeCulling = true;
            mainCulledThisFrame_ = true;
            mainStatsPendingReadback_ = false;
            return true;
        }
    }

    GPUBuffer* args = indirectArgsBuffer_.get();
    GPUBuffer* instances = visibleInstancesBuffer_.get();
    if (kind == CullPassKind::ShadowPass && settings.freezeCulling && hasFrozenMainResult_)
    {
        if (!frozenShadowArgs_ || !frozenShadowInstances_)
        {
            auto shadowArgs = GRenderDevice->CreateBuffer(args->GetDesc());
            auto shadowInstances = GRenderDevice->CreateBuffer(instances->GetDesc());
            if (!shadowArgs || !shadowInstances ||
                !GRenderDevice->UpdateBuffer(*shadowArgs, cpuBaseArgs_.data(), cpuBaseArgs_.size() * sizeof(DrawIndexedIndirectArgs)))
            {
                error = "Cannot allocate shadow visibility while main-view culling is frozen.";
                return false;
            }
            frozenShadowArgs_ = std::move(shadowArgs);
            frozenShadowInstances_ = std::move(shadowInstances);
        }
        args = frozenShadowArgs_.get();
        instances = frozenShadowInstances_.get();
    }
    else if (!settings.freezeCulling)
    {
        frozenShadowArgs_.reset();
        frozenShadowInstances_.reset();
    }
    const bool writeStats = (kind == CullPassKind::MainView);
    const std::size_t statsSlot = static_cast<std::size_t>(statsWriteCursor_ & 1ull);
    GPUBuffer* activeStatsBuffer = cullStatsBuffers_[statsSlot].get();

    // 1. Dispatch gpu-cull-clear (resets IndirectArgs[*].instanceCount and optionally 64B CullStats).
    {
        ClearCbData clearData{};
        clearData.argCount = totalArgs_;
        clearData.clearStats = writeStats ? 1u : 0u;
        if (!GRenderDevice->UpdateBuffer(*cbClear_[slot], &clearData, sizeof(clearData)))
        {
            error = "GpuDrivenScene: failed to update clear constant buffer.";
            return false;
        }

        const ComputeBufferBinding cb{0u, cbClear_[slot].get()};
        const ComputeRWBufferBinding uavs[2]{
            {0u, args},
            {1u, activeStatsBuffer},
        };
        ComputeDispatchDesc desc{};
        desc.shader = clearShader_.get();
        desc.constantBuffers = &cb;
        desc.constantCount = 1u;
        desc.uavBuffers = uavs;
        desc.uavBufferCount = 2u;
        desc.groupCountX = DivRoundUp((std::max)(totalArgs_, 16u), 64u);
        desc.groupCountY = 1u;
        desc.groupCountZ = 1u;
        desc.recordInFrame = true;
        desc.debugName = "GpuCullClear";
        if (!GRenderDevice->DispatchCompute(desc))
        {
            error = "GpuDrivenScene: gpu-cull-clear dispatch failed.";
            return false;
        }
    }

    // 2. Dispatch gpu-cull (1 workgroup of 64 threads per Morton cluster).
    {
        const SpatialFrustumPlanes frustum = SpatialFrustumPlanes::FromViewProj(viewProj);
        const bool useHiZ = (kind == CullPassKind::MainView) &&
                            settings.hiZEnabled &&
                            depthPrepassActive &&
                            (hiZPyramid != nullptr) &&
                            (hiZWidth > 0u) && (hiZHeight > 0u) && (hiZMipCount > 0u);

        std::uint32_t flags = 0u;
        std::uint32_t forceMinLod = 0u;
        if (useHiZ)
            flags |= kCullFlagHiZEnabled;
        if (kind == CullPassKind::OccluderPrepass)
            flags |= kCullFlagOccludersOnly;
        if (kind == CullPassKind::ShadowPass)
        {
            flags |= kCullFlagShadowPass | kCullFlagSkipDistance;
            forceMinLod = 1u; // Use coarser LOD for shadows when available
        }

        CullCbData cullData{};
        cullData.viewProj = viewProj;
        // Match HLSL default column_major float4x4 layout (identical to ShaderProgram::BindGraphicsState).
        cullData.viewProj.TransposeSelf();
        for (int i = 0; i < 6; ++i)
            cullData.frustumPlanes[i] = frustum.planes[i];
        const float tanHalfFov = std::tan(std::clamp(fovRadians, 0.1f, 3.0f) * 0.5f);
        cullData.cameraPosAndTanHalfFov = Vector4f(cameraPos.x, cameraPos.y, cameraPos.z, (std::max)(tanHalfFov, 1e-4f));
        cullData.hiZInfo = Vector4f(
            static_cast<float>(useHiZ ? hiZWidth : 0u),
            static_cast<float>(useHiZ ? hiZHeight : 0u),
            static_cast<float>(useHiZ && hiZMipCount > 0u ? (hiZMipCount - 1u) : 0u),
            1e-4f);
        const uint32 effDepthW = useHiZ ? (depthWidth > 0u ? depthWidth : hiZWidth * 2u) : 0u;
        const uint32 effDepthH = useHiZ ? (depthHeight > 0u ? depthHeight : hiZHeight * 2u) : 0u;
        cullData.clipAndBias = Vector4f((std::max)(nearPlane, 1e-4f), settings.lodBias,
            static_cast<float>(effDepthW), static_cast<float>(effDepthH));
        cullData.countsAndFlags[0] = totalClusters_;
        cullData.countsAndFlags[1] = flags;
        cullData.countsAndFlags[2] = writeStats ? 1u : 0u;
        cullData.countsAndFlags[3] = forceMinLod;

        if (!GRenderDevice->UpdateBuffer(*cbCull_[slot], &cullData, sizeof(cullData)))
        {
            error = "GpuDrivenScene: failed to update cull constant buffer.";
            return false;
        }

        const ComputeBufferBinding cb{0u, cbCull_[slot].get()};
        const ComputeBufferBinding srvs[3]{
            {0u, sceneInstancesBuffer_.get()},
            {1u, clustersBuffer_.get()},
            {2u, batchDescsBuffer_.get()},
        };
        const ComputeTextureBinding hizSrv{3u, TextureView{useHiZ ? hiZPyramid : fallbackHiZTexture_.get(), TextureView::kAllMips, 0u}};
        const ComputeRWBufferBinding uavs[3]{
            {0u, args},
            {1u, instances},
            {2u, activeStatsBuffer},
        };

        ComputeDispatchDesc desc{};
        desc.shader = cullShader_.get();
        desc.constantBuffers = &cb;
        desc.constantCount = 1u;
        desc.srvBuffers = srvs;
        desc.srvBufferCount = 3u;
        desc.srvTextures = &hizSrv;
        desc.srvTextureCount = 1u;
        desc.uavBuffers = uavs;
        desc.uavBufferCount = 3u;
        desc.groupCountX = totalClusters_;
        desc.groupCountY = 1u;
        desc.groupCountZ = 1u;
        desc.recordInFrame = true;
        desc.debugName = (kind == CullPassKind::OccluderPrepass)
            ? "GpuCullOccluder"
            : (kind == CullPassKind::ShadowPass ? "GpuCullShadow" : "GpuCullMain");

        if (!GRenderDevice->DispatchCompute(desc))
        {
            error = "GpuDrivenScene: gpu-cull dispatch failed.";
            return false;
        }

        if (kind == CullPassKind::MainView)
        {
            statsWritten_[statsSlot] = true;
            hasFrozenMainResult_ = true;
            mainCulledThisFrame_ = true;
            mainStatsPendingReadback_ = true;
            lastStats_.active = true;
            lastStats_.hizActive = useHiZ;
            lastStats_.depthPrepassActive = depthPrepassActive;
            lastStats_.freezeCulling = settings.freezeCulling;
            lastStats_.hizWidth = hiZWidth;
            lastStats_.hizHeight = hiZHeight;
            lastStats_.hizMipCount = hiZMipCount;
            lastStats_.batches = static_cast<std::uint32_t>(batches_.size());
            lastStats_.indirectDraws = totalArgs_;
        }
    }
    return true;
}

void GpuDrivenScene::RequestExactReadbackOnce()
{
    gExactReadbackRequested.store(true, std::memory_order_relaxed);
}

bool GpuDrivenScene::ConsumeExactReadbackRequest()
{
    return gExactReadbackRequested.exchange(false, std::memory_order_relaxed);
}

void GpuDrivenScene::UpdateStatsReadback(bool forceExact)
{
    if (!IsAvailable() || !HasBatches() || !mainCulledThisFrame_ || !mainStatsPendingReadback_)
        return;
    mainStatsPendingReadback_ = false;

    const bool requested = ConsumeExactReadbackRequest();
    const GpuDrivenSettings settings = GetGpuDrivenSettings();
    const bool useSync = forceExact || requested || (settings.readbackMode == "sync");

    const std::size_t currentSlot = static_cast<std::size_t>(statsWriteCursor_ & 1ull);
    const std::size_t prevSlot = 1u - currentSlot;

    GpuCullStats readStats{};
    bool readOk = false;
    bool exact = false;

    if (useSync)
    {
        GRenderDevice->FinishFrame();
        if (statsWritten_[currentSlot] &&
            GRenderDevice->ReadBuffer(*cullStatsBuffers_[currentSlot], &readStats, sizeof(readStats)))
        {
            readOk = true;
            exact = true;
        }
    }
    else if (statsWritten_[prevSlot])
    {
        if (GRenderDevice->ReadBuffer(*cullStatsBuffers_[prevSlot], &readStats, sizeof(readStats)))
        {
            readOk = true;
            exact = false;
        }
    }

    if (readOk)
    {
        lastStats_.counters = readStats;
        lastStats_.readbackExact = exact;

        if (readStats.overflowDropped > 0u && visibleQuotaMultiplier_ < 2.0f)
        {
            visibleQuotaMultiplier_ = (std::min)(2.0f, visibleQuotaMultiplier_ * 2.0f);
            if (GLog)
            {
                GLog->Warning("GpuDrivenScene: visible instance buffer overflow (%u dropped); expanding quota next frame.",
                    readStats.overflowDropped);
            }
        }
    }

    // Populate per-batch breakdown (read IndirectArgs when exact readback is requested).
    std::vector<DrawIndexedIndirectArgs> readArgs;
    if (exact && totalArgs_ > 0u)
    {
        readArgs.resize(totalArgs_);
        if (!GRenderDevice->ReadBuffer(*indirectArgsBuffer_, readArgs.data(),
                readArgs.size() * sizeof(DrawIndexedIndirectArgs)))
            readArgs.clear();
    }

    lastStats_.batchInfos.clear();
    lastStats_.batchInfos.reserve(batches_.size());
    for (const auto& b : batches_)
    {
        GpuDrivenBatchInfo info{};
        info.meshKey = b.meshKey;
        info.nodeCount = static_cast<std::uint32_t>(b.sourceNodes.size());
        info.inputInstances = b.inputInstances;
        info.clusterCount = b.clusterCount;
        info.lodCount = b.desc.lodCount;
        info.isOccluder = b.isOccluder;
        info.castsShadow = b.castsShadow;
        info.receiveShadow = b.materialOverride.receiveShadow;
        if (!readArgs.empty())
        {
            if (b.sourceNodes.size() == 1)
                info.measuredNode = b.sourceNodes.front();
            for (std::uint32_t l = 0u; l < b.desc.lodCount && l < 4u; ++l)
            {
                const std::uint32_t argIdx = b.desc.lodArgIndices[l];
                if (b.desc.lodSubMeshCounts[l] && argIdx < readArgs.size())
                {
                    info.visibleByLod[l] = readArgs[argIdx].instanceCount;
                    info.visibleTotal += readArgs[argIdx].instanceCount;
                }
            }
        }
        lastStats_.batchInfos.push_back(std::move(info));
    }

    ++statsWriteCursor_;
}

} // namespace Aurora
