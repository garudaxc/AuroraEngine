#include "Core/stdheader.h"
#include "Render/Characters/HairPass.h"
#include "Render/Common/FullscreenDraw.h"
#include "Render/Pipeline/SceneFrame.h"
#include "Render/Pipeline/ViewTimings.h"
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
enum Stage { Sim, Deform, Prepare, Clear, Bin, Raster, StageCount };
constexpr const char* Stages[StageCount] = {"hair-sim", "hair-deform", "hair-prepare", "hair-clear", "hair-bin", "hair-raster"};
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

struct Params
{
    Vector4f clipX, clipY, volume, clipW, eye;
    unsigned width, height, tilesX, tilesY;
    unsigned points, stride, capacity, phase;
    float gloss, widthScale, brightness, focal;
    unsigned debug;
    float depthScale, depthBias, pad;
    Pose head, accel;
    float wind;
    unsigned guides, dynamicPose, reserved;
};
static_assert(sizeof(Params) == 256, "Hair compute layout");

// Static groom only. Splat projected fibre area into a 3D density grid, then
// transport light down from the studio softbox, broadening its footprint with
// depth. The same transmittance shades the strands and the receiving surfaces.
Buffer BakeTransmittance(const void* data, Params& params)
{
    constexpr int side = 96, plane = side * side;
    struct Point { float x, y, z, radius, nx, ny, nz, tone; };
    std::vector<Point> pts(params.points);
    std::memcpy(pts.data(), data, pts.size() * sizeof(Point));
    Vector3f lo(pts[0].x, pts[0].y, pts[0].z), hi = lo;
    for (const auto& v : pts)
    {
        lo.x = (std::min)(lo.x,v.x); lo.y = (std::min)(lo.y,v.y); lo.z = (std::min)(lo.z,v.z);
        hi.x = (std::max)(hi.x,v.x); hi.y = (std::max)(hi.y,v.y); hi.z = (std::max)(hi.z,v.z);
    }
    const float extent = (std::max)({hi.x-lo.x,hi.y-lo.y,hi.z-lo.z,0.001f});
    const float scale = (side - 10) / extent;
    const auto origin = (lo+hi)*0.5f - Vector3f(1,1,1)*(0.5f*(side-1)/scale);
    params.volume = {origin.x,origin.y,origin.z,scale};
    std::vector<float> density(plane * side), transmission(plane * side, 1.f);
    for (unsigned i = 1; i < params.points; ++i)
    {
        if (i % params.stride == 0) continue;
        const auto& a = pts[i-1];
        const auto& b = pts[i];
        const auto start = (Vector3f(a.x,a.y,a.z)-origin)*scale;
        const auto d = Vector3f(b.x-a.x,b.y-a.y,b.z-a.z)*scale;
        const float len = std::sqrt(d.LengthSQ());
        const int steps = int(len*2)+1;
        const float weight = (a.radius+b.radius)*scale*len/steps;
        for (int j = 0; j < steps; ++j)
        {
            const auto q = start + d*((j+0.5f)/steps);
            density[int(q.x+.5f)+side*int(q.y+.5f)+plane*int(q.z+.5f)] += weight;
        }
    }
    for (int z = side-2; z > 0; --z)
        for (int y = 1; y < side-1; ++y)
            for (int x = 1; x < side-1; ++x)
            {
                const int i = x+y*side+z*plane;
                const auto* up = &transmission[i+plane];
                float light = .24f*up[0]+.24f*up[1]+.23f*up[side]+.18f*up[side+1]+.055f*(up[-1]+up[-side]);
                transmission[i] = light*std::exp(-.32f*density[i]);
            }
    return GRenderDevice->CreateBuffer({unsigned(transmission.size()*4),4,GPUBufferUsage::Immutable,
        GPU_BUFFER_BIND_SHADER_RESOURCE,GPUBufferViewType::Structured},transmission.data());
}
}

