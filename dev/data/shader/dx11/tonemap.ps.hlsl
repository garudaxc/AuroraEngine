#include "display.hlsli"

cbuffer ViewParams_Display : register(b0)
{
    float ExposureEV;
};

Texture2D SceneColor : register(t0);

float4 Main(float4 position : SV_POSITION) : SV_TARGET
{
    float4 scene = SceneColor.Load(int3(int2(position.xy), 0));
    clip(scene.a - 0.5);
    float3 exposed = clamp(scene.rgb, 0.0, 65504.0) * exp2(ExposureEV);
    return EncodeDisplay(exposed / (1.0 + exposed));
}
