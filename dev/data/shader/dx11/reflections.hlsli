// The PBR receiver is an opt-in variant. Both sources return linear, pre-BRDF
// radiance. Mirror alpha represents coverage, including for black objects.
Texture2D<float4> ReflectionColor : register(t3);
Texture2D<float> ReflectionDepth : register(t8);
#ifdef GA_MOBILE_REFLECTIONS
Texture2D<float4> ReflectionCoarse : register(t9);
#endif
SamplerState ReflectionSampler : register(s3);
cbuffer ViewParams_Reflection : register(b12)
{
    float4x4 ReflectionViewProjection;
    float4x4 ReflectionInverse;
    float4 ReflectionParams;
    float4 ReflectionTrace;
};

float3 ReflectionScreen(float4 p)
{
    float3 q = p.xyz / max(p.w, 1e-6);
    return float3(q.xy * float2(.5, -.5) + .5, q.z);
}

float3 ReflectionWorld(float2 uv, float z)
{
    float4 p = mul(float4(uv * float2(2,-2) + float2(-1,1), z, 1), ReflectionInverse);
    return p.xyz / max(p.w, 1e-6);
}

float4 FilterMirror(float2 uv, float2 radius)
{
#ifdef GA_MOBILE_REFLECTIONS
    // One sharp contact sample plus four overlapping footprints from a
    // single reduced image. Never spread five sharp replicas of a light.
    float4 sharp = ReflectionColor.SampleLevel(ReflectionSampler, uv, 0);
    float2 pixel = 1 / max(1, ReflectionTrace.zw);
    float2 delta = min(.48 * pixel, radius * .45);
    float4 sum = 0;
    [unroll] for (int i=0; i<4; ++i)
        sum += ReflectionCoarse.SampleLevel(ReflectionSampler,
            uv + float2((i & 1) ? 1 : -1, (i & 2) ? 1 : -1) * delta, 0);
    return lerp(sharp, sum * .25, smoothstep(0, 1, radius.x / pixel.x));
#else
    // A fixed disk in the projected footprint. The color mips are premultiplied
    // by coverage, so filtering across a silhouette keeps the background energy.
    // Overlap the footprints even for subpixel HDR highlights. Undersized
    // mip footprints turn a specular point into a ring of discrete dots.
    float lod = log2(max(1, radius.x * ReflectionTrace.x * 1.04));
    float4 sum = 2 * ReflectionColor.SampleLevel(ReflectionSampler, uv, lod);
    float2 dir = float2(1,0);
    [unroll] for (int i=0; i<16; ++i)
    {
        float2 d = dir * sqrt((i+.5)/16.0) * radius;
        sum += ReflectionColor.SampleLevel(ReflectionSampler, uv + d, lod);
        dir = float2(-.737369 * dir.x - .675490 * dir.y, .675490 * dir.x - .737369 * dir.y);
    }
    return sum / 18;
#endif
}

float3 MirrorRadiance(float3 env, float3 pointWS, float3 n, float3 v, float roughness)
{
    float alignPlane = smoothstep(.84, .985, n.z) *
        (1-smoothstep(.003, .035, abs(pointWS.z - ReflectionParams.y)));
    if (alignPlane <= 0) return env;
    float4 clip = mul(float4(pointWS, 1), ReflectionViewProjection);
    float2 uv = ReflectionScreen(clip).xy;
    if (clip.w <= 0 || any(uv <= 0) || any(uv >= 1)) return env;
    float2 size = ReflectionTrace.xy;
    float depth = ReflectionDepth.Load(int3(int2(uv*size),0));
#if defined(GA_MOBILE_REFLECTIONS) && defined(GA_MOBILE_SOLID)
    // A flat receiver needs neither world reconstruction nor a second
    // projection. With the oblique near plane, clip.z is world height
    // above the plane scaled by VP._33. Recover the distance ratio directly.
    float eyeHeight = CameraPosition.z - ReflectionParams.y;
    float ratio = saturate(depth * clip.w / max(1e-5, eyeHeight * ReflectionViewProjection._33));
#else
    // A miss still admits nearby light sources through the rough lobe.
    float travel = depth >= .999999 ? 1e4 : distance(ReflectionWorld(uv,depth),pointWS);
    float ratio = travel / max(.001, distance(CameraPosition,pointWS) + travel);
    // Reproject the perturbed normal in the actual camera basis (also works
    // for a rolled camera). The virtual eye lies along the flat mirror ray.
    float3 probe = pointWS + min(travel, 1000.0) * reflect(-v,n);
    uv = ReflectionScreen(mul(float4(probe,1),ReflectionViewProjection)).xy;
#endif
#ifndef GA_MOBILE_REFLECTIONS
    // Soften the change in footprint at silhouettes. A coarse nearest-depth
    // sample protects contact edges from the much larger background footprint.
    float kernel = max(1, ReflectionParams.w * roughness*roughness * ReflectionParams.z * .25);
    float nearZ = ReflectionDepth.SampleLevel(ReflectionSampler,uv,log2(kernel));
    float nearTravel = distance(ReflectionWorld(uv,min(nearZ, depth)),pointWS);
    float nearRatio = nearTravel / max(.001, distance(CameraPosition,pointWS)+nearTravel);
    ratio = lerp(ratio, min(ratio,nearRatio), .72);
#endif
    float width = min(.12 * size.y, ReflectionParams.w * roughness*roughness * ratio * ReflectionParams.z);
    float2 radius = width * float2(1, lerp(1.45,1,saturate(dot(n,v)))) / size;
    float4 lit = FilterMirror(uv,radius);
    float2 edge = min(uv,1-uv);
    float confidence = alignPlane * smoothstep(0,.035,min(edge.x,edge.y));
    return lerp(env, lit.rgb + (1-saturate(lit.a))*env, confidence);
}

