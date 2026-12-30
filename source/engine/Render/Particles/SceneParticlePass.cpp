#include "Core/stdheader.h"
#include "Render/Particles/SceneParticlePass.h"
#include "Render/RHI/RenderProfile.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Render/TextureGen/TextureGraph.h"
#include "Resource/TextureSource.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace Aurora
{
namespace
{
// Constant-buffer layout of galaxy-particles.cs.hlsl.
constexpr unsigned MaxParticles = 4000000;
struct GalaxyParams
{
    uint32 count = 1000000, gasCount = 200000, seed = 42, initialize = 1;
    float dt = ParticleSimulationSteps::FixedStep, time = 0, gravity = 16, innerRadius = 1.2f;
    float outerRadius = 14, disturbance = 0.16f, drag = 0.024f, thickness = 0.16f;
    Vector4f gasSize{0.08f, 0.40f, 0.035f, 0.13f};
    Vector4f dustSize{0.007f, 0.024f, 0.015f, 2.6f};
    Vector4f gasLow{0.15f, 0.075f, 0.68f, 0.68f}, gasHigh{0.08f, 0.57f, 1.0f, 0.95f};
    Vector4f dustLow{0.96f, 0.43f, 0.14f, 0.58f}, dustHigh{0.46f, 0.67f, 1.0f, 0.93f};
};
static_assert(sizeof(GalaxyParams) == 144);


void SyncParamsFromComponent(const ParticleSystemComponent& pc, GalaxyParams& out)
{
    out.count = std::clamp(pc.count_, 1u, MaxParticles);
    out.gasCount = static_cast<uint32>(out.count * std::clamp(pc.gasRatio_, 0.0f, 1.0f));
    out.seed = pc.seed_;
    out.gravity = pc.gravity_;
    out.innerRadius = pc.innerRadius_;
    out.outerRadius = pc.outerRadius_;
    out.disturbance = pc.disturbance_;
    out.drag = pc.drag_;
    out.thickness = pc.thickness_;
    out.gasSize = pc.gasSizeRange_;
    out.dustSize = pc.dustSizeRange_;
    out.gasLow = pc.gasColorLow_;
    out.gasHigh = pc.gasColorHigh_;
    out.dustLow = pc.dustColorLow_;
    out.dustHigh = pc.dustColorHigh_;
}
}

void ParticleSimulationSteps::Update(float dt)
{
    if (std::isfinite(dt) && dt > 0)
        pending_ += dt;
}

unsigned ParticleSimulationSteps::Consume(float scale, bool paused)
{
    if (paused)
    {
        Reset();
        return 0;
    }
    if (pending_ <= 0.0f)
        return 0;
    remainder_ += std::exchange(pending_, 0.0f) * scale;
    unsigned steps = 0;
    while (steps < 8 && remainder_ >= FixedStep)
    {
        remainder_ -= FixedStep;
        ++steps;
    }
    remainder_ = (std::min)(remainder_, FixedStep);
    return steps;
}

nlohmann::json ParticleFrameStats::ToJson() const
{
    return {{"systems", systems}, {"node_id", node}, {"count", count}, {"sim_time", time},
        {"steps", steps}, {"initialized", initialized}, {"appearance_updated", appearanceUpdated},
        {"draws", draws}, {"buffer_bytes", bytes}, {"device_generation", generation},
        {"omitted", systems > 1 ? systems - 1 : 0}};
}

void SceneParticlePass::Reset()
{
    *this = SceneParticlePass{};
}

bool SceneParticlePass::Prepare(const ExtractedRenderScene& scene, IShaderAssetLibrary& assets,
    TextureGenerator* textures, const std::filesystem::path& densityGraph, std::string& error)
{
    auto* system = scene.mutableParticles;
    if (!system)
    {
        if (owner_ != InvalidNodeId)
            Reset();
        steps_.Reset();
        return true;
    }
    auto& device = *GRenderDevice;
    if (owner_ != scene.particleNode || generation_ != device.GetDeviceGeneration())
        Reset();
    auto& pc = *system;
    GalaxyParams params;
    SyncParamsFromComponent(pc, params);
    if (capacity_ != params.count)
    {
        const auto simulation = assets.Load("galaxy-particles", error);
        const auto billboards = assets.Load("particle-billboard", error);
        if (!simulation || !billboards || !renderer_.Create(device, *billboards) ||
            !system_.Create(device, *simulation, 32, sizeof(params), params.count))
        {
            if (error.empty()) error = "Particle GPU resource creation failed.";
            return false;
        }
        generation_ = device.GetDeviceGeneration();
        capacity_ = params.count;
        owner_ = scene.particleNode;
        pc.RequestReset();
    }
    if (params.gasCount && !densityGraph.empty() && (!density_ || densitySeed_ != pc.seed_))
    {
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
        if (!IsMobileRender())
        {
            try
            {
                TextureGenParams tex;
                tex.width = tex.height = 128;
                tex.seed = pc.seed_;
                if (!textures || !(density_ = textures->Generate(TextureGraph::Load(densityGraph), tex)))
                {
                    error = "Particle density texture generation failed.";
                    return false;
                }
            }
            catch (const std::exception& e)
            {
                error = e.what();
                return false;
            }
        }
        else
#else
        (void)textures;
#endif
        {
            // A linear red channel exported from the same graph and seed as the live generator.
            auto image = densityGraph;
            image.replace_extension(std::to_string(pc.seed_) + ".png");
            TextureMipPayload payload;
            TextureTargetSpec target;
            target.generateMips = false;
            std::atomic<bool> cancelled{false};
            if (!FileTextureSource(image).ProducePayload(payload, target, cancelled, error))
                return false;
            if (!payload.IsValid() || payload.width != 128 || payload.height != 128 ||
                payload.format != Surface::FMT_R8G8B8A8)
            {
                error = "Invalid particle density texture: " + image.u8string();
                return false;
            }
            const Texture::Desc desc{128, 128, 1, 1, payload.format, Surface::USAGE_DEFAULT, 0, 0};
            density_ = device.CreateTexture2D(desc, {payload.mips[0].data(), payload.mips[0].size(), 128 * 4});
            if (!density_)
            {
                error = "Cannot upload particle density texture: " + image.u8string();
                return false;
            }
        }
        densitySeed_ = pc.seed_;
    }
    stats_ = {};
    stats_.node = owner_;
    stats_.systems = scene.particleSystems;
    stats_.count = capacity_;
    stats_.generation = generation_;
    stats_.bytes = system_.AllocatedBytes();
    const auto dispatch = [&]() {
        if (system_.Step(&params, capacity_, 128))
            return true;
        error = "ParticleCompute failed.";
        return false;
    };

    if (pc.resetRequested_)
    {
        steps_.Reset();
        if (!dispatch())
            return false;
        pc.simTime_ = 0;
        pc.resetRequested_ = pc.appearanceDirty_ = false;
        stats_.initialized = true;
    }
    else
    {
        params.initialize = 0;
        params.time = pc.simTime_;
        stats_.steps = steps_.Consume(pc.timeScale_, pc.paused_);
        for (unsigned i = 0; i < stats_.steps; ++i)
        {
            params.time += params.dt;
            if (!dispatch())
                return false;
            pc.simTime_ = params.time;
            pc.appearanceDirty_ = false;
        }
        if (pc.appearanceDirty_)
        {
            params.dt = 0;
            if (!dispatch())
                return false;
            pc.appearanceDirty_ = false;
            stats_.appearanceUpdated = true;
        }
    }
    stats_.time = pc.simTime_;
    gasCount_ = params.gasCount;
    opacity_ = pc.gasOpacity_;
    const auto& cam = scene.camera;
    camera_ = {cam.viewProj, Vector4f(cam.right.x, cam.right.y, cam.right.z, 0),
        Vector4f(cam.up.x, cam.up.y, cam.up.z, 0), scene.particleWorld};
    return true;
}

bool SceneParticlePass::Draw(std::string& error, const ParticleAtmosphere& air)
{
    if (!capacity_)
        return true;
    const auto& instances = *system_.Instances();
    const bool drawn = renderer_.Draw(instances, 0, gasCount_, camera_, density_.get(), opacity_, air) &&
        renderer_.Draw(instances, gasCount_, capacity_ - gasCount_, camera_, nullptr, 1.0f, air);

    // Additive is the last scene stage. Leave the opaque defaults for the next pass.
    auto& device = *GRenderDevice;
    device.BindShaderTexture(ShaderStage::Pixel, 0, nullptr);
    device.BindShaderTexture(ShaderStage::Pixel, 1, nullptr);
    const bool blend = device.SetBlendState({});
    const bool depth = device.SetDepthStencilState({});
    const bool raster = device.SetRasterizerState({true, CullMode::Back, FillMode::Solid});
    if (!drawn || !blend || !depth || !raster)
    {
        error = "Particle billboard draw or state restore failed.";
        return false;
    }
    stats_.draws = (gasCount_ > 0 ? 1u : 0u) + (gasCount_ < capacity_ ? 1u : 0u);
    return true;
}
} // namespace Aurora
