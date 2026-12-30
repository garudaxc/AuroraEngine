#include "Core/stdheader.h"
#include "Render/Ocean/OceanRenderer.h"
#include "Core/CmdSystem.h"
#include "Render/Common/GridPatch.h"
#include "Render/Ocean/OceanWaves.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Render/Environment/StudioEnvironment.h"
#include "Resource/Ktx2Loader.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Aurora
{
namespace
{
struct OceanOptions
{
    CVar<bool> enabled{"r.Ocean.Enabled", true, CVarFlags::Engine, "Render enabled ocean components."};
    CVar<int> performance{"r.Ocean.Performance", -1, CVarFlags::Engine, {-1,1},
        "Ocean profile override (-1 component, 0 full, 1 performance)."};
    CVar<bool> skipBloom{"r.Ocean.PerformanceSkipBloom", false, CVarFlags::Engine,
        "Skip view bloom while drawing a performance ocean (mobile demo)."};
    CVar<int> probe{"r.Ocean.Probe", 0, CVarFlags::Engine, {0,5},
        "Ocean profiling: 0 normal, 1 frozen flat color, 2 coarse grid, 3 no reflected cloud, 4 no foam shading, 5 frozen lit."};
    CVar<int> debug{"r.Ocean.Debug", 0, CVarFlags::Engine, {0,5},
        "Ocean view: 0 lit, 1 elevation, 2 slope, 3 foam, 4 mesh LOD, 5 sun glitter."};
};

OceanOptions& Options()
{
    static OceanOptions options;
    return options;
}

bool Performance(const OceanComponent& component)
{
    int mode = Options().performance.Get();
    if (mode < 0) mode = component.performance_;
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
    return mode != 0;
#else
    return mode == 1;
#endif
}

constexpr unsigned Levels = 16;
constexpr unsigned MaxPatches = 16 + 12 * (Levels - 1);
struct Patch { float x, y, width, level; };
} // namespace

void RegisterOceanCVars() { Options(); }

struct OceanRenderer::State
{
    OceanWaves waves;
    std::unique_ptr<Texture> detail;
    std::unique_ptr<CGPUGeometryBuffer> mesh;
    std::unique_ptr<GPUBuffer> instances;
    CVertexFactory layout;
    ShaderProgram program;
    ShaderProgram::Parameters view, material, draw;
    bool performance = false, detailLoaded = false;
    int preset = 0;
    double time = 0;
    unsigned grid = 0, count = 0, levels = 0;

    bool Create(IShaderAssetLibrary& assets, const std::filesystem::path& path, std::string& error)
    {
        const auto asset = assets.Load("ocean-forward", error);
        if (!asset || !program.Create(asset, error)) return false;
        layout.AddVertexLayout({Vertex::TYPE_FLOAT2,Vertex::USAGE_TEXCOORD,0,0,0});
        layout.AddVertexLayout({Vertex::TYPE_FLOAT4,Vertex::USAGE_TEXCOORD,1,1,1});
        layout.mStride = 2 * sizeof(float);
        layout.mInstanceStride = sizeof(Patch);
        GPUBufferDesc desc{};
        desc.byteSize = MaxPatches * sizeof(Patch);
        desc.elementStride = sizeof(Patch);
        desc.usage = GPUBufferUsage::Dynamic;
        desc.bindFlags = GPU_BUFFER_BIND_VERTEX;
        instances = GRenderDevice->CreateBuffer(desc, nullptr);
        if (!instances || !program.Prepare(layout))
        {
            error = "Failed to prepare ocean patch layout.";
            return false;
        }
        if (!path.empty())
        {
            detail = LoadKtx2Texture(path, error);
            detailLoaded = !!detail;
        }
        else
        {
            // Other engine hosts can opt into the wave simulation without sample assets.
            Texture::Desc texture{};
            texture.nWidth = texture.nHeight = texture.nDepth = texture.nMipLevels = 1;
            texture.nFormat = Surface::FMT_R8G8B8A8;
            texture.nUsage = Surface::USAGE_DEFAULT;
            const unsigned char neutral[] = {128,128,92,128};
            detail = GRenderDevice->CreateTexture2D(texture,{neutral,4,4});
        }
        if (!detail)
        {
            if (error.empty()) error = "Missing ocean detail texture.";
            return false;
        }
        view = program.MakeParameters(ShaderScope::View);
        material = program.MakeParameters(ShaderScope::Material);
        draw = program.MakeParameters(ShaderScope::Draw);
        const auto sampler = [&](const char* name, const SamplerDesc& desc) {
            return material.SetSampler(program.FindShaderResource(ShaderValueType::Sampler,name), &desc);
        };
        const SamplerDesc wrap{};
        const SamplerDesc sky{TextureFilter::Linear,TextureAddress::Wrap,TextureAddress::Clamp,TextureAddress::Clamp};
        if (!sampler("OceanSampler",wrap) || !sampler("OceanVertexSampler",wrap) || !sampler("CloudSampler",sky))
        {
            error = "Ocean shader sampler layout mismatch.";
            return false;
        }
        return true;
    }

    bool Patches(const ExtractedCamera& camera, float h, std::string& error)
    {
        const unsigned cells = (performance || Options().probe.Get() == 2) ? 16u : 32u;
        if (!mesh || grid != cells)
        {
            mesh = CreateGridPatch(cells);
            if (!mesh) { error = "Failed to allocate ocean grid."; return false; }
            grid = cells;
        }

        // Ring i covers [w,2w] in Chebyshev distance. Keep the origin and the
        // 2:1 transition identical for neighboring patches including corners.
        const float width = std::max(3.0f, std::abs(h) * 0.14f);
        const float horizon = std::sqrt(std::max(h,0.1f) * (12720000.0f + std::max(h,0.1f)));
        count = levels = 0;
        std::array<Patch,MaxPatches> patches{};
        for (float w = width; levels < Levels; w *= 2)
        {
            const unsigned level = levels++;
            for (int y = -2; y < 2; ++y)
            for (int x = -2; x < 2; ++x)
            {
                if (level && x >= -1 && x < 1 && y >= -1 && y < 1) continue;
                // Only reject blocks completely outside a side plane. Include
                // horizontal choppiness, curvature and a conservative crest margin.
                const float cx = (x+0.5f)*w, cy = (y+0.5f)*w;
                const auto outside = [&](const Vector3f& p) {
                    const float radius = (std::abs(p.x)+std::abs(p.y))*(0.5f*w+32.0f)
                        + std::abs(p.z)*(32.0f+w*w/1500000.0f);
                    return p.x*cx + p.y*cy - p.z*h < -radius;
                };
                const auto side = camera.right * camera.proj._11;
                if (outside(camera.forward+side) || outside(camera.forward-side)) continue;
                patches[count++] = {float(x)*w,float(y)*w,w,float(level)};
            }
            if (2*w >= horizon) break;
        }
        if (count && !GRenderDevice->UpdateBuffer(*instances, patches.data(), sizeof(patches)))
        {
            error = "Failed to upload ocean grid instances.";
            return false;
        }
        return true;
    }
};

OceanRenderer::OceanRenderer() = default;
OceanRenderer::~OceanRenderer() = default;
bool OceanRenderer::Enabled() { return Options().enabled.Get(); }
bool OceanRenderer::SkipBloom() const
{
    return state_ && state_->performance && Options().skipBloom.Get();
}
void OceanRenderer::Reset() { state_.reset(); }

bool OceanRenderer::Prepare(IShaderAssetLibrary& assets, const ExtractedRenderScene& scene,
    const std::filesystem::path& path, double time, std::string& error)
{
    if (!state_)
    {
        auto next = std::make_unique<State>();
        if (!next->Create(assets,path,error)) return false;
        state_ = std::move(next);
    }
    auto& s = *state_;
    const auto& ocean = *scene.ocean;
    const float z = scene.environment ? scene.environment->atmosphere_.seaLevelM : 0;
    s.performance = Performance(ocean);
    s.preset = ocean.preset_;
    const int probe = Options().probe.Get();
    s.time = (probe == 1 || probe == 5) ? 0.0 : time;
    return s.Patches(scene.camera,scene.camera.eye.z-z,error) &&
        s.waves.Prepare(assets,ocean,s.performance,s.time,error,scene.camera.eye.x,scene.camera.eye.y);
}

bool OceanRenderer::Draw(const ExtractedRenderScene& scene, const StudioEnvironment& env,
    Texture* clouds, std::string& error)
{
    auto& s = *state_;
    if (!s.count) return true;
    if (!env.BindLighting(s.program,s.view,s.material,error)) return false;
    const auto& c = scene.camera;
    const auto& sea = *scene.ocean;
    const auto& sun = scene.primaryLight;
    const auto l = sun.directionToLight;
    const auto e = sun.color * (scene.hasPrimaryLight ? sun.intensity : 0.0f);
    const float h = c.eye.z - (scene.environment ? scene.environment->atmosphere_.seaLevelM : 0);
    const float a = sea.directionDeg_*0.01745329252f;
    const float fast = s.performance ? 1.0f : 0.0f;
    const auto field = [&](const char* name, const auto& value) {
        return s.view.Set(s.program.Find(ShaderScope::View,name), value);
    };
    const auto texture = [&](const char* name, Texture* t) {
        return t && s.material.SetTexture(s.program.FindShaderResource(ShaderValueType::Texture2D,name),t);
    };
    Matrix4f rotation = c.view;
    rotation._41 = rotation._42 = rotation._43 = 0;
    const unsigned last = s.performance ? 1 : 2;
    if (!field("OceanClip",rotation*c.proj) ||
        !field("OceanCamera",Vector4f(c.eye.x,c.eye.y,h,c.farPlane)) ||
        !field("OceanGrid",Vector4f(float(s.grid),fast,s.performance ? 0.5f/128 : 0.5f/256,0)) ||
        !field("OceanSun",Vector4f(l.x,l.y,l.z,clouds ? 1.0f : 0.0f)) ||
        !field("OceanEnergy",Vector4f(e.x,e.y,e.z,h)) ||
        !field("OceanState",Vector4f(float(std::fmod(s.time,4096.0)),float(s.preset),fast,sea.detail_)) ||
        !field("FoamWindow",s.waves.FoamWindow()) ||
        !field("OceanLook",Vector4f(std::sin(a),std::cos(a),float(Options().debug.Get()),float(Options().probe.Get()))) ||
        !texture("Displacement0",s.waves.Displacement(0)) || !texture("Displacement1",s.waves.Displacement(1)) ||
        !texture("Displacement2",s.waves.Displacement(last)) ||
        !texture("Surface0",s.waves.Surface(0)) || !texture("Surface1",s.waves.Surface(1)) ||
        !texture("Surface2",s.waves.Surface(last)) || !texture("OceanDetail",s.detail.get()) ||
        !texture("FoamTile",s.waves.Foam()) ||
        !texture("CloudMap",clouds ? clouds : s.detail.get()))
    {
        error = "Ocean shader parameters do not match the renderer.";
        return false;
    }
    auto& device = *GRenderDevice;
    device.SetBlendState({});
    device.SetDepthStencilState({true,true,CompareFunc::Less});
    device.SetRasterizerState({true,CullMode::Back,FillMode::Solid});
    RenderOperator op(s.mesh.get(),RenderOperator::PT_TRIANGLELIST,0,0,int32(s.grid*s.grid*6),&s.layout);
    op.InstanceBuffer = s.instances.get();
    op.InstanceCount = s.count;
    op.FirstInstance = 0;
    op.debugName = "Ocean";
    if (!s.program.Draw(op,s.view,s.material,s.draw))
    {
        error = "Ocean draw failed.";
        return false;
    }
    return true;
}

nlohmann::json OceanRenderer::Stats() const
{
    if (!state_) return {{"active",false}};
    const auto& s = *state_;
    return {{"active",true},{"performance",s.performance},{"preset",s.preset},{"time_s",s.time},
        {"patches",s.count},{"levels",s.levels},{"grid",s.grid},{"triangles",s.count*s.grid*s.grid*2},
        {"detail_loaded",s.detailLoaded},{"debug",Options().debug.Get()},{"probe",Options().probe.Get()},
        {"skip_bloom",SkipBloom()},
        {"waves",s.waves.Stats()}};
}
} // namespace Aurora