struct HairPass::State
{
    std::array<std::unique_ptr<GPUShaderObject>, StageCount> shaders;
    FullscreenTriangle triangle;
    FullscreenProgram composite;
    ShaderProgram::Parameter layer;
    Buffer constants, world, projected, tiles, references, transmission;
    std::unique_ptr<Texture> rgba;
    Params p{};
    uint64 generation = 0;
    Buffer rest, bindings, neighbours, deformed, states[2];
    std::vector<Vector4f> bindPose;
    struct Step { Pose head, accel; float wind; };
    std::vector<Step> steps;
    Matrix4f previous = Matrix4f::IDENTITY, head = Matrix4f::IDENTITY;
    unsigned current = 0, still = 0, points = 0, stride = 0;

    bool Dispatch(Stage stage, unsigned x, unsigned y,
        std::initializer_list<ComputeBufferBinding> input, std::initializer_list<ComputeRWBufferBinding> output,
        std::string& error, const Texture* depth = nullptr, Texture* image = nullptr, bool inFrame = true)
    {
        const ComputeBufferBinding cb = {0, constants.get()};
        const ComputeTextureBinding z = {2, {depth}};
        const ComputeRWTextureBinding result = {0, image};
        ComputeDispatchDesc d{};
        d.constantBuffers = &cb;
        d.constantCount = 1;
        d.srvBuffers = input.begin();
        d.srvBufferCount = static_cast<uint32>(input.size());
        d.uavBuffers = output.begin();
        d.uavBufferCount = static_cast<uint32>(output.size());
        if (depth) { d.srvTextures = &z; d.srvTextureCount = 1; }
        if (image) { d.uavTextures = &result; d.uavTextureCount = 1; }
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
        if (rgba && tiles && w == p.width && h == p.height) return true;
        p.width = w;
        p.height = h;
        p.tilesX = DivUp(w, TileSize);
        p.tilesY = DivUp(h, TileSize);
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

    bool Draw(const HairPass& options, RenderTarget& color, RenderTarget& depth, const ExtractedCamera& camera,
        ViewTimings& timings, std::string& error)
    {
        if (generation != GRenderDevice->GetDeviceGeneration())
        {
            error = "The hair pass belongs to a different device.";
            return false;
        }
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
        if (p.guides && !Simulate(timings, guides, error)) return false;
        p.debug = options.debugView;
        p.depthScale = camera.proj._33 / camera.proj._34;
        p.depthBias = camera.proj._43;
        p.phase = 0;
        const unsigned groups = DivUp(p.points, 128);
        const unsigned grid = DivUp(1 + p.tilesX * p.tilesY, 128);
        timings.Switch(ViewTimings::HairPrepare);
        if (!Dispatch(Prepare, groups, 1, {{0, (p.dynamicPose || guides) ? deformed.get() : world.get()},{4,transmission.get()}}, {{0, projected.get()}}, error)) return false;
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
        if (!Dispatch(Raster, p.tilesX, p.tilesY, {{0, projected.get()}, {1, tiles.get()}, {3, references.get()}, {4,transmission.get()}},
                {}, error, &depth, rgba.get())) return false;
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
    s->transmission = BakeTransmittance(points, s->p);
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
    if (!upload || !s->layer || !s->references || !s->projected || !s->world || !s->constants || !s->transmission)
    {
        error = "Could not allocate the hair groom buffers or bind HairLayer.";
        return false;
    }
    s->p.phase = 1;
    if (!s->Dispatch(Prepare, DivUp(n, 128), 1, {{0, upload.get()},{4,s->transmission.get()}}, {{0, s->world.get()}},
            error, nullptr, nullptr, false)) return false;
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
    view.linearPass = [this](RenderTarget& color, RenderTarget& depth, const ExtractedCamera& camera,
        ViewTimings& timings, std::string& error) {
        if (!state_) { error = "Hair pass was not initialized."; return false; }
        return state_->Draw(*this, color, depth, camera, timings, error);
    };
}

bool HairPass::ReadStats(unsigned& references, unsigned& capacity) const
{
    if (!state_ || !state_->tiles) return false;
    capacity = state_->p.capacity;
    return GRenderDevice->ReadBuffer(*state_->tiles, &references, sizeof(references));
}
} // namespace Aurora
