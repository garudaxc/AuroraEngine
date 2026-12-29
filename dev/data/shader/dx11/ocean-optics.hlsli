// Helpers shared by the quality and performance sea-surface paths.
// All colors are radiance. The environment atlas contains neither cloud nor sun disc.
static const float OceanInvPi = 0.31830988618;

float3 OceanUnit(float3 v)
{
    return v * rsqrt(max(dot(v,v), 1e-12));
}

// Sea-level IOR 1.333. Apply once to the direct and indirect paths separately.
float OceanFresnel(float cosine)
{
    float x = 1.0 - saturate(cosine);
    return 0.02037 + 0.97963 * x*x*x*x*x;
}

float2 CloudUv(float3 dir)
{
    float2 xy = dot(dir.xy,dir.xy) > 1e-10 ? dir.xy : float2(1,0);
    return float2(atan2(xy.y,xy.x) * (0.5*OceanInvPi) + 0.5, asin(saturate(dir.z)) * (2.0*OceanInvPi));
}

float3 OceanSky(float3 reflection, float3 sun, float width, bool fast, out float sunT)
{
    float rough = sqrt(width);
    float3 sky = SampleSpecularEnvironment(reflection,rough);
    sunT = 1.0;
    [branch] if (OceanSun.w > 0.5)
    {
        // Match physical-sky.ps.hlsl. Cloud RGB is premultiplied, alpha is transmittance.
        sunT = saturate(CloudMap.SampleLevel(CloudSampler,CloudUv(sun),0).a);
        [branch] if (!fast)
        {
            // CloudBake is single-level. Integrate a small, wind-independent angular
            // footprint. Keep the wrap seam and the compressed zenith continuous.
            float2 uv = CloudUv(reflection);
            float angle = min(0.095, width * 0.8);
            float2 r = angle * OceanInvPi * float2(0.5/max(length(reflection.xy),0.20),2.0);
            float4 cloud = CloudMap.SampleLevel(CloudSampler,uv,0) * 0.32;
            float2 a = r * float2(0.86,0.5);
            float2 b = r * float2(-0.5,0.86);
            cloud += 0.17 * (CloudMap.SampleLevel(CloudSampler,uv+a,0) + CloudMap.SampleLevel(CloudSampler,uv-a,0)
                          + CloudMap.SampleLevel(CloudSampler,uv+b,0) + CloudMap.SampleLevel(CloudSampler,uv-b,0));
            sky = cloud.rgb + saturate(cloud.a)*sky;
        }
    }
    return sky;
}

// Anisotropic GGX slope distribution and height-correlated Smith masking.
// In the wind basis, the product of both widths stays alphaSq when stretched.
float OceanGlitter(float3 n, float3 v, float3 l, float2 wind, float alphaSq, bool fast)
{
    float3 h = OceanUnit(l + v);
    float nv = max(0.001, dot(n,v));
    float nl = saturate(dot(n,l));
    float nh = saturate(dot(n,h));
    float spread = max(0.0, 1.0 - nh*nh);
    [branch] if (!fast)
    {
        float3 along = OceanUnit(float3(wind, -dot(wind,n.xy)/max(0.1,n.z)));
        float2 ht = float2(dot(h,along),dot(h,cross(n,along)));
        spread = dot(ht*ht,float2(1.0/1.29,1.29));
    }
    float d = spread + alphaSq * nh*nh;
    float distribution = OceanInvPi * alphaSq / max(d*d,1e-9);
    float lambdaV = nl * sqrt(nv*nv*(1.0-alphaSq)+alphaSq);
    float lambdaL = nv * sqrt(nl*nl*(1.0-alphaSq)+alphaSq);
    return distribution * (0.5*nl/max(lambdaV+lambdaL,1e-6)) * OceanFresnel(dot(v,h));
}

float3 OceanWater(float3 skyIrradiance, float3 sunlight, float3 l, float3 v, float3 n,
                  float elevation, float steepness, float crest, bool fast)
{
    // Effective optical depth along the path through a clear, deep wave.
    // Its red channel saturates first. The blue-green return is lit from above.
    float nl = saturate(dot(n,l));
    float light = lerp(saturate(l.z), nl, 0.34);
    float depth = 1.15 - elevation * 0.30;
    float3 inWater = float3(0.012,0.117,0.212);
    float3 scatter = inWater * (skyIrradiance + sunlight * (light*OceanInvPi));
    float3 water = scatter * (0.88 + 0.25*elevation);
    [branch] if (!fast)
    {
        float3 opticalT = exp2(-float3(5.8,1.18,0.60) * depth);
        water *= (1.0 - opticalT) * float3(1.0,1.36,1.53);
        // A crest seen against the sun is thin enough for forward scattering.
        // Use the broad slope, not the fine normal, to localize the bright rim.
        float forward = saturate(0.5 + 0.5*dot(l,-v));
        float edge = smoothstep(0.04,0.38,steepness);
        float thin = crest * (0.14 + 0.86*edge);
        float phase = forward*forward*forward*forward * (1.0 - 0.80*saturate(dot(n,v)));
        water += thin * phase * (sunlight * float3(0.009,0.155,0.119) * opticalT
                              + skyIrradiance * float3(0.008,0.10,0.095));
    }
    return max(0.0,water);
}

float3 OceanAir(float3 color, float3 ray, float distanceToGrid, float geometryWeight)
{
    // Solve the near root on the same 6360 km sphere as atmosphere-common.hlsli.
    // Keep height factored to preserve centimetres of clearance at low viewpoints.
    const float radius = 6360000.0;
    float h = max(OceanEnergy.w,0.0);
    float b = max(0.0, -ray.z * (radius + h));
    float c = h * (2.0*radius+h);
    float seaDistance = c / max(b+sqrt(max(0.0,b*b-c)),1e-3);
    float distanceM = lerp(seaDistance,distanceToGrid,geometryWeight);
    float tail = distanceM;
    [branch] if (AtmosphereGrid.x > 0.0)
    {
        color = AtmoAerial(color,ray*distanceM);
        tail -= rcp(max(AtmosphereGrid.w,1e-10));
    }
    // Beyond the last aerial slice apply only the residual air column. Its
    // in-scattering approaches the clear sky just above the tangent.
    [branch] if (tail > 0.0)
    {
        float3 horizon = SampleSpecularEnvironment(OceanUnit(float3(ray.xy,0.036)),0.055);
        float3 transmittance = exp2(-tail * float3(1.53e-5,2.67e-5,5.50e-5));
        color = lerp(horizon,color,transmittance);
    }
    return color;
}