#ifndef GA_MOBILE_REFLECTIONS
// Perspective-correct screen line traversal. Mips contain *nearest* depth
// (ordinary Z). Only skip a cell if the entire segment is in front of it.
float3 ScreenRadiance(float3 env, float3 pointWS, float3 n, float3 v, float roughness)
{
    if (roughness >= .68) return env;
    float3 ray = reflect(-v,n);
    float3 origin = pointWS + .008*n;
    float4 a = mul(float4(origin,1), ReflectionViewProjection);
    float4 d = mul(float4(ray,0), ReflectionViewProjection);
    float extent = ReflectionTrace.z;
    if (d.z < 0) extent = min(extent, -.999*a.z/d.z);
    float4 b = a + extent*d;
    if (min(a.w,b.w) <= .001) return env;
    float3 start = ReflectionScreen(a);
    float3 delta = ReflectionScreen(b) - start;
    float2 size = ReflectionTrace.xy;
    float count = max(abs(delta.x)*size.x, abs(delta.y)*size.y);
    if (count < 2) return env;
    float3 stepUV = delta / count;
    float2 inv = float2(abs(stepUV.x)>1e-9 ? rcp(stepUV.x) : 1e12,
                        abs(stepUV.y)>1e-9 ? rcp(stepUV.y) : 1e12);
    float t = 1.5;
    float bestWeight = 0;
    float3 bestSample = 0;
    int level = 0;
    int lastLevel = min(6,(int)floor(log2(max(size.x,size.y))));
    [loop] for (int i=0; i<72 && t<count; ++i)
    {
        float3 p = start + t*stepUV;
        if (any(p.xy<=0) || any(p.xy>=1) || p.z<=0 || p.z>=1) break;
        int2 dims = max(int2(1,1), int2(size) >> level);
        int2 cell = min(int2(p.xy*dims),dims-1);
        float2 boundary = (cell + step(0,stepUV.xy)) / float2(dims);
        float2 next = (boundary-p.xy)*inv;
        float exitT = min(count,t+max(.01,min(next.x,next.y)));
        float z = ReflectionDepth.Load(int3(cell,level));
        float endZ = start.z + exitT*stepUV.z;
        if (z < 1 && max(p.z,endZ) >= z)
        {
            if (level > 0) { --level; continue; }
            float2 uv = (cell+.5)/size;
            float3 hit = ReflectionWorld(uv,z);
            float along = dot(hit-origin,ray);
            // A ray almost parallel to the viewing direction can pass far
            // behind a texel yet have nearly zero perpendicular distance to
            // the infinite line. Test the finite cell in view depth too.
            float nearW = rcp(lerp(rcp(a.w), rcp(b.w), (stepUV.z < 0 ? exitT : t) / count));
            float hitW = rcp(mul(float4(uv*float2(2,-2)+float2(-1,1),z,1),ReflectionInverse).w);
            float gap = max(nearW-hitW, length(hit-origin-ray*along));
            float thickness = ReflectionTrace.w + along*.002;
            if (along > .025 && gap < thickness && dot(hit-pointWS,n) > .003)
            {
                float2 edge = min(uv,1-uv);
                // Fade long, unresolved occlusion runs before the step limit.
                // A binary cut there produces jagged bands on grazing faces.
                float weight = (1-smoothstep(24,70,(float)i)) * smoothstep(.001,.045,min(edge.x,edge.y)) *
                    (1-smoothstep(.4,.68,roughness)) * (1-smoothstep(.45,1,gap/thickness)) *
                    (1-smoothstep(.8,1,along/ReflectionTrace.z)) * smoothstep(.003,.025,dot(hit-pointWS,n));
                float footprint = roughness * roughness * ReflectionParams.w * along /
                    max(.001, distance(CameraPosition,hit));
                float lod = max(0,log2(max(1,footprint * ReflectionParams.z)));
                if (weight > bestWeight)
                {
                    bestSample = float3(uv,lod);
                    bestWeight = weight;
                }
                // A ray travelling toward the eye may enter the tolerance
                // region from behind. Continue to the actual crossing.
                if (gap <= .45*thickness || stepUV.z >= 0) break;
            }
        }
        t = exitT + .01;
        level = min(lastLevel,level+1);
    }
    if (bestWeight > 0)
        return lerp(env, ReflectionColor.SampleLevel(ReflectionSampler,bestSample.xy,bestSample.z).rgb, bestWeight);
    return env;
}
#endif

float3 ResolveReflection(float3 env, float3 pointWS, float3 n, float3 v, float roughness)
{
#ifndef GA_MOBILE_REFLECTIONS
    [branch] if (ReflectionParams.x > 1.5)
        return ScreenRadiance(env,pointWS,n,v,roughness);
#endif
    return MirrorRadiance(env,pointWS,n,v,roughness);
}
