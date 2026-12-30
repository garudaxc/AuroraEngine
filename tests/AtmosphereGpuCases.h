#pragma once

#include "Core/CmdSystem.h"
#include "Render/Environment/AtmosphereLayout.h"
#include "Render/Environment/CloudBake.h"
#include "Render/Lighting/DiffuseSphericalHarmonics.h"
#include "Render/Environment/PhysicalSky.h"
#include "Render/RHI/RhiDebug.h"
#include "Render/Pipeline/SceneRenderExtractor.h"

#include <cmath>
#include <iostream>
#include <vector>

namespace AtmosphereGpuCases
{
using namespace Aurora;

inline bool Fail(const std::string& message)
{
    std::cerr << "AtmosphereGpuCases: " << message << '\n';
    return false;
}

struct Raw
{
    unsigned width = 0, height = 0;
    std::vector<std::uint16_t> values;
    bool Read(Texture* texture)
    {
        if (!texture || texture->GetDesc().nFormat != Surface::FMT_A16B16G16R16F) return false;
        width = texture->GetDesc().nWidth;
        height = texture->GetDesc().nHeight;
        values.resize(size_t(width)*height*4);
        return GRenderDevice->ReadTexture2D(*texture,values.data(),values.size()*sizeof(std::uint16_t));
    }
    float Channel(unsigned x, unsigned y, unsigned channel) const
    {
        return HalfToFloat(values.at((size_t(y)*width+x)*4+channel));
    }
    Vector3f Rgb(unsigned x, unsigned y) const
    {
        return {Channel(x,y,0),Channel(x,y,1),Channel(x,y,2)};
    }
};

inline bool VerifySky(PhysicalSky& sky, bool low)
{
    const AtmosphereLayout layout(low);
    Raw atlas, aerial;
    if (!atlas.Read(sky.EnvironmentAtlas()) || !aerial.Read(sky.Aerial()) ||
        atlas.width!=layout.AtlasWidth() || atlas.height!=layout.AtlasHeight() ||
        aerial.width!=layout.AerialWidth() || aerial.height!=layout.AerialHeight())
        return Fail("Unexpected texture size, format or readback failure.");
    const auto sun = atlas.Rgb(9,0);
    if (!(sun.x>sun.z && sun.x<=1 && sun.z>0 && atlas.Channel(9,0,3)==1))
        return Fail("Daylight solar transmission has incorrect spectral ordering.");
    const unsigned edge = layout.edge;
    DiffuseShProjection reference;
    for (unsigned y=0; y<edge; ++y)
    for (unsigned x=0; x<edge; ++x)
    {
        const float u = (2*x+1)/float(edge)-1, v = (2*y+1)/float(edge)-1;
        const Vector3f dirs[] = {{1,-v,-u},{-1,-v,u},{u,1,v},{u,-1,-v},{u,-v,1},{-u,-v,-1}};
        const double weight = DiffuseShProjection::CubeTexelSolidAngle(x,y,edge);
        for (unsigned face=0; face<6; ++face)
        {
            auto d = dirs[face];
            d.Normalize();
            reference.AddSample(d,atlas.Rgb(face*(edge+2)+x+1,y+2),weight);
        }
    }
    const auto sh = reference.ConvolveLambert();
    const float magnitude = std::sqrt(sh[0].LengthSQ());
    if (!(magnitude > 0.001f)) return Fail("Empty SH input.");
    for (unsigned k=0; k<9; ++k)
    {
        const float err = std::sqrt((sh[k]-atlas.Rgb(k,0)).LengthSQ())/magnitude;
        if (!(err<=0.01f)) return Fail("GPU and CPU Lambert convolution differ for SH"+std::to_string(k));
    }
    for (unsigned level=0; level<layout.levels; ++level)
    {
        const auto n = (edge>>level)+2;
        double luminance = 0;
        for (unsigned y=layout.MipY(level); y<layout.MipY(level)+n; ++y)
        for (unsigned x=0; x<6*n; ++x)
        {
            const auto rgb = atlas.Rgb(x,y);
            if (!(rgb.x>=0 && rgb.y>=0 && rgb.z>=0 && atlas.Channel(x,y,3)==1))
                return Fail("Invalid GGX atlas texel or padding.");
            luminance += rgb.x + rgb.y + rgb.z;
        }
        if (!(std::isfinite(luminance) && luminance>0)) return Fail("Unwritten GGX level.");
    }
    for (unsigned y=0; y<aerial.height/2; ++y)
    for (unsigned x=0; x<aerial.width; ++x)
    for (unsigned c=0; c<3; ++c)
    {
        const float s = aerial.Channel(x,y,c), t = aerial.Channel(x,y+aerial.height/2,c);
        if (!(s>=0 && std::isfinite(s) && t>=0 && t<=1)) return Fail("Invalid aerial perspective.");
        if (x<layout.TileWidth() && y<layout.TileHeight() && (s!=0 || t!=1))
            return Fail("Zero-distance aerial perspective changed the input.");
    }
    if (!(aerial.Channel(aerial.width-2,aerial.height-layout.TileHeight()+1,2)<1))
        return Fail("Far aerial slice has no attenuation.");
    return true;
}

inline bool Check(IShaderAssetLibrary& assets)
{
    // Use an isolated scene so the world, camera and original lighting tests
    // keep their initial conditions. No model, application or timer dependency.
    Scene scene;
    auto& view = scene.CreateNode("Camera");
    auto& camera = view.AddComponent<CameraComponent>();
    camera.isPrimary_ = true;
    view.SetWorldPosition({0,-4,2});
    view.LookAt({0,0,1});
    auto& sun = scene.CreateNode("Sun").AddComponent<LightComponent>();
    sun.lightType_ = LightType::Directional;
    sun.intensity_ = 3.0f;
    auto& env = scene.CreateNode("Environment").AddComponent<EnvironmentComponent>();
    env.mode_ = SceneEnvironmentMode::PhysicalSky;
    auto& post = scene.CreateNode("Fx").AddComponent<PostProcessComponent>();
    PhysicalSky sky;
    std::string error;
    const auto prepare = [&]() {
        auto frame = ExtractRenderScene(scene,16.0f/9.0f);
        ResolveViewLights(scene,frame,post,true);
        if (!sky.Prepare(assets,frame,true,error) || !sky.Active())
            return Fail("Sky preparation failed: "+error+" "+sky.Stats().dump());
        return GRenderDevice->FinishFrame() || Fail("Cannot finish sky dispatch.");
    };
    auto& vars = GetCommandSystem();
    vars.SetCVarText("r.Atmosphere.Quality","1",CVarSource::Code);
    if (!sun.SetDirectionToLight({0.6f,0,0.8f},error) || !prepare() || !VerifySky(sky,false)) return false;
    const auto revision = sky.LightingRevision();
    if (!prepare() || sky.Stats().at("aerial_rebuilt").get<bool>()) return Fail("Identical view rebaked.");
    for (int i=0; i<5; ++i)
    {
        view.SetWorldPosition({0,-4,3+float(i)});
        if (!prepare() || !sky.Stats().at("aerial_rebuilt").get<bool>() || sky.LightingRevision()!=revision)
            return Fail("Moving the camera failed to isolate aerial and lighting lifetimes.");
    }
    if (sky.Stats().at("camera_texture_allocations").get<unsigned>()>4)
        return Fail("Camera LUT pool unbounded.");
    vars.SetCVarText("r.Atmosphere.Quality","0",CVarSource::Code);
    if (!prepare() || !VerifySky(sky,true)) return false;
    const auto before = sky.LightingRevision();
    vars.SetCVarText("r.Atmosphere.AerialSteps","6",CVarSource::Code);
    if (!prepare() || sky.LightingRevision()!=before || !sky.Stats().at("aerial_rebuilt").get<bool>())
        return Fail("Aerial-only sample change did not isolate the camera volume.");
    vars.SetCVarText("r.Atmosphere.SkyWidth","80",CVarSource::Code);
    vars.SetCVarText("r.Atmosphere.ViewSteps","24",CVarSource::Code);
    vars.SetCVarText("r.Atmosphere.SpecularSamples","32",CVarSource::Code);
    if (!prepare() || sky.LightingRevision()!=before+1 || sky.SkyView()->GetDesc().nWidth!=80 ||
        sky.SkyView()->GetDesc().nHeight!=45 || sky.Stats().at("specular_samples")!=32)
        return Fail("Sky size and sample overrides did not invalidate the lighting tables.");
    env.clouds_.enabled = true;
    RegisterCloudCVars();
    vars.SetCVarText("r.Clouds.Width","128",CVarSource::Code);
    vars.SetCVarText("r.Clouds.ViewSteps","16",CVarSource::Code);
    vars.SetCVarText("r.Clouds.ShadowSteps","3",CVarSource::Code);
    CloudBake clouds;
    const auto bake = [&]() {
        auto frame = ExtractRenderScene(scene,16.0f/9.0f);
        ResolveViewLights(scene,frame,post,true);
        clouds.Prepare(assets,frame,sky);
        return GRenderDevice->FinishFrame() && clouds.Map();
    };
    Raw map;
    if (!bake() || !map.Read(clouds.Map()) || map.width!=128 || map.height!=32 ||
        !bake() || clouds.Stats().at("bake_count")!=1)
        return Fail("Cloud map size or cache mismatch.");
    vars.SetCVarText("r.Clouds.ShadowSteps","4",CVarSource::Code);
    if (!bake() || clouds.Stats().at("bake_count")!=2 || clouds.Stats().at("shadow_steps")!=4)
        return Fail("Cloud sample change did not invalidate the bake.");
    env.clouds_.enabled = false;
    vars.SetCVarText("r.Clouds.Width","0",CVarSource::Code);
    vars.SetCVarText("r.Clouds.ViewSteps","0",CVarSource::Code);
    vars.SetCVarText("r.Clouds.ShadowSteps","0",CVarSource::Code);
    vars.SetCVarText("r.Atmosphere.SkyWidth","0",CVarSource::Code);
    vars.SetCVarText("r.Atmosphere.ViewSteps","48",CVarSource::Code);
    vars.SetCVarText("r.Atmosphere.AerialSteps","12",CVarSource::Code);
    vars.SetCVarText("r.Atmosphere.SpecularSamples","128",CVarSource::Code);
    if (!sun.SetDirectionToLight({1,0,-0.2f},error) || !prepare()) return false;
    Raw night;
    if (!night.Read(sky.EnvironmentAtlas()) || night.Rgb(9,0).LengthSQ()!=0 || night.Channel(9,0,3)!=0)
        return Fail("Earth did not occlude the sun.");
    vars.SetCVarText("r.Atmosphere.Quality","1",CVarSource::Code);
    std::cout << "Verified atmosphere SH, all GGX levels, aerial perspective and solar occlusion.\n";
    return true;
}
} // namespace AtmosphereGpuCases
