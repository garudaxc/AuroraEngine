#define GA_PHYSICAL_SKY 1
#include "environment.hlsli"

cbuffer ViewParams_OceanLight : register(b2)
{
    float4 OceanSun;     // direction towards the light, cloud map present
    float4 OceanEnergy;  // incident solar irradiance before atmosphere, eye height above sea (m)
    float4 OceanState;   // simulation time mod 4096, preset, performance path, detail amplitude
    float4 OceanLook;    // unit wind direction, debug mode, profiling probe
    float4 FoamWindow;   // world XY centre, reciprocal extent, reciprocal resolution
};
Texture2D Surface0 : register(t0);
Texture2D Surface1 : register(t1);
Texture2D Surface2 : register(t2);
Texture2D OceanDetail : register(t3);
Texture2D FoamTile : register(t4);
Texture2D CloudMap : register(t5);
SamplerState OceanSampler : register(s0);
SamplerState CloudSampler : register(s2);

#include "ocean-optics.hlsli"

struct OceanPixel
{
    float4 position : SV_POSITION;
    float3 relative : TEXCOORD0;
    float2 oceanXY : TEXCOORD1;
    float4 wave : TEXCOORD2;
};

// Integrate the longer dimension of a grazing pixel in two halves. Each tap
// filters slopes, their second moment and foam coverage at exactly the same LOD.
float4 FilterBand(Texture2D field, float2 p, float2 major, float2 minor, float period, bool split, bool fast)
{
    float2 uv = p / period + (fast ? 0.5/128.0 : 0.5/256.0);
    // The performance branch is uniform for the entire draw. Native gradients
    // are exactly the two axes used for the single unsplit tap on this path.
    [branch] if (fast) return field.Sample(OceanSampler,uv);
    float2 a = major / period;
    float2 b = minor / period;
    [branch] if (split && !fast)
    {
        return 0.5 * (field.SampleGrad(OceanSampler,uv-0.25*a,0.5*a,b)
                    + field.SampleGrad(OceanSampler,uv+0.25*a,0.5*a,b));
    }
    return field.SampleGrad(OceanSampler,uv,a,b);
}

float SubpixelVariance(float4 band, float weight)
{
    return max(0.0,band.w-dot(band.xy,band.xy)*(weight*weight));
}

// White water is carried by the displaced mesh. The history stores a small
// relative flow offset in metres so the two scales of erosion follow the wake.
float2 FoamCover(float4 history, float weight, float farCover, float2 p,
                 float2 across, float2 wind, float footprint, bool fast)
{
    float2 parcel = p - history.zw * weight;
    float2 st = float2(dot(parcel,across),dot(parcel,wind));
    // A much larger curl pattern bends adjacent streaks differently and
    // varies the erosion across the wake. It cannot create foam in dry cells.
    float island = 0.0;
    float pores = 0.0;
    [branch] if (!fast)
    {
        float4 eddy = OceanDetail.SampleLevel(OceanSampler,parcel/73.0,2.0)-0.5;
        // Keep the finest pores off the coarse warp to prevent long
        // brush-like stretches on a strongly compressed face.
        float4 bubbles = OceanDetail.Sample(OceanSampler,(p-0.48*weight*history.zw)*0.71);
        pores = 0.95*(bubbles.a-0.486)+0.56*(bubbles.b-0.352);
        st += float2(0.56*eddy.a,0.78*eddy.g);
        island = eddy.a;
    }
    float4 web = OceanDetail.Sample(OceanSampler,st*float2(0.127,0.092));
    float2 rotated = float2(0.8*st.x+0.6*st.y,0.8*st.y-0.6*st.x);
    float2 uv = rotated*float2(0.415,0.48);
    float2 gradX = ddx(uv), gradY = ddy(uv);
    float4 cells = web;
    [branch] if (!fast)
        cells = OceanDetail.SampleGrad(OceanSampler,uv+(web.rg-0.5)*0.058,gradX,gradY);

    // A dense lip resists erosion. The trailing layer breaks into islands
    // first, then into thin filaments as its coverage falls.
    float patchiness = dot(float2(web.a,cells.a)-0.5,float2(0.77,0.71));
    float mesh = dot(float2(web.b,cells.b)-0.36,float2(0.39,0.60));
    float lip = history.r;
    float tail = history.g;
    float active = smoothstep(0.065,0.87,lip*0.77+(patchiness+mesh+0.48*island+pores)*min(1.0,lip*4.7));
    active *= saturate(0.65+0.34*cells.b+0.36*pores);
    float strands = smoothstep(0.10,0.60,0.53*tail+(patchiness+mesh+0.85*island+0.75*pores)*min(1.0,tail*4.0));
    float residue = saturate(2.35*tail)*strands*(0.105+0.45*cells.b+0.27*web.b);
    float2 filtered = float2(0.56*lip,0.21*tail);
    float2 layers = lerp(float2(active,residue),filtered,smoothstep(0.18,0.72,footprint));
    return lerp(float2(farCover,0.0),layers,weight);
}

