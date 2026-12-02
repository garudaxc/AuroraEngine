struct MeshVertexOutput
{
    float4 position : SV_POSITION;
    float3 normal : NORMAL;
    float2 materialUv : TEXCOORD0;
    float2 checkerUv : TEXCOORD1;
    float4 color : COLOR0;
    float3 worldPosition : TEXCOORD2;
};
