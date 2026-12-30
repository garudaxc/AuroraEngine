#include "Core/stdheader.h"
#include "Render/Characters/HairPass.h"
#include "Render/Common/FullscreenDraw.h"
#include "Render/Pipeline/SceneFrame.h"
#include "Render/Pipeline/ViewTimings.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/RHI/RhiDebug.h"
#include "Shader/ShaderAsset.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace Aurora
{
namespace
{
enum Stage { Sim, Deform, Prepare, Clear, Bin, Raster, Upload, ShadowBuild, StageCount };
constexpr const char* Stages[StageCount] = {"hair-sim", "hair-deform", "hair-prepare", "hair-clear", "hair-bin", "hair-raster",
    "hair-upload", "hair-shadow-build"};
using Buffer = std::unique_ptr<GPUBuffer>;
constexpr unsigned TileSize = 8;
unsigned DivUp(unsigned n, unsigned size) { return (n + size - 1) / size; }

Buffer Storage(unsigned count, unsigned stride)
{
    return GRenderDevice->CreateBuffer({count * stride, stride, GPUBufferUsage::Default,
        GPU_BUFFER_BIND_SHADER_RESOURCE | GPU_BUFFER_BIND_UNORDERED_ACCESS,
        GPUBufferViewType::Structured, true}, nullptr);
}

constexpr unsigned GuideNodes = 16;
struct Pose
{
    Vector4f x, y, z;
    Pose(const Matrix4f& m = Matrix4f::IDENTITY) :
        x(m._11,m._21,m._31,m._41), y(m._12,m._22,m._32,m._42), z(m._13,m._23,m._33,m._43) {}
};

struct HairLamp
{
    Vector4f clipX{0,0,0,0}, clipY{0,0,0,0}, clipW{0,0,0,0}, params{0,0,0,0};
    Vector4f positionInvRange{0,0,0,0}, axisOuter{0,0,0,0}, colorInner{0,0,0,0};
};
struct Params
{
    Vector4f clipX, clipY, clipW, eye;
    unsigned width, height, tilesX, tilesY;
    unsigned points, stride, capacity, phase;
    float gloss, widthScale, brightness, focal;
    unsigned debug;
    float depthScale, depthBias, shadowDensity;
    Pose head, accel;
    float wind;
    unsigned guides, dynamicPose, shadowStep;
    HairLamp lamps[2];
};
static_assert(sizeof(Params) == 464, "Hair compute layout");

struct ShadowCache
{
    std::unique_ptr<Texture> depth, transmission;
    unsigned size = 0, step = 0;
    float width = 0, density = 0;
    uint64 revision = 0;
    Matrix4f pose = Matrix4f::IDENTITY;
    Vector3f emitter = Vector3f::ZERO;

    bool Resize(unsigned side)
    {
        if (size == side && transmission && depth) return true;
        Texture::Desc desc{};
        desc.nWidth = desc.nHeight = side;
        desc.nDepth = desc.nMipLevels = 1;
        desc.nFormat = Surface::FMT_R32F;
        depth = GRenderDevice->CreateComputeTexture(desc);
        desc.nFormat = Surface::FMT_A16B16G16R16F;
        transmission = GRenderDevice->CreateComputeTexture(desc);
        size = side;
        step = 0; // invalidate even on a failed allocation
        return depth && transmission;
    }
};

// Keep the projection independent of the camera, spotlight cone and per-frame
// simulation bounds. The actual cone still limits radiance at each receiver.
bool ProjectGroom(const Vector3f& center, float radius, const Vector3f& emitter, HairLamp& lamp)
{
    auto z = center - emitter;
    const float distance = z.Length();
    if (distance <= .001f) return false;
    z *= 1.f / distance;
    auto x = z.Cross(std::abs(z.z) < .99f ? Vector3f::UNIT_Z : Vector3f::UNIT_Y);
    x.Normalize();
    const float scale = std::sqrt((std::max)(.04f, distance * distance / (radius * radius) - 1.f));
    const auto column = [&](const Vector3f& v) { return Vector4f(v.x,v.y,v.z,-v.Dot(emitter)); };
    lamp.clipX = column(x * scale);
    lamp.clipY = column(x.Cross(z) * scale);
    lamp.clipW = column(z);
    return true;
}
}

struct HairPass::State
{
    std::array<std::unique_ptr<GPUShaderObject>, StageCount> shaders;
    FullscreenTriangle triangle;
    FullscreenProgram composite;
    ShaderProgram::Parameter layer;
    Buffer constants, world, projected, tiles, references;
    std::unique_ptr<Texture> rgba;
    Params p{};
    uint64 generation = 0;
    Buffer rest, bindings, neighbours, deformed, states[2];
    std::vector<Vector4f> bindPose;
    struct Step { Pose head, accel; float wind; };
    std::vector<Step> steps;
    Matrix4f previous = Matrix4f::IDENTITY, head = Matrix4f::IDENTITY;
    unsigned current = 0, still = 0, points = 0, stride = 0;

    // A pose revision survives disabled or culled frames. Camera motion alone
    // reuses both light maps unless it crosses a shadow LOD boundary.
    uint64 poseRevision = 0;
    Vector3f center = Vector3f::ZERO;
    float radius = 0;
    unsigned autoLod = 1, scratchSize = 0;
    ShadowCache maps[2];
    Buffer scratch;
    ShadowStats stats{};

    bool Dispatch(Stage stage, unsigned x, unsigned y,
        std::initializer_list<ComputeBufferBinding> input, std::initializer_list<ComputeRWBufferBinding> output,
        std::string& error, std::initializer_list<ComputeTextureBinding> textures = {},
        std::initializer_list<ComputeRWTextureBinding> images = {}, bool inFrame = true)
    {
        const ComputeBufferBinding cb = {0, constants.get()};
        ComputeDispatchDesc d{};
        d.constantBuffers = &cb;
        d.constantCount = 1;
        d.srvBuffers = input.begin();
        d.srvBufferCount = static_cast<uint32>(input.size());
        d.uavBuffers = output.begin();
        d.uavBufferCount = static_cast<uint32>(output.size());
        d.srvTextures = textures.begin();
        d.srvTextureCount = static_cast<uint32>(textures.size());
        d.uavTextures = images.begin();
        d.uavTextureCount = static_cast<uint32>(images.size());
        d.shader = shaders[stage].get();
        d.groupCountX = x;
        d.groupCountY = y;
        d.groupCountZ = 1;
        d.recordInFrame = inFrame;
        d.debugName = Stages[stage];
        if (GRenderDevice->UpdateBuffer(*constants, &p, sizeof(p)) && GRenderDevice->DispatchCompute(d))
            return true;
        error = std::string("Dispatch failed: ") + Stages[stage];
        return false;
    }

    bool Resize(unsigned w, unsigned h, std::string& error)
    {
        p.width = w;
        p.height = h;
        p.tilesX = DivUp(w, TileSize);
        p.tilesY = DivUp(h, TileSize);
        if (rgba && tiles && rgba->GetDesc().nWidth == w && rgba->GetDesc().nHeight == h) return true;
        // Header 0 contains the total number of references, then one header per tile.
        tiles = Storage(1 + p.tilesX * p.tilesY, 16);
        Texture::Desc desc{};
        desc.nWidth = w;
        desc.nHeight = h;
        desc.nDepth = desc.nMipLevels = 1;
        desc.nFormat = Surface::FMT_A16B16G16R16F;
        rgba = GRenderDevice->CreateComputeTexture(desc);
        if (tiles && rgba) return true;
        error = "Could not allocate hair screen buffers.";
        return false;
    }

    bool Simulate(ViewTimings& timings, bool guides, std::string& error)
    {
        const bool advance = !steps.empty();
        if (advance) timings.Switch(ViewTimings::HairSim);
        for (const auto& step : steps)
        {
            p.head = step.head;
            p.accel = step.accel;
            p.wind = step.wind;
            p.phase = p.dynamicPose ? 0 : 1;
            if (!Dispatch(Sim, p.guides/4, 1, {{0,rest.get()}, {1,neighbours.get()}, {2,states[current].get()}},
                    {{0,states[1-current].get()}}, error)) return false;
            current = 1-current;
            p.dynamicPose = 1;
        }
        steps.clear();
        p.head = Pose(head);
        p.points = guides ? p.guides*GuideNodes : points;
        p.stride = guides ? GuideNodes : stride;
        // A paused frame can reuse the last deformation unless the guide
        // visualisation has overwritten that buffer.
        if (guides || (p.dynamicPose && (advance || p.debug == 4)))
        {
            timings.Switch(ViewTimings::HairDeform);
            p.debug = guides ? 4 : 0;
            if (!Dispatch(Deform, DivUp(p.points,128), 1, {{0,world.get()}, {1,rest.get()},
                    {2,states[current].get()}, {3,bindings.get()}}, {{0,deformed.get()}},error)) return false;
        }
        return true;
    }

    bool UpdateMap(ShadowCache& map, const HairLamp& lamp, const Vector3f& emitter, ViewTimings& timings,
        std::string& error)
    {
        if (map.size == stats.size && map.step == stats.step && map.revision == poseRevision &&
            map.width == p.widthScale && map.density == p.shadowDensity &&
            (map.emitter-emitter).LengthSQ() == 0 && std::equal(head.m,head.m+16,map.pose.m))
        {
            ++stats.reuses;
            return true;
        }
        if (!stats.updates) timings.Switch(ViewTimings::HairShadows);
        const unsigned side = stats.size;
        if (scratchSize != side || !scratch)
        {
            scratch = Storage(side*side*5,4);
            scratchSize = side;
        }
        if (!scratch || !map.Resize(side))
        {
            error = "Could not allocate deep opacity shadow resources.";
            return false;
        }
        p.clipX = lamp.clipX;
        p.clipY = lamp.clipY;
        p.clipW = lamp.clipW;
        p.width = p.height = side;
        p.shadowStep = stats.step;
        const unsigned samples = DivUp(points / stride,stats.step) * stride;
        map.step = 0;
        for (p.phase = 0; p.phase < 4; ++p.phase)
        {
            const unsigned count = (p.phase == 0 || p.phase == 3) ? side*side : samples;
            if (!Dispatch(ShadowBuild, DivUp(count,128), 1, {{0,p.dynamicPose ? deformed.get() : world.get()}},
                    {{0,scratch.get()}}, error, {}, {{1,map.depth.get()},{2,map.transmission.get()}})) return false;
        }
        map.pose = head;
        map.emitter = emitter;
        map.width = p.widthScale;
        map.density = p.shadowDensity;
        map.step = stats.step;
        map.revision = poseRevision;
        ++stats.updates;
        return true;
    }

    bool PrepareLighting(const HairPass& options, ViewLights& lights, const ExtractedCamera& camera,
        unsigned height, ViewTimings& timings, std::string& error)
    {
        if (generation != GRenderDevice->GetDeviceGeneration())
        {
            error = "The hair pass belongs to a different device.";
            return false;
        }
        stats = {};
        p.lamps[0] = p.lamps[1] = HairLamp{};
        const bool guides = options.debugView == 4 && p.guides;
        if (!steps.empty()) ++poseRevision;
        if (!Simulate(timings, guides, error)) return false;
        p.debug = options.debugView;
        if (!lights.active || options.debugView) return true;

        const auto target = center * head;
        const float z = (std::max)(camera.nearPlane, (target-camera.eye).Dot(camera.forward));
        const float pixels = radius * std::abs(camera.proj._22) * height / z;
        // Hysteresis avoids thrashing on camera motion. For close-ups increase
        // strand density first. The 1024 map is expensive during motion, so
        // reserve it for an explicit override, even on high-resolution screens.
        if (pixels < (autoLod == 0 ? 400.f : 320.f)) autoLod = 0;
        else if (pixels > (autoLod == 2 ? 1060.f : 1220.f)) autoLod = 2;
        else autoLod = 1;
        const unsigned size = options.shadowSize ? options.shadowSize : (autoLod == 0 ? 256 : 512);
        const bool full = size == 1024 || (!options.shadowSize && autoLod == 2);
        const unsigned budget = size == 256 ? 6000 : full ? 24000 : 12000;
        unsigned step = 1;
        while (step < 8 && points / stride > step * budget) step *= 2;
        if (options.shadowStep) step = options.shadowStep;
        if ((size != 256 && size != 512 && size != 1024) || (step != 1 && step != 2 && step != 4 && step != 8))
        {
            error = "Unsupported deep opacity map size or sampling step.";
            return false;
        }
        p.widthScale = options.widthScale;
        p.shadowDensity = std::clamp(options.shadowDensity,0.f,2.f);
        const float strength = std::clamp(options.shadowStrength,0.f,1.f);
        for (unsigned i = 0; i < 2; ++i)
        {
            const auto id = options.shadowLights[i];
            if (!id || (i && id == options.shadowLights[0])) continue;
            const auto it = std::find_if(lights.candidates.begin(),lights.candidates.end(),
                [id](const ViewLight& l) { return l.id == id; });
            if (it == lights.candidates.end() || it->slot < 0 || it->light.type != LightType::Spot) continue;
            const auto& l = it->light;
            auto& lamp = p.lamps[i];
            const bool lit = (l.lightMask & options.lightMask) != 0;
            const bool self = lit && options.selfShadows && options.receiveShadows && !options.shadowOnly;
            if (lit)
            {
                lamp.positionInvRange = {l.position.x,l.position.y,l.position.z,1.f/(std::max)(l.range,.01f)};
                lamp.axisOuter = {l.directionToLight.x,l.directionToLight.y,l.directionToLight.z,l.outerCos};
                lamp.colorInner = {l.intensity*l.color.x,l.intensity*l.color.y,l.intensity*l.color.z,l.innerCos};
            }
            if (i >= options.shadowLightCount || !(options.castShadows || self) || strength <= 0 || p.shadowDensity <= 0 ||
                !it->castsShadow || it->shadowTile < 0 || !(options.shadowMask & l.shadowMask) ||
                !ProjectGroom(target,radius+.070f,l.position,lamp)) continue;
            stats.size = size;
            stats.step = step;
            ++stats.lights;
            auto& map = maps[i];
            if (!UpdateMap(map,lamp,l.position,timings,error)) return false;
            const auto& x = lamp.clipX;
            const float focal = .5f * std::sqrt(x.x*x.x + x.y*x.y + x.z*x.z);
            lamp.params = {float(it->slot+1),1.f/size,focal*l.radius,strength};
            if (options.castShadows)
                lights.hairShadows[i] = {map.depth.get(),map.transmission.get(),
                    lamp.clipX,lamp.clipY,lamp.clipW,lamp.params};
            if (!self) lamp.params.x = 0;
        }
        return true;
    }

    bool Draw(const HairPass& options, RenderTarget& color, RenderTarget& depth, const ExtractedCamera& camera,
        ViewTimings& timings, std::string& error)
    {
        const auto& desc = color.GetDesc();
        if (!Resize(desc.nWidth, desc.nHeight, error)) return false;
        const auto& m = camera.viewProj;
        p.clipX = {m._11,m._21,m._31,m._41};
        p.clipY = {m._12,m._22,m._32,m._42};
        p.clipW = {m._14,m._24,m._34,m._44};
        p.eye = {camera.eye.x, camera.eye.y, camera.eye.z, camera.nearPlane};
        p.gloss = options.gloss;
        p.widthScale = options.widthScale;
        p.brightness = options.brightness;
        p.focal = std::abs(camera.proj._22) * p.height * 0.5f;
        const bool guides = options.debugView == 4 && p.guides;
        p.depthScale = camera.proj._33 / camera.proj._34;
        p.depthBias = camera.proj._43;
        p.phase = 0;
        const unsigned groups = DivUp(p.points, 128);
        const unsigned grid = DivUp(1 + p.tilesX * p.tilesY, 128);
        timings.Switch(ViewTimings::HairPrepare);
        // Unused slots still require a valid read-only descriptor on Vulkan.
        const auto shadow = [&](unsigned i, bool front) -> const Texture* {
            if (p.lamps[i].params.x <= 0) return &depth;
            return front ? maps[i].depth.get() : maps[i].transmission.get();
        };
        if (!Dispatch(Prepare, groups, 1, {{0, (p.dynamicPose || guides) ? deformed.get() : world.get()}},
                {{0,projected.get()}}, error, {{1,{shadow(0,true)}},{2,{shadow(0,false)}},
                {3,{shadow(1,true)}},{4,{shadow(1,false)}}})) return false;
        timings.Switch(ViewTimings::HairBin);
        // Count, reserve a compact range per tile, then fill. The two bin passes
        // share exactly the same conservative segment/tile test.
        for (p.phase = 0; p.phase < 2; ++p.phase)
        {
            if (!Dispatch(Clear, grid, 1, {}, {{0, tiles.get()}}, error) ||
                !Dispatch(Bin, groups, 1, {{0, projected.get()}},
                    {{0, tiles.get()}, {1, references.get()}}, error)) return false;
        }
        timings.Switch(ViewTimings::HairRaster);
        if (!Dispatch(Raster, p.tilesX, p.tilesY, {{0, projected.get()}, {1, tiles.get()}, {3, references.get()}},
                {}, error, {{2,{&depth}}}, {{0,rgba.get()}})) return false;
        timings.Switch(ViewTimings::HairResolve);
        {
            RenderPassDesc pass{};
            pass.colorTarget = &color;
            pass.viewportWidth = p.width;
            pass.viewportHeight = p.height;
            pass.overrideDepthStencil = true;
            pass.depthStencilDesc = {false, false, CompareFunc::Always};
            pass.debugName = "HairResolve";
            const ScopedRenderPass scope(*GRenderDevice, pass);
            constexpr BlendDesc over{true, BlendFactor::One, BlendFactor::InvSrcAlpha, BlendOp::Add, 0x0F, false};
            if (!scope || !GRenderDevice->SetBlendState(over) || !composite.material.SetTexture(layer, rgba.get())
                || !composite.Draw(triangle))
            {
                error = "Could not composite the premultiplied hair layer.";
                return false;
            }
            composite.material.SetTexture(layer, nullptr);
        }
        timings.Switch(ViewTimings::Other);
        return true;
    }
};

HairPass::HairPass() = default;
HairPass::~HairPass() = default;
void HairPass::Reset() { state_.reset(); }

bool HairPass::Create(IShaderAssetLibrary& assets, const void* points, unsigned strandCount, unsigned stride,
    std::string& error)
{
    if (!GRenderDevice || !points || stride < 2 || !strandCount || strandCount > 4194304u / stride)
    {
        error = "Invalid device or hair point count.";
        return false;
    }
    auto s = std::make_unique<State>();
    s->generation = GRenderDevice->GetDeviceGeneration();
    for (unsigned i = 0; i < StageCount; ++i)
    {
        const auto asset = assets.Load(Stages[i], error);
        if (!asset) return false;
        const auto& bytes = asset->compute.bytecode;
        s->shaders[i] = GRenderDevice->CreateShaderStage(ShaderStage::Compute, Stages[i], bytes.data(), bytes.size());
        if (!s->shaders[i])
        {
            error = std::string("Failed to create hair shader ") + Stages[i];
            return false;
        }
    }
    if (!s->triangle.Create(error) || !s->composite.Create(assets, "hair-resolve", s->triangle, error)) return false;
    s->layer = s->composite.program.FindShaderResource(ShaderValueType::Texture2D, "HairLayer");
    const unsigned n = strandCount * stride;
    s->points = s->p.points = n;
    s->stride = s->p.stride = stride;
    // Bound once in head space. A static sphere keeps the light projection
    // stable during simulation without a GPU-to-CPU readback.
    AABB bounds;
    const auto point = [&](unsigned i) {
        float xyz[3];
        std::memcpy(xyz, static_cast<const unsigned char*>(points) + i*32, sizeof(xyz));
        return Vector3f(xyz[0],xyz[1],xyz[2]);
    };
    for (unsigned i = 0; i < n; ++i) bounds.Merge(point(i));
    s->center = (bounds.vMin + bounds.vMax) * .5f;
    for (unsigned i = 0; i < n; ++i)
        s->radius = (std::max)(s->radius, (point(i)-s->center).LengthSQ());
    s->radius = std::sqrt(s->radius);
    s->p.capacity = (std::min)(33554432u, (std::max)(1048576u, 12u * n));
    s->references = Storage(s->p.capacity, 4);
    s->projected = Storage(n, 16);
    s->world = Storage(n * 2, 16);
    s->constants = GRenderDevice->CreateBuffer({sizeof(Params), 0, GPUBufferUsage::Dynamic,
        GPU_BUFFER_BIND_CONSTANT}, &s->p);
    // Immutable RHI buffers are host-visible on Vulkan. Stage this groom once,
    // retaining only a device-local copy for subsequent frames.
    auto upload = GRenderDevice->CreateBuffer({n * 32, 16, GPUBufferUsage::Immutable,
        GPU_BUFFER_BIND_SHADER_RESOURCE, GPUBufferViewType::Structured}, points);
    if (!upload || !s->layer || !s->references || !s->projected || !s->world || !s->constants)
    {
        error = "Could not allocate the hair groom buffers or bind HairLayer.";
        return false;
    }
    if (!s->Dispatch(Upload, DivUp(n, 128), 1, {{0, upload.get()}}, {{0, s->world.get()}},
            error, {}, {}, false)) return false;
    state_ = std::move(s);
    return true;
}

bool HairPass::CreateSimulation(const void* rest, const void* bindings, const unsigned* neighbours,
    unsigned guides, std::string& error)
{
    if (!state_ || !rest || !bindings || !neighbours || !guides || guides%4 || guides > 65536)
    {
        error = "Expected complete groups of four hair guides.";
        return false;
    }
    auto& s = *state_;
    const unsigned n = guides*GuideNodes;
    const auto upload = [](const void* data, unsigned count, unsigned stride) {
        return GRenderDevice->CreateBuffer({count*stride, stride, GPUBufferUsage::Immutable,
            GPU_BUFFER_BIND_SHADER_RESOURCE,GPUBufferViewType::Structured}, data);
    };
    s.rest = upload(rest,n,16);
    s.neighbours = upload(neighbours,guides,4);
    s.bindings = upload(bindings,s.points/s.stride,16);
    s.states[0] = Storage(n,64);
    s.states[1] = Storage(n,64);
    if (n > s.points) s.projected = Storage(n,16);
    s.deformed = Storage(2*(std::max)(s.points,n),16);
    if (!s.rest || !s.neighbours || !s.bindings || !s.states[0] || !s.states[1] || !s.projected || !s.deformed)
    {
        error = "Could not allocate the hair simulation buffers.";
        return false;
    }
    s.bindPose.resize(n);
    std::memcpy(s.bindPose.data(),rest,n*16);
    s.p.guides = guides;
    ResetSimulation(Matrix4f::IDENTITY);
    return true;
}

void HairPass::ResetSimulation(const Matrix4f& head)
{
    if (!state_) return;
    auto& s = *state_;
    s.steps.clear();
    s.head = s.previous = head;
    s.still = 0;
    if (s.p.dynamicPose) ++s.poseRevision;
    s.p.dynamicPose = 0;
}

void HairPass::Tick(const Matrix4f& head, float wind, bool simulate)
{
    if (!state_ || !state_->p.guides) return;
    auto& s = *state_;
    // Let the damped tail finish before returning to the bind-pose path.
    const bool neutral = wind == 0 && std::equal(head.m,head.m+16,Matrix4f::IDENTITY.m);
    if (!simulate || (neutral && ((!s.p.dynamicPose && s.steps.empty()) || ++s.still > 240)))
    {
        ResetSimulation(head);
        return;
    }
    if (!neutral) s.still = 0;
    Matrix4f acceleration;
    for (int i=0; i<16; ++i)
        acceleration.m[i] = (head.m[i]-s.head.m[i]) - (s.head.m[i]-s.previous.m[i]);
    s.steps.push_back({Pose(head),Pose(acceleration),wind});
    s.previous = s.head;
    s.head = head;
}

bool HairPass::ReadMotionStats(MotionStats& stats) const
{
    stats = {};
    if (!state_ || !state_->p.guides) return false;
    auto& s = *state_;
    stats.guides = s.p.guides;
    if (!s.p.dynamicPose) return true;
    std::vector<Vector4f> data(s.bindPose.size()*4);
    if (!GRenderDevice->ReadBuffer(*s.states[s.current],data.data(),unsigned(data.size()*16))) return false;
    const auto xyz = [](const Vector4f& v) { return Vector3f(v.x,v.y,v.z); };
    double sum = 0;
    for (unsigned i=0; i<s.bindPose.size(); ++i)
    {
        const auto offset = xyz(data[i*4]);
        const float mm = std::sqrt(offset.LengthSQ()) * 1000;
        if (!std::isfinite(mm)) return false;
        if (i%GuideNodes==0) stats.rootMm = (std::max)(stats.rootMm,mm);
        else
        {
            const auto edge = xyz(s.bindPose[i])-xyz(s.bindPose[i-1]);
            const auto current = edge + (offset-xyz(data[(i-1)*4]));
            const float scale = std::sqrt(current.LengthSQ()/edge.LengthSQ());
            if (!std::isfinite(scale)) return false;
            stats.maxStretchPct = (std::max)(stats.maxStretchPct,100*std::abs(scale-1));
        }
        if (i%GuideNodes==GuideNodes-1)
        {
            stats.maxTipMm = (std::max)(stats.maxTipMm,mm);
            sum += mm*mm;
        }
    }
    stats.rmsTipMm = static_cast<float>(std::sqrt(sum/stats.guides));
    return true;
}

void HairPass::Bind(SceneViewRequest& view)
{
    view.prepareLighting = [this](ViewLights& lights, const ExtractedCamera& camera, unsigned height,
        ViewTimings& timings, std::string& error) {
        if (!state_) { error = "Hair pass was not initialized."; return false; }
        return state_->PrepareLighting(*this, lights, camera, height, timings, error);
    };
    view.linearPass = [this](RenderTarget& color, RenderTarget& depth, const ExtractedCamera& camera,
        ViewTimings& timings, std::string& error) {
        if (!state_) { error = "Hair pass was not initialized."; return false; }
        return shadowOnly || state_->Draw(*this, color, depth, camera, timings, error);
    };
}

HairPass::ShadowStats HairPass::GetShadowStats() const
{
    return state_ ? state_->stats : ShadowStats{};
}

bool HairPass::ReadTransmission(unsigned slot, FramePixels& image) const
{
    // params.w is only set for active maps, including surface-only casting.
    if (!state_ || slot >= 2 || state_->p.lamps[slot].params.w <= 0 || !GRenderDevice ||
        state_->generation != GRenderDevice->GetDeviceGeneration()) return false;
    const auto& map = state_->maps[slot];
    const unsigned n = map.size;
    std::vector<std::uint16_t> raw(n*n*4);
    if (!map.transmission || !GRenderDevice->ReadTexture2D(*map.transmission, raw.data(),
        raw.size()*sizeof(raw[0]))) return false;
    image.width = image.height = 2*n;
    image.rgba.resize(image.width * image.height * 4);
    for (unsigned y = 0; y < n; ++y)
    for (unsigned x = 0; x < n; ++x)
    {
        float previous = 1.f;
        for (unsigned k = 0; k < 4; ++k)
        {
            const float t = HalfToFloat(raw[4*(y*n+x)+k]);
            if (!(t >= 0 && t <= previous)) return false;
            previous = t;
            auto* pixel = image.rgba.data() + 4*((y + n*(k/2))*image.width + x + n*(k%2));
            pixel[0] = pixel[1] = pixel[2] = static_cast<std::uint8_t>(255.f*t + .5f);
            pixel[3] = 255;
        }
    }
    return true;
}

bool HairPass::ReadStats(unsigned& references, unsigned& capacity) const
{
    if (!state_ || !state_->tiles) return false;
    capacity = state_->p.capacity;
    return GRenderDevice->ReadBuffer(*state_->tiles, &references, sizeof(references));
}
} // namespace Aurora
