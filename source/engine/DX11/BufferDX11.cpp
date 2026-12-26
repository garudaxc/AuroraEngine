#include "DX11/DX11Internal.h"
#include "Core/Log.h"
#include "Core/Profiler.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace Aurora
{
using Microsoft::WRL::ComPtr;

namespace
{

struct GeometryBufferInfo
{
    int32 Occupied = 0;
    int32 Size = 0;
    D3D11_USAGE Usage;
    UINT BindFlags;

    ID3D11Buffer* d3dBuffer = nullptr;
};

struct VertexLayoutInfo
{
    vector<VertexLayoutItem> items;
    ComPtr<ID3D11InputLayout> layout;
    vector<uint8_t> signature;
    bool perInstance;
};

vector<GeometryBufferInfo> GeometryBufferInfos_;
vector<VertexLayoutInfo> VertexLayouts_;

void ReleaseGeometryBuffer(GeometryBufferInfo& buffer)
{
    if (buffer.d3dBuffer)
        buffer.d3dBuffer->Release();
    buffer = {};
}

const char* MapVertexElementDeclaration(Vertex::ElemUsage usage)
{
    switch (usage)
    {
    case Aurora::Vertex::USAGE_POSITION:
        return "float4 Position";
    case Aurora::Vertex::USAGE_NORMAL:
        return "float3 Normal";
    case Aurora::Vertex::USAGE_COLOR:
        return "float4 Color";
    case Aurora::Vertex::USAGE_TEXCOORD:
        return "float2 Texcoord";
    case Aurora::Vertex::USAGE_TANGENT:
        return "float4 Tangent";
    case Aurora::Vertex::USAGE_BINORMAL:
        return "float3 Binormal";
    case Aurora::Vertex::USAGE_BLENDINDEX:
        return "float4 BlendIndex";
    case Aurora::Vertex::USAGE_BLENDWEIGHT:
        return "float4 BlendWeight";
    case Aurora::Vertex::USAGE_INDEX:
        assert(0);
        return "";
    default:
        assert(0);
        return "";
    }
}

ComPtr<ID3DBlob> CreateSignatureWithVertexLayout(const vector<VertexLayoutItem>& layoutItems)
{
    string vsInputCode = "struct GeomVertexInput {\n";
    char line[256] = { 0 };

    for (auto item = layoutItems.begin(); item != layoutItems.end(); ++item)
    {
        const char* decl = MapVertexElementDeclaration((Vertex::ElemUsage)item->usage);
        const char* semanticName = MapDX11SemanticName((Vertex::ElemUsage)item->usage);

        char buff[8];
        auto indexName = (item->usageIndex > 0) ? _itoa(item->usageIndex, buff, 10) : "";
        sprintf_s(line, sizeof(line), "%s%s : %s%s;\n", decl, indexName, semanticName, indexName);
        vsInputCode += line;
    }

    vsInputCode += "};\n";

    string signatureCode = vsInputCode;
    signatureCode +=
        "float4 Main(GeomVertexInput vsin) : SV_POSITION\n"
        "{\n"
        "return float4(0, 0, 0, 0);\n"
        "};\n";

    ComPtr<ID3DBlob> shader;
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(signatureCode.data(), signatureCode.size(), "DX11 input layout",
        nullptr, nullptr, "Main", "vs_4_0", 0, 0, shader.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(hr))
    {
        GLog->Error("DX11 input layout signature compilation failed: 0x%08lX", hr);
        if (errors)
            GLog->Error("%s", static_cast<const char*>(errors->GetBufferPointer()));
        return {};
    }
    return shader;
}

} // namespace

void ReleaseDX11GeometryBufferCache()
{
    for (auto& buffer : GeometryBufferInfos_)
        ReleaseGeometryBuffer(buffer);
    GeometryBufferInfos_.clear();
}

void ReleaseDX11VertexLayoutCache()
{
    VertexLayouts_.clear();
}

Handle RendererDx11::CreateVertexBufferHandle(const void* data, int32 size)
{
    D3D11_BUFFER_DESC bufferDesc = { 0 };
    bufferDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bufferDesc.MiscFlags = 0;
    bufferDesc.ByteWidth = size;

    D3D11_SUBRESOURCE_DATA initData;
    D3D11_SUBRESOURCE_DATA* initDataPtr = nullptr;

    if (data == nullptr)
    {
        bufferDesc.Usage = D3D11_USAGE_DYNAMIC;
        bufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    }
    else
    {
        bufferDesc.Usage = D3D11_USAGE_DEFAULT;
        bufferDesc.CPUAccessFlags = 0;

        initData.SysMemPitch = 0;
        initData.SysMemSlicePitch = 0;
        initData.pSysMem = data;

        initDataPtr = &initData;
    }

    ID3D11Buffer* d3dBuffer = nullptr;
    HRESULT hr = D3D11Device->CreateBuffer(&bufferDesc, initDataPtr, &d3dBuffer);
    if (FAILED(hr))
    {
        GLog->Error("Create Vertex buffer failed hr = %#X", hr);
        return -1;
    }

    GeometryBufferInfo info = { 0 };
    info.Size = size;
    info.BindFlags = bufferDesc.BindFlags;
    info.Usage = bufferDesc.Usage;
    info.d3dBuffer = d3dBuffer;
    info.Occupied = 1;

    Handle slot = FindAvailableSlot(GeometryBufferInfos_);
    GeometryBufferInfos_[slot] = info;

    return slot;
}

Handle RendererDx11::CreateIndexBufferHandle(const void* data, int32 size)
{
    D3D11_BUFFER_DESC bufferDesc = { 0 };
    bufferDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    bufferDesc.MiscFlags = 0;
    bufferDesc.ByteWidth = size;

    D3D11_SUBRESOURCE_DATA initData;
    D3D11_SUBRESOURCE_DATA* initDataPtr = nullptr;

    if (data == nullptr)
    {
        bufferDesc.Usage = D3D11_USAGE_DYNAMIC;
        bufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    }
    else
    {
        bufferDesc.Usage = D3D11_USAGE_DEFAULT;
        bufferDesc.CPUAccessFlags = 0;

        initData.SysMemPitch = 0;
        initData.SysMemSlicePitch = 0;
        initData.pSysMem = data;

        initDataPtr = &initData;
    }

    ID3D11Buffer* d3dBuffer = nullptr;
    HRESULT hr = D3D11Device->CreateBuffer(&bufferDesc, initDataPtr, &d3dBuffer);
    if (FAILED(hr))
    {
        GLog->Error("Create index buffer failed hr = %#X", hr);
        return -1;
    }

    GeometryBufferInfo info = { 0 };
    info.Size = size;
    info.BindFlags = bufferDesc.BindFlags;
    info.Usage = bufferDesc.Usage;
    info.d3dBuffer = d3dBuffer;
    info.Occupied = 1;

    Handle slot = FindAvailableSlot(GeometryBufferInfos_);
    GeometryBufferInfos_[slot] = info;

    return slot;
}

std::unique_ptr<GPUBuffer> RendererDx11::CreateBuffer(const GPUBufferDesc& desc, const void* initialData)
{
    if (!D3D11Device || desc.byteSize == 0 || desc.bindFlags == GPU_BUFFER_BIND_NONE)
        return {};

    const bool needsSrv = (desc.bindFlags & GPU_BUFFER_BIND_SHADER_RESOURCE) != 0;
    const bool needsUav = (desc.bindFlags & GPU_BUFFER_BIND_UNORDERED_ACCESS) != 0;
    const bool needsIndirect = (desc.bindFlags & GPU_BUFFER_BIND_INDIRECT_ARGS) != 0;
    if (needsUav && (D3D11Device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0 || desc.usage != GPUBufferUsage::Default))
    {
        GLog->Error("DX11 UAV buffers require feature level 11.0+ and Default usage.");
        return {};
    }
    if (needsIndirect)
    {
        if (D3D11Device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0 ||
            desc.usage == GPUBufferUsage::Dynamic ||
            desc.viewType == GPUBufferViewType::Structured ||
            desc.byteSize < sizeof(DrawIndexedIndirectArgs) || (desc.byteSize % 4) != 0)
        {
            GLog->Error("DX11 indirect args buffers require feature level 11.0+, non-Dynamic usage, non-Structured view and 4-byte aligned size >= 20.");
            return {};
        }
    }
    if (desc.usage == GPUBufferUsage::Immutable && !initialData)
        return {};
    if (desc.deviceLocal && (initialData || desc.usage != GPUBufferUsage::Default))
        return {};
    if ((desc.bindFlags & GPU_BUFFER_BIND_CONSTANT) && (desc.byteSize % 16) != 0)
        return {};

    D3D11_BUFFER_DESC d3dDesc{};
    d3dDesc.ByteWidth = desc.byteSize;
    switch (desc.usage)
    {
    case GPUBufferUsage::Immutable:
        d3dDesc.Usage = D3D11_USAGE_IMMUTABLE;
        break;
    case GPUBufferUsage::Default:
        d3dDesc.Usage = D3D11_USAGE_DEFAULT;
        break;
    case GPUBufferUsage::Dynamic:
        d3dDesc.Usage = D3D11_USAGE_DYNAMIC;
        d3dDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        break;
    default:
        return {};
    }

    if (desc.bindFlags & GPU_BUFFER_BIND_VERTEX)
        d3dDesc.BindFlags |= D3D11_BIND_VERTEX_BUFFER;
    if (desc.bindFlags & GPU_BUFFER_BIND_INDEX)
        d3dDesc.BindFlags |= D3D11_BIND_INDEX_BUFFER;
    if (desc.bindFlags & GPU_BUFFER_BIND_CONSTANT)
        d3dDesc.BindFlags |= D3D11_BIND_CONSTANT_BUFFER;
    if (needsSrv)
        d3dDesc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    if (needsUav)
        d3dDesc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;

    switch (desc.viewType)
    {
    case GPUBufferViewType::None:
        if (needsSrv || needsUav)
            return {};
        break;
    case GPUBufferViewType::Structured:
        if (desc.elementStride == 0 || (desc.byteSize % desc.elementStride) != 0 ||
            (desc.bindFlags & (GPU_BUFFER_BIND_VERTEX | GPU_BUFFER_BIND_INDEX | GPU_BUFFER_BIND_CONSTANT)) != 0)
            return {};
        d3dDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d3dDesc.StructureByteStride = desc.elementStride;
        break;
    case GPUBufferViewType::Raw:
        if ((desc.byteSize % 4) != 0)
            return {};
        d3dDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        break;
    default:
        return {};
    }

    if (needsIndirect)
        d3dDesc.MiscFlags |= D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = initialData;
    ComPtr<ID3D11Buffer> d3dBuffer;
    HRESULT hr = D3D11Device->CreateBuffer(&d3dDesc, initialData ? &initData : nullptr, d3dBuffer.GetAddressOf());
    if (FAILED(hr))
    {
        GLog->Error("DX11 CreateBuffer failed (size=%u, bind=0x%X): 0x%08lX", desc.byteSize, desc.bindFlags, hr);
        return {};
    }

    ComPtr<ID3D11ShaderResourceView> srv;
    if (needsSrv)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        if (desc.viewType == GPUBufferViewType::Structured)
        {
            srvDesc.Format = DXGI_FORMAT_UNKNOWN;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            srvDesc.Buffer.FirstElement = 0;
            srvDesc.Buffer.NumElements = desc.byteSize / desc.elementStride;
        }
        else
        {
            srvDesc.Format = DXGI_FORMAT_R32_TYPELESS;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
            srvDesc.BufferEx.FirstElement = 0;
            srvDesc.BufferEx.NumElements = desc.byteSize / 4;
            srvDesc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        }
        hr = D3D11Device->CreateShaderResourceView(d3dBuffer.Get(), &srvDesc, srv.GetAddressOf());
        if (FAILED(hr))
        {
            GLog->Error("DX11 CreateShaderResourceView for buffer failed: 0x%08lX", hr);
            return {};
        }
    }

    ComPtr<ID3D11UnorderedAccessView> uav;
    if (needsUav)
    {
        D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
        uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        uavDesc.Buffer.FirstElement = 0;
        if (desc.viewType == GPUBufferViewType::Structured)
        {
            uavDesc.Format = DXGI_FORMAT_UNKNOWN;
            uavDesc.Buffer.NumElements = desc.byteSize / desc.elementStride;
            uavDesc.Buffer.Flags = 0;
        }
        else
        {
            uavDesc.Format = DXGI_FORMAT_R32_TYPELESS;
            uavDesc.Buffer.NumElements = desc.byteSize / 4;
            uavDesc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        }
        hr = D3D11Device->CreateUnorderedAccessView(d3dBuffer.Get(), &uavDesc, uav.GetAddressOf());
        if (FAILED(hr))
        {
            GLog->Error("DX11 CreateUnorderedAccessView for buffer failed: 0x%08lX", hr);
            return {};
        }
    }

    return std::make_unique<GPUBufferDX11>(desc, DeviceGenerationDX11, std::move(d3dBuffer),
        std::move(srv), std::move(uav));
}

