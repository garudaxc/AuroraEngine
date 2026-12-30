#include "Core/stdheader.h"
#include "Render/Particles/ParticleEffectPass.h"
#include "Render/RHI/RenderProfile.h"
#include "Render/Particles/GPUParticleSystem.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Render/TextureGen/TextureGraph.h"
#include "Resource/TextureSource.h"
#include "Scene/CGeometry.h"
#include "Scene/ParticleEffect.h"
#include "Scene/Procedural/SceneRecipe.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>

namespace Aurora
{
namespace
{
using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr unsigned InstanceBytes = 64;
constexpr unsigned MaxCandidates = 1u << 20;
constexpr float Radians = 0.01745329252f;

// vfx-evaluate.cs.hlsl. The two uint groups are exact integers even for large seeds.
struct Birth
{
    uint32 begin, end, cycle, first;
    float firstAge, interval;
    uint32 eventId, reserved;
};

struct EvalParams
{
    uint32 firstInstance, candidateCount, firstRange, rangeCount;
    uint32 seed, layerSalt, shape, mode;
    Matrix4f localToWorld;
    Vector4f cameraRight, cameraUp;
    Vector4f originRadius, extentOrbit, directionCosCone, accelerationDrag;
    Vector4f normalAspect, lifeSpeed, anglesStretch, wobbleFrequencyScaleIntensity;
    Vector4f startColor, endColor;
    Matrix4f diameterCurve, opacityCurve, brightnessCurve, dissolveCurve;
};

struct MaterialParams
{
    Vector4f atlas, sampling, atmosphere, aerialView;
};
static_assert(sizeof(Birth) == 32 && sizeof(EvalParams) == 544 && sizeof(MaterialParams) == 64);

Matrix4f PackCurve(const EffectLayer::Curve& curve)
{
    Matrix4f keys;
    for (size_t i = 0; i < 8; ++i)
    {
        const auto& key = curve[(std::min)(i, curve.size() - 1)];
        keys.m[2*i] = key.first;
        keys.m[2*i + 1] = key.second;
    }
    return keys;
}

Vector4f Pack(const Vector3f& v, float w)
{
    return {v.x, v.y, v.z, w};
}

Vector4f Tint(const Vector4f& color, const Vector4f& tint)
{
    return {color.x*tint.x, color.y*tint.y, color.z*tint.z, color.w*tint.w};
}

void SetLayer(EvalParams& p, const EffectLayer& layer, const ParticleEffectComponent& effect,
    const Matrix4f& transform, const ExtractedCamera& camera)
{
    p.seed = effect.seed_;
    p.layerSalt = layer.salt;
    p.shape = static_cast<unsigned>(layer.shape);
    p.mode = static_cast<unsigned>(layer.mode);
    p.localToWorld = transform;
    p.cameraRight = Pack(camera.right, 0);
    p.cameraUp = Pack(camera.up, 0);
    p.originRadius = Pack(layer.origin, layer.radius);
    p.extentOrbit = Pack(layer.extent, layer.orbit * Radians);
    p.directionCosCone = Pack(layer.direction, std::cos(layer.cone * Radians));
    p.accelerationDrag = Pack(layer.acceleration, layer.drag);
    p.normalAspect = Pack(layer.normal, layer.aspect);
    p.lifeSpeed = {float(layer.lifeMin), float(layer.lifeMax), layer.speedMin, layer.speedMax};
    p.anglesStretch = {layer.angleMin * Radians, layer.angleMax * Radians, layer.spin * Radians, layer.stretch};
    p.wobbleFrequencyScaleIntensity = {layer.wobble, layer.frequency * (360 * Radians), effect.scale_, layer.intensity};
    p.startColor = Tint(layer.color, effect.tint_);
    p.endColor = Tint(layer.endColor, effect.tint_);
    p.diameterCurve = PackCurve(layer.diameter);
    p.opacityCurve = PackCurve(layer.opacity);
    p.brightnessCurve = PackCurve(layer.brightness);
    p.dissolveCurve = PackCurve(layer.dissolve);
}

struct Mask
{
    std::shared_ptr<Texture> texture;
    Vector4f sampling{0,0,0,0};
    std::string source = "soft_disc", error;
    std::string fileName, fileKey;
    bool used = false;

