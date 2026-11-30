struct PbrVertexOutput
{
    float4 position : SV_POSITION;
    float3 worldPosition : TEXCOORD0;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 baseUv : TEXCOORD1;
    float2 normalUv : TEXCOORD2;
    float2 metallicUv : TEXCOORD3;
    float2 roughnessUv : TEXCOORD4;
};
