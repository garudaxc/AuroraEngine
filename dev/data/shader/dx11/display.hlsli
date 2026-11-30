float4 EncodeDisplay(float3 linearColor)
{
    linearColor = saturate(linearColor);
    float3 srgb = lerp(linearColor * 12.92, 1.055 * pow(linearColor, 1.0 / 2.4) - 0.055,
        step(0.0031308, linearColor));
    return float4(srgb, 1.0);
}