    fs::path ExternalFile(const fs::path& directory, const std::string& name)
    {
        const auto path = ResolveEffectMaskFile(directory, name);
        fileName = name;
        fileKey = FileTextureSource(path).CacheKey();
        return path;
    }

    void Load(const Json& mask, const fs::path& directory, TextureGenerator* textures)
    {
        if (mask.empty()) return;
        const bool file = mask.contains("file");
        const auto channel = mask.value("channel", file ? "rgba" : "r");
        if (file)
        {
            source = mask.at("file").get<std::string>();
            TextureTargetSpec target;
            target.generateMips = false;
            TextureMipPayload payload;
            std::atomic<bool> cancelled{false};
            std::string reason;
            if (!FileTextureSource(ExternalFile(directory, source)).ProducePayload(payload, target, cancelled, reason) ||
                !payload.IsValid() || payload.format != Surface::FMT_R8G8B8A8)
                throw std::runtime_error("Cannot decode RGBA mask " + source + ": " + reason);
            Texture::Desc desc{payload.width, payload.height, 1, 1, payload.format, Surface::USAGE_DEFAULT, 0, 0};
            texture = GRenderDevice->CreateTexture2D(desc,
                {payload.mips[0].data(), payload.mips[0].size(), payload.width * 4});
        }
        else
        {
            source = mask.value("recipe", "inline");
#if defined(_WIN32) && (defined(USE_DX11) || defined(USE_VULKAN))
            if (IsMobileRender())
                throw std::runtime_error("The mobile render profile requires a baked file mask.");
            if (!textures)
                throw std::runtime_error("TextureGen is unavailable for this effect");
            Json graph = mask.contains("graph") ? mask.at("graph") :
                Json::parse(TextureGraph::Load(ExternalFile(directory, source + ".json")).ToJson());
            if (mask.contains("node"))
            {
                graph["output"] = mask.at("node");
                source += "." + mask.at("node").get<std::string>();
            }
            TextureGenParams params;
            params.width = params.height = mask.value("resolution", 128u);
            params.seed = mask.value("seed", 0u);
            texture = textures->Generate(TextureGraph::FromJson(graph.dump()), params);
#else
            (void)textures;
            throw std::runtime_error("Runtime TextureGen masks require Windows DX11 or Vulkan. Use a baked file mask.");
#endif
        }
        if (!texture)
            throw std::runtime_error("Cannot create effect mask " + source);
        const auto& d = texture->GetDesc();
        const float index = channel == "rgba" ? 5.0f : float(std::string("rgba").find(channel) + 1);
        sampling = {0.5f/d.nWidth, 0.5f/d.nHeight, index, file && channel == "rgba" ? 1.0f : 0.0f};
    }
};

struct LayerStatus
{
    NodeId node;
    std::string effect, id, source, skip, error;
    uint64 revision;
    unsigned tick, candidates = 0;
    bool dispatched = false, drawn = false;
};

struct DrawLayer
{
    size_t status;
    int order;
    float depth;
    bool additive;
    const Mask* mask;
    Vector4f atlas;
    EvalParams params;
};

// A single stream of range descriptors and a single stream of 64-byte instances.
// Keep capacity between frames, including quiet periods in a looping effect.
bool Reserve(IRenderDevice& device, std::unique_ptr<GPUBuffer>& buffer, unsigned count, bool output)
{
    const unsigned stride = output ? InstanceBytes : sizeof(Birth);
    if (buffer && buffer->GetDesc().byteSize / stride >= count)
        return true;
    unsigned capacity = 1;
    while (capacity < count)
        capacity *= 2;
    const GPUBufferDesc desc = output ?
        GPUBufferDesc{capacity * stride, 0, GPUBufferUsage::Default, GPU_BUFFER_BIND_VERTEX |
            GPU_BUFFER_BIND_UNORDERED_ACCESS, GPUBufferViewType::Raw, true} :
        GPUBufferDesc{capacity * stride, stride, GPUBufferUsage::Default,
            GPU_BUFFER_BIND_SHADER_RESOURCE, GPUBufferViewType::Structured};
    buffer = device.CreateBuffer(desc);
    return buffer != nullptr;
}
} // namespace

struct ParticleEffectPass::State
{
    IRenderDevice* device = nullptr;
    uint64 generation = 0;
    std::unique_ptr<GPUShaderObject> compute, vertex, pixel;
    std::unique_ptr<GPUBuffer> params, view, material, ranges, instances;
    fs::path directory;
    uint64 maskRevision = 0;
    TextureGenerator* generator = nullptr;
    std::map<Json, Mask> masks;
    std::vector<Birth> births;
    std::vector<DrawLayer> layers;
    std::vector<LayerStatus> status;
    unsigned systems = 0, candidates = 0;
    Matrix4f viewProj = Matrix4f::IDENTITY;

