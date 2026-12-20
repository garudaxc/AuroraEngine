// Output constant Z-up world normal for the infinite ground with A = 1.0 valid-geometry flag.
float4 Main(float4 position : SV_POSITION) : SV_TARGET
{
    return float4(0.0, 0.0, 1.0, 1.0);
}