bool RendererDx11::UpdateBuffer(GPUBuffer& buffer, const void* data, size_t byteSize)
{
    auto* dxBuffer = AsGPUBufferDX11(&buffer);
    if (!ImmediateContext || !dxBuffer || !dxBuffer->IsCurrentDevice() || !dxBuffer->Buffer() ||
        dxBuffer->GetDesc().deviceLocal || !data || byteSize != dxBuffer->GetDesc().byteSize)
        return false;

    if (dxBuffer->GetDesc().usage == GPUBufferUsage::Dynamic)
    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = ImmediateContext->Map(dxBuffer->Buffer(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr))
        {
            GLog->Error("DX11 Map buffer failed: 0x%08lX", hr);
            return false;
        }
        std::memcpy(mapped.pData, data, byteSize);
        ImmediateContext->Unmap(dxBuffer->Buffer(), 0);
        Profiler::Get().RecordBufferUpdate(byteSize);
        return true;
    }
    if (dxBuffer->GetDesc().usage == GPUBufferUsage::Default)
    {
        ImmediateContext->UpdateSubresource(dxBuffer->Buffer(), 0, nullptr, data, 0, 0);
        Profiler::Get().RecordBufferUpdate(byteSize);
        return true;
    }
    return false;
}

bool RendererDx11::ReadBuffer(const GPUBuffer& buffer, void* destination, size_t byteSize)
{
    const auto* dxBuffer = AsGPUBufferDX11(&buffer);
    if (!D3D11Device || !ImmediateContext || !dxBuffer || !dxBuffer->IsCurrentDevice() || !dxBuffer->Buffer() ||
        !destination || byteSize == 0 || byteSize > dxBuffer->GetDesc().byteSize)
        return false;

    D3D11_BUFFER_DESC stagingDesc{};
    stagingDesc.ByteWidth = dxBuffer->GetDesc().byteSize;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> staging;
    HRESULT hr = D3D11Device->CreateBuffer(&stagingDesc, nullptr, staging.GetAddressOf());
    if (FAILED(hr))
    {
        GLog->Error("DX11 staging buffer creation failed: 0x%08lX", hr);
        return false;
    }

    ImmediateContext->CopyResource(staging.Get(), dxBuffer->Buffer());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = ImmediateContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr))
    {
        GLog->Error("DX11 staging buffer Map failed: 0x%08lX", hr);
        return false;
    }
    std::memcpy(destination, mapped.pData, byteSize);
    ImmediateContext->Unmap(staging.Get(), 0);
    return true;
}