    bool Init(IShaderAssetLibrary& assets, std::string& error)
    {
        device = GRenderDevice;
        generation = device->GetDeviceGeneration();
        const auto eval = assets.Load("vfx-evaluate", error);
        if (!eval) return false;
        const auto sprite = assets.Load("vfx-sprite", error);
        if (!sprite) return false;
        compute = device->CreateShaderStage(ShaderStage::Compute, eval->id,
            eval->compute.bytecode.data(), eval->compute.bytecode.size());
        vertex = device->CreateShaderStage(ShaderStage::Vertex, sprite->id,
            sprite->vertex.bytecode.data(), sprite->vertex.bytecode.size());
        pixel = device->CreateShaderStage(ShaderStage::Pixel, sprite->id,
            sprite->pixel.bytecode.data(), sprite->pixel.bytecode.size());
        const auto constants = [&](uint32 size) {
            return device->CreateBuffer({size, 0, GPUBufferUsage::Dynamic, GPU_BUFFER_BIND_CONSTANT});
        };
        params = constants(sizeof(EvalParams));
        view = constants(sizeof(Matrix4f));
        material = constants(sizeof(MaterialParams));
        if (compute && vertex && pixel && params && view && material)
            return true;
        error = "Cannot initialize GPU particle effect shaders or constant buffers";
        return false;
    }

    void Add(const ExtractedEffect& item, const EffectLayer& layer, const ExtractedCamera& camera)
    {
        const auto& effect = *item.component;
        auto& row = status.emplace_back();
        row.node = item.nodeId;
        row.effect = effect.effect_;
        row.id = layer.id;
        row.revision = item.asset->revision;
        row.tick = effect.tick_;
        auto [it, inserted] = masks.try_emplace(layer.mask);
        auto& mask = it->second;
        mask.used = true;
        if (inserted)
        {
            try { mask.Load(layer.mask, directory, generator); }
            catch (const std::exception& e) { mask.error = e.what(); }
        }
        row.source = mask.source;
        if (!mask.error.empty())
        {
            row.skip = "mask_error";
            row.error = mask.error;
            return;
        }
        if (mask.texture)
        {
            const auto& d = mask.texture->GetDesc();
            if (d.nWidth % layer.columns || d.nHeight % layer.rows)
            {
                row.skip = "atlas_error";
                row.error = "Mask dimensions must be divisible by atlas columns and rows";
                return;
            }
        }
        if (!effect.solo_.empty() && effect.solo_ != layer.id) row.skip = "solo";
        else if (effect.mute_ == layer.id) row.skip = "muted";
        if (!row.skip.empty()) return;

        const auto spans = EffectBirths(layer, item.asset->period, effect.tick_ / 60.0, effect.stop_);
        for (const auto& span : spans)
            row.candidates += span.count;
        if (!row.candidates)
        {
            row.skip = "no_births";
            return;
        }
        if (row.candidates > MaxCandidates - candidates)
        {
            row.skip = "budget_exceeded";
            row.error = "Scene exceeds the 1048576 particle candidate budget";
            return;
        }

        const auto& world = layer.atTrigger ? item.triggerWorld : item.world;
        auto& draw = layers.emplace_back();
        draw.status = status.size() - 1;
        draw.depth = ((layer.origin * effect.scale_) * world - camera.eye).Dot(camera.forward);
        draw.order = layer.order;
        draw.mask = &mask;
        draw.additive = layer.additive;
        draw.atlas = {float(layer.columns), float(layer.rows), layer.scrollX, layer.scrollY};
        auto& p = draw.params;
        SetLayer(p, layer, effect, world, camera);
        p.firstInstance = candidates;
        p.candidateCount = row.candidates;
        p.firstRange = static_cast<uint32>(births.size());
        p.rangeCount = static_cast<uint32>(spans.size());
        unsigned begin = 0;
        for (const auto& span : spans)
        {
            // Hash the two event streams independently, so editing a burst
            // never reshuffles the random values in the continuous emission.
            const bool rate = span.interval > 0;
            births.push_back({begin, begin + span.count, span.cycle, rate ? span.first - layer.burst : span.first,
                span.firstAge, span.interval, rate ? 1u : 0u, 0});
            begin += span.count;
        }
        candidates += row.candidates;
    }

