cbuffer ViewParams_Ocean : register(b0)
{
    float4x4 OceanClip;   // eye-relative view projection
    float4 OceanCamera;   // world xy, height above sea level, far clip
    float4 OceanGrid;     // cells per patch, performance, half-texel, reserved
};

Texture2D Displacement0 : register(t0);
Texture2D Displacement1 : register(t1);
Texture2D Displacement2 : register(t2);
SamplerState OceanVertexSampler : register(s0);

struct OceanVertex
{
    float4 position : SV_POSITION;
    float3 relative : TEXCOORD0;
    float2 oceanXY : TEXCOORD1;
    float4 wave : TEXCOORD2;
};

OceanVertex Main(float2 grid : TEXCOORD0, float4 tile : TEXCOORD1)
{
    float2 xy = tile.xy + grid * tile.z;
    float cell = tile.z / OceanGrid.x;
    // Collapse odd vertices onto the next grid before sampling displacements.
    float transition = smoothstep(1.52,1.94,max(abs(xy.x),abs(xy.y))/tile.z);
    xy -= frac(grid * (0.5*OceanGrid.x)) * (2*cell*transition);
    float2 p = OceanCamera.xy + xy;
    float radius = length(xy);
    float spacing = cell * (1+transition);
    float3 disp = 0;
    float weight = 1-smoothstep(720.0,2200.0,radius);
    [branch] if (weight>0)
    {
        disp = Displacement0.SampleLevel(OceanVertexSampler,p/1536.0+OceanGrid.z,0).xyz;
        disp += Displacement1.SampleLevel(OceanVertexSampler,p/211.0+OceanGrid.z,0).xyz
              * (1-smoothstep(1.6,7.0,spacing));
        [branch] if (OceanGrid.y<0.5 && spacing<1.0)
            disp += Displacement2.SampleLevel(OceanVertexSampler,p/29.0+OceanGrid.z,0).xyz
                  * (1-smoothstep(0.12,1.0,spacing));
        disp *= weight;
    }

    // Extend to the same tangent as the physical sky. Compress only the
    // projection distance past the last geometric ring, never the optical path.
    float h = max(0.10,OceanCamera.z);
    float horizon = sqrt(h * (12720000.0+h));
    float dist = min(radius,horizon);
    float3 relative = float3(xy * (dist/max(radius,0.0001)), -h - dist*dist/12720000.0) + disp;
    float projectionScale = min(1.0,OceanCamera.w*0.94 / max(length(relative),0.01));
    OceanVertex o;
    // The sky-view LUT filters across the ground tangent. Cover that narrow
    // transition at the rim only. Optical distances still use the true sphere.
    float3 projected = relative;
    float edgeAngle = min(0.00046, 0.72*h/horizon);
    projected.z += edgeAngle * dist * smoothstep(0.55*horizon,horizon,dist);
    o.position = mul(float4(projected*projectionScale,1),OceanClip);
    o.relative = relative;
    o.oceanXY = p;
    o.wave = float4(disp.z,weight,tile.w+transition,0);
    return o;
}
