cbuffer ComputeParams : register(b0)
{
    uint VertexOffset;
    uint VertexCount;
    uint VertexStrideBytes;
    uint PositionOffsetBytes;
    uint NormalOffsetBytes;
    uint TangentOffsetBytes;
    float InvRadius;
    uint HasTangent;
};

struct SkinVertexInput
{
    float3 bindPosition;
    uint outputVertexIndex;
    float3 bindNormal;
    uint weightOffset;
    float3 bindTangent;
    uint weightCount;
    float3 bindBitangent;
    uint flags;
};

struct SkinWeightInput
{
    uint boneIndex;
    float weight;
};

struct BoneMatrixInput
{
    float4 row0;
    float4 row1;
    float4 row2;
    float4 row3;
};

StructuredBuffer<SkinVertexInput> SourceVertices : register(t0);
StructuredBuffer<SkinWeightInput> SkinWeights : register(t1);
StructuredBuffer<BoneMatrixInput> BoneMatrices : register(t2);
RWByteAddressBuffer OutputVertices : register(u0);

[numthreads(64, 1, 1)]
void Main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint localIndex = dispatchThreadId.x;
    if (localIndex >= VertexCount)
        return;

    const SkinVertexInput src = SourceVertices[VertexOffset + localIndex];

    float3 row0 = float3(0.0f, 0.0f, 0.0f);
    float3 row1 = float3(0.0f, 0.0f, 0.0f);
    float3 row2 = float3(0.0f, 0.0f, 0.0f);
    float3 row3 = float3(0.0f, 0.0f, 0.0f);
    for (uint i = 0; i < src.weightCount; ++i)
    {
        const SkinWeightInput influence = SkinWeights[src.weightOffset + i];
        const BoneMatrixInput bone = BoneMatrices[influence.boneIndex];
        row0 += bone.row0.xyz * influence.weight;
        row1 += bone.row1.xyz * influence.weight;
        row2 += bone.row2.xyz * influence.weight;
        row3 += bone.row3.xyz * influence.weight;
    }

    const float3 position = (src.bindPosition.x * row0 + src.bindPosition.y * row1 +
        src.bindPosition.z * row2 + row3) * InvRadius;

    const float3 cofactorX = cross(row1, row2);
    const float3 cofactorY = cross(row2, row0);
    const float3 cofactorZ = cross(row0, row1);
    const float detSign = dot(row0, cofactorX) < 0.0f ? -1.0f : 1.0f;
    const float3 rawNormal = (src.bindNormal.x * cofactorX + src.bindNormal.y * cofactorY +
        src.bindNormal.z * cofactorZ) * detSign;
    const float normalLenSq = dot(rawNormal, rawNormal);
    const bool validNormal = normalLenSq > 0.0f && isfinite(normalLenSq);
    const float3 normal = validNormal ? (rawNormal * rsqrt(normalLenSq)) : float3(0.0f, 0.0f, 0.0f);

    const uint baseAddress = src.outputVertexIndex * VertexStrideBytes;
    OutputVertices.Store3(baseAddress + PositionOffsetBytes, asuint(position));
    OutputVertices.Store3(baseAddress + NormalOffsetBytes, asuint(normal));

    if (HasTangent != 0u)
    {
        float4 tangent = float4(0.0f, 0.0f, 0.0f, 0.0f);
        if (src.flags != 0u && validNormal)
        {
            const float3 t = src.bindTangent.x * row0 + src.bindTangent.y * row1 + src.bindTangent.z * row2;
            const float3 b = src.bindBitangent.x * row0 + src.bindBitangent.y * row1 + src.bindBitangent.z * row2;
            const float3 orthoT = t - normal * dot(normal, t);
            const float tangentLenSq = dot(orthoT, orthoT);
            if (tangentLenSq > 0.0f && isfinite(tangentLenSq))
            {
                const float3 unitT = orthoT * rsqrt(tangentLenSq);
                const float orientation = dot(cross(normal, unitT), b);
                if (orientation != 0.0f && isfinite(orientation))
                    tangent = float4(unitT, orientation < 0.0f ? -1.0f : 1.0f);
            }
        }
        OutputVertices.Store4(baseAddress + TangentOffsetBytes, asuint(tangent));
    }
}