    bool Evaluate()
    {
        if (layers.empty()) return true;
        if (!Reserve(*device, instances, candidates, true) ||
            !Reserve(*device, ranges, static_cast<unsigned>(births.size()), false))
            return false;
        // The RHI updates whole buffers. One upload supplies every layer's ranges.
        births.resize(ranges->GetDesc().byteSize / sizeof(Birth));
        if (!device->UpdateBuffer(*ranges, births.data(), ranges->GetDesc().byteSize))
            return false;
        const ComputeBufferBinding cb{0, params.get()}, srv{0, ranges.get()};
        const ComputeRWBufferBinding uav{0, instances.get()};
        ComputeDispatchDesc cmd{};
        cmd.shader = compute.get();
        cmd.constantBuffers = &cb;
        cmd.constantCount = 1;
        cmd.srvBuffers = &srv;
        cmd.srvBufferCount = 1;
        cmd.uavBuffers = &uav;
        cmd.uavBufferCount = 1;
        cmd.groupCountY = cmd.groupCountZ = 1;
        cmd.recordInFrame = true;
        cmd.debugName = "VfxEvaluate";
        for (const auto& draw : layers)
        {
            cmd.groupCountX = (draw.params.candidateCount + 63) / 64;
            if (!device->UpdateBuffer(*params, &draw.params, sizeof(draw.params)) || !device->DispatchCompute(cmd))
                return false;
            status[draw.status].dispatched = true;
        }
        return true;
    }

    bool Render(const ParticleAtmosphere& air)
    {
        CVertexFactory layout;
        layout.mStride = InstanceBytes;
        layout.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_POSITION, 0});
        layout.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TEXCOORD, 0});
        layout.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TEXCOORD, 1});
        layout.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_COLOR, 0});
        constexpr SamplerDesc sampler{TextureFilter::Linear, TextureAddress::Clamp,
            TextureAddress::Clamp, TextureAddress::Clamp};
        if (!device->UpdateBuffer(*view, &viewProj, sizeof(viewProj)) ||
            !device->SetRasterizerState({false, CullMode::None}) ||
            !device->SetDepthStencilState({true, false, CompareFunc::LessEqual}) ||
            !device->SetShaderSampler(ShaderStage::Pixel, 0, &sampler))
            return false;
        device->BindVertexShader(vertex.get());
        device->BindPixelShader(pixel.get());
        device->BindConstantBuffer(ShaderStage::Vertex, 0, view.get());
        device->BindShaderTexture(ShaderStage::Pixel, 1, air.aerial);
        RenderOperator op(nullptr, RenderOperator::PT_TRIANGLESTRIP, 0, 0, 4, &layout);
        op.InstanceBuffer = instances.get();
        for (const auto& layer : layers)
        {
            MaterialParams m{layer.atlas, layer.mask->sampling,
                {air.slices, air.inverseFar, layer.additive ? 1.0f : 0.0f, 0}, air.view};
            const auto dest = layer.additive ? BlendFactor::One : BlendFactor::InvSrcAlpha;
            if (!device->UpdateBuffer(*material, &m, sizeof(m)) ||
                !device->SetBlendState({true, BlendFactor::One, dest, BlendOp::Add, 0x0f, false}))
                return false;
            device->BindConstantBuffer(ShaderStage::Pixel, 0, material.get());
            device->BindShaderTexture(ShaderStage::Pixel, 0, layer.mask->texture.get());
            op.FirstInstance = layer.params.firstInstance;
            op.InstanceCount = layer.params.candidateCount;
            if (!device->ExecuteShaderDraw(op, *vertex))
                return false;
            status[layer.status].drawn = true;
        }
        return true;
    }
};

