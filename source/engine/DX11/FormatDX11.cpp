#include "DX11/DX11Internal.h"

namespace Aurora
{

Surface::Format FormatD3DToEngine(uint fmt)
{
    switch (static_cast<DXGI_FORMAT>(fmt))
    {
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return Surface::FMT_A32B32G32R32F;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return Surface::FMT_A16B16G16R16F;
    case DXGI_FORMAT_R16G16B16A16_UNORM: return Surface::FMT_A16B16G16R16;
    case DXGI_FORMAT_R8G8B8A8_UNORM: return Surface::FMT_R8G8B8A8;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return Surface::FMT_R8G8B8A8_SRGB;
    case DXGI_FORMAT_R16G16_FLOAT: return Surface::FMT_R16G16F;
    case DXGI_FORMAT_D32_FLOAT: return Surface::FMT_D32F;
    case DXGI_FORMAT_R32_FLOAT: return Surface::FMT_R32F;
    case DXGI_FORMAT_R32_TYPELESS: return Surface::FMT_R32_TYPELESS;
    case DXGI_FORMAT_D24_UNORM_S8_UINT: return Surface::FMT_D24S8;
    case DXGI_FORMAT_R16_FLOAT: return Surface::FMT_R16F;
    case DXGI_FORMAT_R16_UNORM: return Surface::FMT_R16_UNORM;
    case DXGI_FORMAT_R8_UNORM: return Surface::FMT_R8_UNORM;
    case DXGI_FORMAT_D16_UNORM: return Surface::FMT_D16;
    case DXGI_FORMAT_BC1_UNORM: return Surface::FMT_BC1_UNORM;
    case DXGI_FORMAT_BC1_UNORM_SRGB: return Surface::FMT_BC1_SRGB;
    case DXGI_FORMAT_BC4_UNORM: return Surface::FMT_BC4_UNORM;
    case DXGI_FORMAT_BC5_UNORM: return Surface::FMT_BC5_UNORM;
    case DXGI_FORMAT_BC7_UNORM: return Surface::FMT_BC7_UNORM;
    case DXGI_FORMAT_BC7_UNORM_SRGB: return Surface::FMT_BC7_SRGB;
    default: return Surface::FMT_NULL;
    }
}

DXGI_FORMAT FormatEngineToD3D(Surface::Format fmt)
{
    switch (fmt)
    {
    case Surface::FMT_A32B32G32R32F: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case Surface::FMT_A16B16G16R16F: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case Surface::FMT_A16B16G16R16: return DXGI_FORMAT_R16G16B16A16_UNORM;
    case Surface::FMT_R8G8B8A8: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case Surface::FMT_R32F: return DXGI_FORMAT_R32_FLOAT;
    case Surface::FMT_R32_TYPELESS: return DXGI_FORMAT_R32_TYPELESS;
    case Surface::FMT_R16F: return DXGI_FORMAT_R16_FLOAT;
    case Surface::FMT_R16_UNORM: return DXGI_FORMAT_R16_UNORM;
    case Surface::FMT_R8_UNORM: return DXGI_FORMAT_R8_UNORM;
    case Surface::FMT_D24S8: return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case Surface::FMT_D16: return DXGI_FORMAT_D16_UNORM;
    case Surface::FMT_R8G8B8A8_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case Surface::FMT_D32F: return DXGI_FORMAT_D32_FLOAT;
    case Surface::FMT_R16G16F: return DXGI_FORMAT_R16G16_FLOAT;
    case Surface::FMT_BC1_UNORM: return DXGI_FORMAT_BC1_UNORM;
    case Surface::FMT_BC1_SRGB: return DXGI_FORMAT_BC1_UNORM_SRGB;
    case Surface::FMT_BC4_UNORM: return DXGI_FORMAT_BC4_UNORM;
    case Surface::FMT_BC5_UNORM: return DXGI_FORMAT_BC5_UNORM;
    case Surface::FMT_BC7_UNORM: return DXGI_FORMAT_BC7_UNORM;
    case Surface::FMT_BC7_SRGB: return DXGI_FORMAT_BC7_UNORM_SRGB;
    default: return DXGI_FORMAT_UNKNOWN;
    }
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