float4 Main(OceanPixel input) : SV_TARGET
{
    [branch] if (OceanLook.w == 1.0) return float4(0.012,0.10,0.17,1.0);
    float3 ray = OceanUnit(input.relative);
    float3 v = -ray;
    float3 l = OceanUnit(OceanSun.xyz);
    float2 wind = OceanLook.xy;
    float2 across = float2(wind.y,-wind.x);
    float2 p = input.oceanXY;
    float2 dx = ddx(p);
    float2 dy = ddy(p);
    bool xLongest = dot(dx,dx) > dot(dy,dy);
    float2 major = xLongest ? dx : dy;
    float2 minor = xLongest ? dy : dx;
    float footprint = length(major);
    bool split = dot(major,major) > 4.0*dot(minor,minor);
    bool fast = OceanState.z > 0.5;
    float geometry = saturate(input.wave.y);
    float4 swell = FilterBand(Surface0,p,major,minor,1536.0,split,fast);
    float4 sea = FilterBand(Surface1,p,major,minor,211.0,split,fast);
    float4 shortWaves = 0;
    [branch] if (!fast)
        shortWaves = FilterBand(Surface2,p,major,minor,29.0,split,false);

    float2 slope = geometry * (swell.xy + sea.xy + shortWaves.xy);
    float broadSteepness = length(slope);
    float variance = SubpixelVariance(swell,geometry) + SubpixelVariance(sea,geometry)
                   + SubpixelVariance(shortWaves,geometry);

    // Integral texture periods in 4096 s avoid a jump at the time origin.
    // These two moving patterns supply the optical small-wave normal.
    float phase = OceanState.x * (1.0/4096.0);
    float2 windXY = float2(dot(p,across),dot(p,wind));
    float2 uv0 = windXY * float2(0.17,0.119) + phase*float2(13,-109);
    float2 uv1 = float2(0.8*windXY.x+0.6*windXY.y,0.8*windXY.y-0.6*windXY.x) * 0.44
               + phase*float2(-141,-301);
    float4 detail = OceanDetail.Sample(OceanSampler,uv0);
    float4 fine = detail;
    float2 fineDx = ddx(uv1);
    float2 fineDy = ddy(uv1);
    [branch] if (!fast)
        fine = OceanDetail.SampleGrad(OceanSampler,uv1,fineDx,fineDy);
    float2 small = 2.0*detail.rg-1.0;
    float2 micro = 2.0*fine.rg-1.0;
    [branch] if (!fast)
        small += 0.55 * float2(0.8*micro.x-0.6*micro.y,0.6*micro.x+0.8*micro.y);

    float preset = OceanState.y;
    float strength = preset < 0.5 ? 0.042 : (preset < 1.5 ? 0.065 : (preset < 2.5 ? 0.112 : 0.152));
    float amp = strength * OceanState.w * (fast ? 1.48 : 1.0);
    float resolved = geometry * (1.0-smoothstep(0.08,0.48,footprint));
    slope += (small.x*across + 1.18*small.y*wind) * (amp*resolved);
    float2 layers = 0;
    [branch] if (OceanLook.w != 4.0)
    {
        float2 tile = (p-FoamWindow.xy)*FoamWindow.z;
        // Fade continuously with the camera rather than in 16 m anchor jumps.
        // Guard the periodic sampler even for extreme horizontal displacements.
        float blend = 1.0-smoothstep(0.30,0.44,length(input.relative.xy)*FoamWindow.z);
        blend *= 1.0-smoothstep(0.47,0.50,max(abs(tile.x),abs(tile.y)));
        float4 history = FoamTile.Sample(OceanSampler,tile+0.5);
        float farCover = saturate(0.05*swell.z+0.38*sea.z+0.05*shortWaves.z);
        layers = FoamCover(history,blend,farCover,p,across,wind,footprint,fast);
    }
    float foam = layers.x+(1.0-layers.x)*layers.y;
    // RMS per detail axis is 0.30. Transfer its missing energy, including
    // sub-texel filtering, to the BRDF rather than adding the same band twice.
    float microResolved = resolved * (1.0-smoothstep(0.012,0.18,footprint));
    variance += (fast ? 0.21 : 0.28) * amp*amp * (1.0-microResolved*microResolved);
    float2 sx = ddx(slope);
    float2 sy = ddy(slope);
    float pixelVariance = min(0.030, (dot(sx,sx)+dot(sy,sy)) * (1.0/12.0));
    float tailRms = 0.013 + strength * (fast ? 0.30 : 0.14);
    float alphaSq = clamp(tailRms*tailRms + 0.62*variance + pixelVariance,0.00022,0.125);

    float3 n = normalize(float3(-slope,1.0));
    float nv = dot(n,v);
    // Keep grazing normals in the visible hemisphere. Do not reflect the
    // synthetic ground of the physical atmosphere into leeward wave faces.
    n = OceanUnit(n + v*max(0.0,0.015-nv));
    float3 r = reflect(ray,n);
    float skyVisibility = smoothstep(-0.20,0.055,r.z);
    r = OceanUnit(float3(r.xy,max(0.045,r.z)));
    float cloudT;
    float3 sky = OceanSky(r,l,sqrt(alphaSq),fast || OceanLook.w == 3.0,cloudT);
    float3 irradiance = SampleDiffuseEnvironment(float3(0,0,1));
    float3 sunlight = OceanEnergy.rgb * AtmosphereSunTransmittance() * cloudT * smoothstep(-0.005,0.01,l.z);

    float3 glint = sunlight * OceanGlitter(n,v,l,wind,alphaSq,fast);
    // Bound isolated sub-pixel peaks in linear HDR, preserving their hue.
    glint /= 1.0 + (1.0/56.0)*max(glint.x,max(glint.y,glint.z));
    float scale = preset < 0.5 ? 0.50 : (preset < 1.5 ? 0.92 : (preset < 2.5 ? 1.08 : 2.24));
    float elevation = clamp(input.wave.x / scale,-1.0,1.0);
    float crest = smoothstep(0.10,0.88,elevation) * saturate(input.wave.x*2.3);
    float3 body = OceanWater(irradiance,sunlight,l,v,n,elevation,broadSteepness,crest,fast);
    float viewCos = saturate(dot(n,v));
    float fresnel = OceanFresnel(sqrt(viewCos*viewCos + 0.78*alphaSq));
    float3 water = lerp(body,sky,fresnel * skyVisibility) + glint;
    float3 foamLight = (irradiance + sunlight*(OceanInvPi*saturate(dot(l,n)))) * float3(0.79,0.84,0.84);
    float3 color = lerp(water,foamLight,foam);

    [branch] if (OceanLook.z > 0.5)
    {
        if (OceanLook.z < 1.5) color = (0.5+0.5*elevation).xxx;
        else if (OceanLook.z < 2.5) color = 0.5+0.5*n;
        else if (OceanLook.z < 3.5) color = float3(layers.x,layers.y,layers.y);
        else if (OceanLook.z < 4.5) color = geometry*(0.52 + 0.46*cos(input.wave.z*2.4+float3(0,2,4)));
        else color = glint*(1.0-foam);
    }
    else
    {
        // In the performance path the first metres only have a tiny optical
        // depth. Avoid four 3D-atlas fetches over the near part of the screen.
        // Fade in the physical solution smoothly before reaching the far sea.
        float distanceM = length(input.relative);
        [branch] if (!fast || distanceM > 75.0)
        {
            float3 aerial = OceanAir(color,ray,distanceM,geometry);
            color = lerp(color,aerial,fast ? smoothstep(75.0,150.0,distanceM) : 1.0);
        }
    }
    return float4(clamp(color,0.0,65000.0),1.0);
}