CGPUGeometryBuffer* RendererDx11::CreateGeometryBuffer(const CGeometry* geometry, CVertexFactory* vertexFactory)
{
    return CreateGeometryBuffer(geometry, vertexFactory, GeometryBufferDesc{false, false}).release();
}

std::unique_ptr<CGPUGeometryBuffer> RendererDx11::CreateGeometryBuffer(const CGeometry* geometry,
    CVertexFactory* vertexFactory, const GeometryBufferDesc& desc)
{
    if (!geometry || !vertexFactory)
        return {};

    auto buffer = std::make_unique<CGPUGeometryBufferDX11>();
    if (!desc.shaderManagedLayout)
    {
        buffer->mLayout = GetOrCreateVertexLayout(vertexFactory->mVertexLayouts);
        if (!buffer->mLayout)
            return {};
    }

    vector<int8> vertices;
    geometry->PrepareVertexData(vertices, vertexFactory->mVertexLayouts);
    if (vertices.empty() || vertices.size() > (std::numeric_limits<std::uint32_t>::max)())
        return {};

    GPUBufferDesc vertexDesc{};
    vertexDesc.byteSize = static_cast<std::uint32_t>(vertices.size());
    vertexDesc.usage = desc.writableVertices ? GPUBufferUsage::Default : GPUBufferUsage::Immutable;
    vertexDesc.bindFlags = GPU_BUFFER_BIND_VERTEX |
        (desc.writableVertices ? GPU_BUFFER_BIND_UNORDERED_ACCESS : GPU_BUFFER_BIND_NONE);
    vertexDesc.viewType = desc.writableVertices ? GPUBufferViewType::Raw : GPUBufferViewType::None;
    auto vertexBuffer = CreateBuffer(vertexDesc, vertices.data());
    if (!vertexBuffer)
        return {};
    buffer->mVertexBuffer.reset(static_cast<GPUBufferDX11*>(vertexBuffer.release()));

    vector<int8> indices;
    geometry->PrepareIndexData(indices);
    if (!indices.empty())
    {
        if (indices.size() > (std::numeric_limits<std::uint32_t>::max)())
            return {};
        GPUBufferDesc indexDesc{};
        indexDesc.byteSize = static_cast<std::uint32_t>(indices.size());
        indexDesc.usage = GPUBufferUsage::Immutable;
        indexDesc.bindFlags = GPU_BUFFER_BIND_INDEX;
        auto indexBuffer = CreateBuffer(indexDesc, indices.data());
        if (!indexBuffer)
            return {};
        buffer->mIndexBuffer.reset(static_cast<GPUBufferDX11*>(indexBuffer.release()));
    }
    return buffer;
}

