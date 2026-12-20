#include "DX11/DX11Internal.h"

namespace Aurora
{

Surface::Format FormatD3DToEngine(uint fmt)
{
    static Surface::Format table[] =
    {
        (Surface::Format)0,					//	= 0,
        (Surface::Format)0,					//	= 1,
        Surface::FMT_A32B32G32R32F,			//	= 2,
        (Surface::Format)0,					//	= 3,
        (Surface::Format)0,					//	= 4,
        (Surface::Format)0,					//	= 5,
        (Surface::Format)0,					//	= 6,
        (Surface::Format)0,					//	= 7,
        (Surface::Format)0,					//	= 8,
        (Surface::Format)0,					//	= 9,
        Surface::FMT_A16B16G16R16F,			//	= 10,
        Surface::FMT_A16B16G16R16,			//	= 11,
        (Surface::Format)0,					//	= 12,
        (Surface::Format)0,					//	= 13,
        (Surface::Format)0,					//	= 14,
        (Surface::Format)0,					//	= 15,
        (Surface::Format)0,					//	= 16,
        (Surface::Format)0,					//	= 17,
        (Surface::Format)0,					//	= 18,
        (Surface::Format)0,					//	= 19,
        (Surface::Format)0,					//	= 20,
        (Surface::Format)0,					//	= 21,
        (Surface::Format)0,					//	= 22,
        (Surface::Format)0,					//	= 23,
        (Surface::Format)0,					//	= 24,
        (Surface::Format)0,					//	= 25,
        (Surface::Format)0,					//	= 26,
        (Surface::Format)0,					//	= 27,
        Surface::FMT_R8G8B8A8,				//	= 28,
        Surface::FMT_R8G8B8A8_SRGB,			//	= 29,
        (Surface::Format)0,					//	= 30,
        (Surface::Format)0,					//	= 31,
        (Surface::Format)0,					//	= 32,
        (Surface::Format)0,					//	= 33,
        (Surface::Format)0,					//	= 34,
        (Surface::Format)0,					//	= 35,
        (Surface::Format)0,					//	= 36,
        (Surface::Format)0,					//	= 37,
        (Surface::Format)0,					//	= 38,
        (Surface::Format)0,					//	= 39,
        Surface::FMT_D32F,					//	= 40,
        Surface::FMT_R32F,					//	= 41,
        (Surface::Format)0,					//	= 42,
        (Surface::Format)0,					//	= 43,
        (Surface::Format)0,					//	= 44,
        Surface::FMT_D24S8,					//	= 45,
        (Surface::Format)0,					//	= 46,
        (Surface::Format)0,					//	= 47,
        (Surface::Format)0,					//	= 48,
        (Surface::Format)0,					//	= 49,
        (Surface::Format)0,					//	= 50,
        (Surface::Format)0,					//	= 51,
        (Surface::Format)0,					//	= 52,
        (Surface::Format)0,					//	= 53,
        Surface::FMT_R16F,					//	= 54,
        Surface::FMT_D16,					//	= 55,
        (Surface::Format)0,					//	= 56,
    };

    return fmt < ARRAYSIZE(table) ? table[fmt] : Surface::FMT_NULL;
}

DXGI_FORMAT FormatEngineToD3D(Surface::Format fmt)
{
    static DXGI_FORMAT table[] =
    {
        DXGI_FORMAT_R32G32B32A32_FLOAT,
        DXGI_FORMAT_R16G16B16A16_FLOAT,
        DXGI_FORMAT_R16G16B16A16_UNORM,
        DXGI_FORMAT_R8G8B8A8_UNORM,
        DXGI_FORMAT_R32_FLOAT,
        DXGI_FORMAT_R32_TYPELESS,
        DXGI_FORMAT_R16_FLOAT,
        DXGI_FORMAT_D24_UNORM_S8_UINT,
        DXGI_FORMAT_D16_UNORM,
        DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
        DXGI_FORMAT_D32_FLOAT,
        DXGI_FORMAT_R16G16_FLOAT,
        DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_BC7_UNORM,
        DXGI_FORMAT_BC7_UNORM_SRGB,
    };

    return table[(int)fmt];
}

D3D11_PRIMITIVE_TOPOLOGY D3D11Mapping::PrimitiveTopology(RenderOperator::EPrimitiveType priType)
{
    switch (priType)
    {
    case RenderOperator::POINT_LIST:
        return D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
    case RenderOperator::PT_LINELIST:
        return D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
    case RenderOperator::PT_LINESTRIP:
        return D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case RenderOperator::PT_TRIANGLELIST:
        return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    case RenderOperator::PT_TRIANGLESTRIP:
        return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    default:
        assert(0);
        return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
}

const char* MapDX11SemanticName(Vertex::ElemUsage usage)
{
    switch (usage)
    {
    case Aurora::Vertex::USAGE_POSITION:
        return "SV_Position";
    case Aurora::Vertex::USAGE_NORMAL:
        return "NORMAL";
    case Aurora::Vertex::USAGE_COLOR:
        return "COLOR";
    case Aurora::Vertex::USAGE_TEXCOORD:
        return "TEXCOORD";
    case Aurora::Vertex::USAGE_TANGENT:
        return "TANGENT";
    case Aurora::Vertex::USAGE_BINORMAL:
        return "BINORMAL";
    case Aurora::Vertex::USAGE_BLENDINDEX:
        return "BLENDINDICES";
    case Aurora::Vertex::USAGE_BLENDWEIGHT:
        return "BLENDWEIGHT";
    case Aurora::Vertex::USAGE_INDEX:
        assert(0);
        return "";
    default:
        assert(0);
        return "";
    }
}

DXGI_FORMAT MapDX11VertexElemType(Vertex::ElemType type)
{
    switch (type)
    {
    case Aurora::Vertex::TYPE_FLOAT:
        return DXGI_FORMAT_R32_FLOAT;
    case Aurora::Vertex::TYPE_FLOAT2:
        return DXGI_FORMAT_R32G32_FLOAT;
    case Aurora::Vertex::TYPE_FLOAT3:
        return DXGI_FORMAT_R32G32B32_FLOAT;
    case Aurora::Vertex::TYPE_FLOAT4:
        return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case Aurora::Vertex::TYPE_UBYTE4_UINT:
        return DXGI_FORMAT_R8G8B8A8_UINT;
    case Aurora::Vertex::TYPE_UBYTE4_UNORM:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case Aurora::Vertex::TYPE_USHORT_UINT:
        return DXGI_FORMAT_R16_UINT;
    case Aurora::Vertex::TYPE_UINT:
        return DXGI_FORMAT_R32_UINT;
    default:
        assert(0);
        return DXGI_FORMAT_R32G32B32_FLOAT;
    }
}

D3D11_BLEND MapBlendFactor(BlendFactor factor)
{
    static D3D11_BLEND table[] = { D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR,
        D3D11_BLEND_INV_SRC_COLOR, D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_DEST_COLOR,
        D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA,
        D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_INV_BLEND_FACTOR };

    return table[(int)factor];
}

D3D11_BLEND_OP MapBlendOp(BlendOp op)
{
    static D3D11_BLEND_OP table[] = { D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_SUBTRACT,
        D3D11_BLEND_OP_REV_SUBTRACT, D3D11_BLEND_OP_MIN, D3D11_BLEND_OP_MAX };

    return table[(int)op];
}

D3D11_CULL_MODE MapCullMode(CullMode mode)
{
    static D3D11_CULL_MODE table[] = { D3D11_CULL_FRONT, D3D11_CULL_BACK, D3D11_CULL_NONE };
    return table[(int)mode];
}

D3D11_COMPARISON_FUNC MapCmpFunc(CompareFunc fuc)
{
    static D3D11_COMPARISON_FUNC table[] = { D3D11_COMPARISON_NEVER,
        D3D11_COMPARISON_EQUAL, D3D11_COMPARISON_NOT_EQUAL, D3D11_COMPARISON_LESS,
        D3D11_COMPARISON_LESS_EQUAL, D3D11_COMPARISON_GREATER,
        D3D11_COMPARISON_GREATER_EQUAL, D3D11_COMPARISON_ALWAYS };
    return table[(int)fuc];
}

D3D11_FILL_MODE MapFillMode(FillMode mode)
{
    static D3D11_FILL_MODE table[] = { D3D11_FILL_WIREFRAME, D3D11_FILL_SOLID };
    return table[(int)mode];
}

D3D11_STENCIL_OP MapStencilOp(StencilOp op)
{
    static D3D11_STENCIL_OP table[] = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_ZERO,
        D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_INCR_SAT, D3D11_STENCIL_OP_DECR_SAT,
        D3D11_STENCIL_OP_INVERT, D3D11_STENCIL_OP_INCR, D3D11_STENCIL_OP_DECR };

    return table[(int)op];
}

} // namespace Aurora
