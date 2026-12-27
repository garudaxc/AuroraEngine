#include "pbr-pixel-common.hlsli"

struct PbrInstancedVertexOutput
{
    float4 position : SV_POSITION;
    float3 worldPosition : TEXCOORD0;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv0 : TEXCOORD1;
    float4 surfaceMasks : COLOR1;
    float4 instanceColor : COLOR0;
};

float4 Main(PbrInstancedVertexOutput input, bool isFrontFace : SV_IsFrontFace) : SV_TARGET
{
    PbrVertexOutput baseInput;
    baseInput.position = input.position;
    baseInput.worldPosition = input.worldPosition;
    baseInput.normal = input.normal;
    baseInput.tangent = input.tangent;
    baseInput.uv0 = input.uv0;
    baseInput.surfaceMasks = input.surfaceMasks;
    return EvaluateForwardPbrPixel(baseInput, input.instanceColor, isFrontFace);
}
