#ifndef GA_AERIAL_SAMPLING
#define GA_AERIAL_SAMPLING

float2 AtmoAerialUV(float2 uv, float slice, float n)
{
    float2 size = float2(n,n*0.5625);
    float2 tile = size+2;
    float row = floor(slice/8.0);
    float2 p = float2(slice-8*row,row)*tile + 1.5 + uv*(size-1);
    return p/(tile*float2(8,n/4));
}

#endif