ID3D11InputLayout* RendererDx11::GetOrCreateVertexLayout(const vector<VertexLayoutItem>& items,
    const vector<uint8_t>* bytecode, bool perInstance)
{
    for (const auto& cached : VertexLayouts_)
    {
        if (cached.perInstance == perInstance && (bytecode ? cached.signature == *bytecode : cached.signature.empty()) &&
            std::equal(cached.items.begin(), cached.items.end(), items.begin(), items.end(),
            [](const VertexLayoutItem& a, const VertexLayoutItem& b)
            {
                return a.type == b.type && a.usage == b.usage && a.usageIndex == b.usageIndex &&
                    a.inputSlot == b.inputSlot && a.instanceStepRate == b.instanceStepRate;
            }))
            return cached.layout.Get();
    }

    vector<D3D11_INPUT_ELEMENT_DESC> elements;
    for (const auto& item : items)
    {
        D3D11_INPUT_ELEMENT_DESC desc{};
        desc.SemanticName = bytecode && item.usage == Vertex::USAGE_POSITION
            ? "POSITION" : MapDX11SemanticName(static_cast<Vertex::ElemUsage>(item.usage));
        desc.SemanticIndex = item.usageIndex;
        desc.Format = MapDX11VertexElemType(static_cast<Vertex::ElemType>(item.type));
        desc.InputSlot = perInstance ? 0u : static_cast<UINT>(item.inputSlot);
        desc.AlignedByteOffset = D3D11_APPEND_ALIGNED_ELEMENT;
        const bool isInstanceElem = perInstance || item.instanceStepRate > 0 || item.inputSlot > 0;
        desc.InputSlotClass = isInstanceElem ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA;
        desc.InstanceDataStepRate = isInstanceElem ? (item.instanceStepRate > 0 ? item.instanceStepRate : 1u) : 0u;
        elements.push_back(desc);
    }

    auto signature = bytecode ? ComPtr<ID3DBlob>{} : CreateSignatureWithVertexLayout(items);
    if (!bytecode && !signature)
        return nullptr;

    ComPtr<ID3D11InputLayout> layout;
    const HRESULT hr = D3D11Device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()),
        bytecode ? bytecode->data() : signature->GetBufferPointer(),
        bytecode ? bytecode->size() : signature->GetBufferSize(), layout.GetAddressOf());
    if (FAILED(hr))
    {
        GLog->Error("DX11 CreateInputLayout failed: 0x%08lX", hr);
        return nullptr;
    }

    VertexLayouts_.push_back({items, std::move(layout), bytecode ? *bytecode : vector<uint8_t>{}, perInstance});
    return VertexLayouts_.back().layout.Get();
}

ResourceBufferMapper::ResourceBufferMapper(Handle handle)
{
    handle_ = handle;
    auto buffer = GeometryBufferInfos_[handle_];

    if (buffer.Usage != D3D11_USAGE_DYNAMIC)
    {
        GLog->Error("try to map non dynamic buffer!");
    }
    else
    {
        D3D11_MAPPED_SUBRESOURCE resource = { 0 };
        HRESULT hr = ImmediateContext->Map(buffer.d3dBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &resource);
        if (FAILED(hr))
        {
            GLog->Error("map buffer resource failed! hr = %#X", hr);
        }
        else
        {
            pointer = resource.pData;
        }
    }
}

ResourceBufferMapper::~ResourceBufferMapper()
{
    if (pointer != nullptr)
    {
        auto buffer = GeometryBufferInfos_[handle_];
        ImmediateContext->Unmap(buffer.d3dBuffer, 0);
    }
}

void* ResourceBufferMapper::Ptr()
{
    return pointer;
}

} // namespace Aurora
