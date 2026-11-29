float4 Main(float4 position : SV_POSITION, float4 color : COLOR0) : SV_TARGET
{
    return float4(color.rgb, 1.0);
}