ParticleEffectPass::ParticleEffectPass() = default;
ParticleEffectPass::~ParticleEffectPass() = default;
void ParticleEffectPass::Reset() { state_.reset(); }

bool ParticleEffectPass::Prepare(const ExtractedRenderScene& scene, IShaderAssetLibrary& assets,
    TextureGenerator* textures, const fs::path& directory, std::string& error)
{
    if (scene.effects.empty())
    {
        // Keep the shader objects and their cached pipelines across short-lived
        // emitters. Drop all scene-specific resources when the last one is removed.
        if (state_ && state_->systems)
        {
            state_->layers.clear();
            state_->masks.clear();
            state_->status.clear();
            state_->births.clear();
            state_->ranges.reset();
            state_->instances.reset();
            state_->systems = state_->candidates = 0;
        }
        return true;
    }
    if (!GRenderDevice || !GRenderDevice->SupportsCompute())
    {
        error = "GPU particle effects require compute shader support";
        return false;
    }
    if (!state_ || state_->device != GRenderDevice || state_->generation != GRenderDevice->GetDeviceGeneration())
    {
        auto next = std::make_unique<State>();
        if (!next->Init(assets, error)) return false;
        state_ = std::move(next);
    }
    auto& s = *state_;
    s.births.clear();
    s.layers.clear();
    s.status.clear();
    s.viewProj = scene.camera.viewProj;
    s.systems = static_cast<unsigned>(scene.effects.size());
    s.candidates = 0;
    // Reload assigns newer revisions to the definitions. Retry file-backed
    // masks, including previous failures, without polling disk every frame.
    uint64 revision = s.maskRevision;
    for (const auto& item : scene.effects)
        revision = (std::max)(revision, uint64(item.asset->revision));
    if (s.directory != directory || s.generator != textures || revision != s.maskRevision)
    {
        s.directory = directory;
        s.maskRevision = revision;
        s.generator = textures;
        s.masks.clear();
    }
    for (auto& entry : s.masks) entry.second.used = false;
    for (const auto& item : scene.effects)
        for (const auto& layer : item.asset->layers)
            s.Add(item, layer, scene.camera);
    for (auto it = s.masks.begin(); it != s.masks.end();)
        if (!it->second.used) it = s.masks.erase(it);
        else ++it;
    std::sort(s.layers.begin(), s.layers.end(), [&](const DrawLayer& a, const DrawLayer& b) {
        if (a.order != b.order) return a.order < b.order;
        if (a.depth != b.depth) return a.depth > b.depth;
        const auto& left = s.status[a.status];
        const auto& right = s.status[b.status];
        if (left.node != right.node) return left.node < right.node;
        return left.id < right.id;
    });
    if (s.Evaluate()) return true;
    error = "GPU particle effect evaluation failed";
    return false;
}

