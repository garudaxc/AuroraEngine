struct FullscreenOutput
{
    float4 position : SV_POSITION;
    float2 ndc : TEXCOORD0;
};

FullscreenOutput Main(float3 clipPosition : POSITION)
{
    FullscreenOutput output;
    output.position = float4(clipPosition, 1.0);
    output.ndc = clipPosition.xy;
    return output;
}