bool ParticleEffectPass::CheckReady(const Scene& scene, std::string& error) const
{
    const auto* ids = scene.ComponentNodes("ParticleEffect");
    if (!ids) return true;

    // Match the extractor's registry order. Only the draw list gets sorted.
    // A definition may have been edited since the last rendered frame.
    size_t index = 0;
    for (const auto id : *ids)
    {
        const auto* node = scene.FindById(id);
        if (!node || !node->IsActiveInHierarchy()) continue;
        const auto* effect = node->GetComponent<ParticleEffectComponent>();
        if (!effect || !effect->IsEnabled()) continue;
        const auto* asset = scene.ProceduralAssets().FindEffect(effect->effect_);
        if (!asset)
        {
            error = node->Path() + ": unknown particle effect " + effect->effect_;
            return false;
        }
        for (const auto& layer : asset->layers)
        {
            const auto* row = state_ && index < state_->status.size() ? &state_->status[index] : nullptr;
            if (!row || row->node != id || row->effect != effect->effect_ ||
                row->revision != asset->revision || row->id != layer.id)
            {
                error = node->Path() + ": particle effect " + effect->effect_ +
                    " has not been prepared. Run render.refresh before finalizing.";
                return false;
            }
            if (!row->error.empty())
            {
                error = node->Path() + ": particle effect " + row->effect + "." + row->id + ": " + row->error;
                return false;
            }
            ++index;
        }
    }
    if (!index) return true;
    // Do not finalize a cached preview against a replaced external mask.
    // Poll file metadata only at this boundary, never during normal playback.
    for (const auto& entry : state_->masks)
    {
        const auto& mask = entry.second;
        if (mask.fileName.empty()) continue;
        try
        {
            const auto path = ResolveEffectMaskFile(state_->directory, mask.fileName);
            if (FileTextureSource(path).CacheKey() != mask.fileKey)
            {
                error = "Effect mask " + mask.fileName + " changed. Reload the effect before finalizing.";
                return false;
            }
        }
        catch (const std::exception& e)
        {
            error = e.what();
            return false;
        }
    }
    return true;
}

bool ParticleEffectPass::Draw(std::string& error, const ParticleAtmosphere& air)
{
    if (!state_ || state_->layers.empty()) return true;
    if (!GRenderDevice || state_->device != GRenderDevice || state_->generation != GRenderDevice->GetDeviceGeneration())
    {
        error = "GPU particle device changed between evaluation and draw";
        return false;
    }
    auto& device = *GRenderDevice;
    const bool drawn = state_->Render(air);
    device.BindShaderTexture(ShaderStage::Pixel, 0, nullptr);
    device.BindShaderTexture(ShaderStage::Pixel, 1, nullptr);
    const bool blend = device.SetBlendState({});
    const bool depth = device.SetDepthStencilState({});
    const bool raster = device.SetRasterizerState({true, CullMode::Back, FillMode::Solid});
    if (drawn && blend && depth && raster) return true;
    error = "Particle effect draw or state restore failed";
    return false;
}

nlohmann::json ParticleEffectPass::Stats() const
{
    Json layers = Json::array();
    unsigned dispatches = 0, draws = 0, warnings = 0;
    uint64 bytes = 0, maskBytes = 0;
    if (state_)
    {
        if (state_->instances) bytes += state_->instances->GetDesc().byteSize;
        if (state_->ranges) bytes += state_->ranges->GetDesc().byteSize;
        std::set<const Texture*> counted;
        for (const auto& entry : state_->masks)
            if (entry.second.texture && counted.insert(entry.second.texture.get()).second)
            {
                const auto& desc = entry.second.texture->GetDesc();
                maskBytes += uint64(desc.nWidth) * desc.nHeight * 4;
            }
        for (const auto& row : state_->status)
        {
            Json info{{"node_id", row.node}, {"effect", row.effect}, {"id", row.id}, {"tick", row.tick},
                {"revision", row.revision}, {"mask", row.source}, {"candidates", row.candidates},
                {"dispatches", row.dispatched ? 1 : 0}, {"draws", row.drawn ? 1 : 0}};
            if (!row.skip.empty()) info["skipped"] = row.skip;
            else if (!row.drawn) info["skipped"] = "not_drawn";
            if (!row.error.empty()) { info["error"] = row.error; ++warnings; }
            layers.push_back(std::move(info));
            if (row.dispatched) ++dispatches;
            if (row.drawn) ++draws;
        }
    }
    return {{"systems", state_ ? state_->systems : 0}, {"candidates", state_ ? state_->candidates : 0},
        {"draws", draws}, {"dispatches", dispatches}, {"buffer_bytes", bytes}, {"mask_bytes", maskBytes},
        {"warnings", warnings}, {"layers", std::move(layers)}};
}
} // namespace Aurora
