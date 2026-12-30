#include "DX11/DX11Internal.h"
#include "Render/RHI/RhiDebug.h"
#include "DX11/ShaderAssetsDX11.h"
#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "System/Util.h"

#include <algorithm>
#include <cstring>

namespace Aurora
{
using Microsoft::WRL::ComPtr;

namespace
{

class MyInclude : public ID3DInclude
{
public:
    virtual HRESULT DECLSPEC_NOTHROW STDMETHODCALLTYPE Open(D3D_INCLUDE_TYPE IncludeType, LPCSTR pFileName,
        LPCVOID pParentData, LPCVOID* ppData, UINT* pBytes) override;
    virtual HRESULT DECLSPEC_NOTHROW STDMETHODCALLTYPE Close(LPCVOID pData) override { return S_OK; }

    vector<shared_ptr<int8[]>> mCaches;
    string mIncludePath;

    String mParameterBufferCode;
    String mParametersCode;
};

HRESULT MyInclude::Open(D3D_INCLUDE_TYPE, LPCSTR pFileName, LPCVOID, LPCVOID* ppData, UINT* pBytes)
{
    auto MakeDataBlock = [](const String& code, LPCVOID* outData, UINT* outBytes)
    {
        uint32 size = static_cast<uint32>(code.size());
        shared_ptr<int8[]> data;
        data.reset(new int8[size]);
        memcpy_s(data.get(), size, code.c_str(), size);

        *outData = data.get();
        *outBytes = size;
        return data;
    };

    if (_stricmp(pFileName, "ParameterBuffers") == 0)
    {
        if (!mParameterBufferCode.empty())
        {
            auto data = MakeDataBlock(mParameterBufferCode, ppData, pBytes);
            mCaches.push_back(data);
        }

        return S_OK;
    }

    if (_stricmp(pFileName, "Parameters") == 0)
    {
        if (!mParametersCode.empty())
        {
            auto data = MakeDataBlock(mParametersCode, ppData, pBytes);
            mCaches.push_back(data);
        }

        return S_OK;
    }

    string pathName = mIncludePath + pFileName;

    FILE* file = nullptr;
    if (fopen_s(&file, pathName.c_str(), "rb"))
    {
        GLog->Error("open shader include file %s failed!", pathName.c_str());
        return E_FAIL;
    }

    fseek(file, 0, SEEK_END);
    uint32 size = ftell(file);
    fseek(file, 0, SEEK_SET);

    unique_ptr<int8[]> data(new int8[size + 1]());
    fread_s(data.get(), size, 1, size, file);
    fclose(file);

    *ppData = data.get();
    *pBytes = size;

    mCaches.push_back(move(data));
    return S_OK;
}

String GenerateParameterHLSLCode(const Array<ShaderParameterBase*>& Parameters)
{
    auto ParameterTypeString = [](ShaderParameterBase::ShaderParameterType type)
    {
        switch (type)
        {
        case ShaderParameterBase::FLOAT:
            return "float";
        case ShaderParameterBase::FLOAT2:
            return "float2";
        case ShaderParameterBase::FLOAT3:
            return "float3";
        case ShaderParameterBase::FLOAT4:
            return "float4";
        case ShaderParameterBase::MATRIX4X4:
            return "float4x4";
        case ShaderParameterBase::INVALID:
            assert(0);
        }

        return "error type";
    };

    StringStream stream;
    stream << "// Generate Parameter Code\n";
    for (auto& Parameter : Parameters)
    {
        stream << '\t' << ParameterTypeString(Parameter->GetType()) << ' ' << Parameter->mName << ";\n";
    }
    stream << "\n";
    return stream.str();
}

GPUShaderParameterBufferDX11* CollectShaderParameters(ID3D11ShaderReflection* InReflector, const String& InName,
    CShaderParameterContainer* InParameterContainer)
{
    D3D11_SHADER_DESC shaderDesc;
    InReflector->GetDesc(&shaderDesc);

    const bool logShaderInfo = true;
    if (logShaderInfo)
    {
        GLog->Info("shader %s info :", InName.c_str());
        GLog->Info("ConstantBuffers num %d", shaderDesc.ConstantBuffers);

        for (int Index = 0; Index < (int)shaderDesc.ConstantBuffers; Index++)
        {
            D3D11_SHADER_BUFFER_DESC desc;
            auto Item = InReflector->GetConstantBufferByIndex(Index);
            Item->GetDesc(&desc);

            GLog->Info("\tconst buffer %d : name %s Variables num %d", Index, desc.Name, desc.Variables);

            for (int VariableIndex = 0; VariableIndex < (int)desc.Variables; VariableIndex++)
            {
                auto Variable = Item->GetVariableByIndex(VariableIndex);
                D3D11_SHADER_VARIABLE_DESC VariableDesc;
                Variable->GetDesc(&VariableDesc);

                GLog->Info("\t\t variable %d : name %s", VariableIndex, VariableDesc.Name);
            }
        }

        GLog->Info("BoundResources num %d", shaderDesc.BoundResources);

        for (int Index = 0; Index < (int)shaderDesc.BoundResources; Index++)
        {
            D3D11_SHADER_INPUT_BIND_DESC desc;
            InReflector->GetResourceBindingDesc(Index, &desc);

            GLog->Info("\tBoundResources %d :name %s", Index, desc.Name);
        }

        GLog->Info("InputParameters num %d", shaderDesc.InputParameters);
    }

    auto constBuffer = InReflector->GetConstantBufferByName(InName.c_str());

    D3D11_SHADER_BUFFER_DESC desc;
    if (FAILED(constBuffer->GetDesc(&desc)))
    {
        return nullptr;
    }

    D3D11_SHADER_INPUT_BIND_DESC bindDesc;
    if (FAILED(InReflector->GetResourceBindingDescByName(InName.c_str(), &bindDesc)))
    {
        GLog->Error("GetResourceBindingDescByName failed! bind name : %s", InName.c_str());
        return nullptr;
    }

    D3D11_BUFFER_DESC cbDesc;
    cbDesc.ByteWidth = desc.Size;
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    cbDesc.MiscFlags = 0;
    cbDesc.StructureByteStride = 0;

    ID3D11Buffer* d3DBuffer = nullptr;
    if (FAILED(D3D11Device->CreateBuffer(&cbDesc, nullptr, &d3DBuffer)))
    {
        GLog->Error("create shader const buffer failed! shader : %s", InName.c_str());
        return nullptr;
    }

    auto GPUShaderParameterBuffer = new GPUShaderParameterBufferDX11();
    GPUShaderParameterBuffer->Name = InName;
    GPUShaderParameterBuffer->Slot = bindDesc.BindPoint;
    GPUShaderParameterBuffer->Size = desc.Size;
    GPUShaderParameterBuffer->D3DBuffer = d3DBuffer;

    InParameterContainer->mBufferMemory.resize((int)desc.Size);

    for (auto& Parameter : InParameterContainer->mParameterBindings)
    {
        const string& ParameterName = Parameter->mName;
        auto variable = constBuffer->GetVariableByName(ParameterName.c_str());

        D3D11_SHADER_VARIABLE_DESC varDesc;
        if (FAILED(variable->GetDesc(&varDesc)))
        {
            GLog->Info("can't find shader variable by name \"%s\" in buffer %s of shader %s",
                ParameterName.c_str(), InName.c_str(), InName.c_str());
            continue;
        }

        Parameter->mOffset = static_cast<decltype(Parameter->mOffset)>(varDesc.StartOffset);
        Parameter->mSizeInByte = static_cast<decltype(Parameter->mSizeInByte)>(varDesc.Size);
    }

    return GPUShaderParameterBuffer;
}

std::unique_ptr<GPUShaderObjectDX11> CreateStageFromBytecode(
    bool vertex, const std::string& name, const void* bytes, size_t size)
{
    auto obj = std::make_unique<GPUShaderObjectDX11>();
    obj->Name = name;
    obj->DeviceGeneration = DeviceGenerationDX11;
    const HRESULT result = vertex
        ? D3D11Device->CreateVertexShader(bytes, size, nullptr, &obj->VertexShader)
        : D3D11Device->CreatePixelShader(bytes, size, nullptr, &obj->PixelShader);
    if (FAILED(result))
    {
        GLog->Error("DX11 shader creation failed for '%s': 0x%08lX", name.c_str(), result);
        return {};
    }
    return obj;
}

Handle FindShaderBinding(GPUShaderObject* shaderHandle, const char* name,
    D3D_SHADER_INPUT_TYPE type, int32 resourceFlag)
{
    if (!shaderHandle || !name || !*name)
        return -1;

    const auto* shader = AsDX11Type(shaderHandle);
    D3D11_SHADER_INPUT_BIND_DESC desc{};
    if (!shader->Reflector || FAILED(shader->Reflector->GetResourceBindingDescByName(name, &desc)) || desc.Type != type)
    {
        GLog->Error("Shader %s has no matching resource binding for %s", shader->Name.c_str(), name);
        return -1;
    }

    const auto stage = shader->VertexShader ? SHADER_FLAG_VERTEX : SHADER_FLAG_PIXEL;
    return static_cast<Handle>(desc.BindPoint) | resourceFlag | stage;
}

bool ResolveSamplerState(vector<pair<SamplerDesc, ComPtr<ID3D11SamplerState>>>& cache,
    const SamplerDesc* desc, ID3D11SamplerState*& outState)
{
    outState = nullptr;
    if (!desc)
        return true;

    const auto cached = std::find_if(cache.begin(), cache.end(),
        [&](const auto& item) { return item.first == *desc; });
    if (cached != cache.end())
    {
        outState = cached->second.Get();
        return true;
    }

    const auto address = [](TextureAddress mode) {
        return mode == TextureAddress::Clamp ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
    };
    D3D11_SAMPLER_DESC native{};
    native.Filter = desc->filter == TextureFilter::Point ? D3D11_FILTER_MIN_MAG_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    native.AddressU = address(desc->addressU);
    native.AddressV = address(desc->addressV);
    native.AddressW = address(desc->addressW);
    native.MaxAnisotropy = 1;
    native.ComparisonFunc = D3D11_COMPARISON_NEVER;
    native.MaxLOD = D3D11_FLOAT32_MAX;

    ComPtr<ID3D11SamplerState> sampler;
    const HRESULT hr = D3D11Device->CreateSamplerState(&native, sampler.GetAddressOf());
    if (FAILED(hr))
    {
        GLog->Error("DX11 sampler creation failed: 0x%08lX", hr);
        return false;
    }
    outState = sampler.Get();
    cache.emplace_back(*desc, std::move(sampler));
    return true;
}

} // namespace

GPUShaderObjectDX11::~GPUShaderObjectDX11()
{
    delete ParameterBuffer;
    if (Reflector)
        Reflector->Release();
    if (ComputeShader)
        ComputeShader->Release();
    if (PixelShader)
        PixelShader->Release();
    if (VertexShader)
        VertexShader->Release();
}

std::unique_ptr<GPUShaderObject> RendererDx11::CreateShaderStage(ShaderStage stage,
    const std::string& name, const void* bytecode, size_t bytecodeSize)
{
    if (!D3D11Device || !bytecode || bytecodeSize == 0)
        return {};

    auto obj = std::make_unique<GPUShaderObjectDX11>();
    obj->Name = name;
    obj->DeviceGeneration = DeviceGenerationDX11;
    HRESULT result = E_FAIL;
    switch (stage)
    {
    case ShaderStage::Vertex:
    {
        result = D3D11Device->CreateVertexShader(bytecode, bytecodeSize, nullptr, &obj->VertexShader);
        if (SUCCEEDED(result))
        {
            const auto* bytes = static_cast<const uint8_t*>(bytecode);
            obj->Bytecode.assign(bytes, bytes + bytecodeSize);
        }
        break;
    }
    case ShaderStage::Pixel:
        result = D3D11Device->CreatePixelShader(bytecode, bytecodeSize, nullptr, &obj->PixelShader);
        break;
    case ShaderStage::Compute:
        if (!SupportsCompute())
            return {};
        result = D3D11Device->CreateComputeShader(bytecode, bytecodeSize, nullptr, &obj->ComputeShader);
        break;
    default:
        return {};
    }

    if (FAILED(result))
    {
        GLog->Error("DX11 shader creation failed for '%s': 0x%08lX", name.c_str(), result);
        return {};
    }
    return obj;
}

GPUShaderObject* RendererDx11::CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader)
{
    vector<D3D_SHADER_MACRO> macros;
    for (auto it = code.defines.begin(); it != code.defines.end(); ++it)
    {
        D3D_SHADER_MACRO m = { it->first.c_str(), it->second.c_str() };
        macros.push_back(m);
    }
    D3D_SHADER_MACRO m = { nullptr, nullptr };
    macros.push_back(m);

    String ParameterCode;
    if (InShader && !InShader->mParameterBindings.empty())
    {
        ParameterCode = GenerateParameterHLSLCode(InShader->mParameterBindings);
    }

    String ParameterBufferCode;
    if (InShader && !InShader->mParameterBuffers.empty())
    {
        StringStream stream;
        for (auto ParameterBuffer : InShader->mParameterBuffers)
        {
            auto GPUBuffer = static_cast<GPUShaderParameterBufferDX11*>(ParameterBuffer->mGPUBuffer);
            assert(GPUBuffer);
            stream << GPUBuffer->HLSLCode << std::endl;
        }

        ParameterBufferCode = stream.str();
    }

    const char* target = nullptr;
    switch (code.type)
    {
    case BaseShader::VERTEX_SHADER:
        target = "vs_4_0";
        break;
    case BaseShader::PIXEL_SHADER:
        target = "ps_4_0";
        break;
    default:
        GLog->Error("DX11 shader '%s' has an unsupported stage: %d", code.name.c_str(), code.type);
        return nullptr;
    }

#if defined(_DEBUG)
    constexpr bool defaultDebugInfo = true;
#else
    constexpr bool defaultDebugInfo = false;
#endif
    const UINT flags = DX11ShaderDebugInfoEnabled(defaultDebugInfo) ? D3DCOMPILE_DEBUG : 0;
    MyInclude include;
    include.mIncludePath = Util::GetPath(code.name);
    include.mParametersCode = ParameterCode;
    include.mParameterBufferCode = ParameterBufferCode;

    ComPtr<ID3DBlob> bytecode;
    ComPtr<ID3DBlob> errors;
    HRESULT hr = D3DCompile(code.text.data(), code.text.size(), code.name.c_str(),
        macros.data(), &include, "Main", target, flags, 0, bytecode.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(hr))
    {
        GLog->Error("DX11 compilation failed for '%s': 0x%08lX", code.name.c_str(), hr);
        if (errors)
            GLog->Error("%s", static_cast<const char*>(errors->GetBufferPointer()));
        return nullptr;
    }

    auto obj = CreateStageFromBytecode(code.type == BaseShader::VERTEX_SHADER, code.name,
        bytecode->GetBufferPointer(), bytecode->GetBufferSize());
    if (!obj)
        return nullptr;

    hr = D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(),
        IID_ID3D11ShaderReflection, reinterpret_cast<void**>(&obj->Reflector));
    if (FAILED(hr))
    {
        GLog->Error("DX11 shader reflection failed for '%s': 0x%08lX", code.name.c_str(), hr);
        return nullptr;
    }

    if (InShader)
    {
        obj->ParameterBuffer = CollectShaderParameters(obj->Reflector, "$Globals", InShader);
        InShader->mGPUBuffer = obj->ParameterBuffer;
    }

    if (InShader && !InShader->mParameterBuffers.empty())
    {
        for (auto ParameterBuffer : InShader->mParameterBuffers)
        {
            auto GPUBuffer = static_cast<GPUShaderParameterBufferDX11*>(ParameterBuffer->mGPUBuffer);
            assert(GPUBuffer);

            auto ConstBuffer = obj->Reflector->GetConstantBufferByName(GPUBuffer->Name.c_str());
            if (ConstBuffer == nullptr)
            {
                continue;
            }

            D3D11_SHADER_BUFFER_DESC desc;
            if (FAILED(ConstBuffer->GetDesc(&desc)))
            {
                continue;
            }

            D3D11_SHADER_INPUT_BIND_DESC bindDesc;
            if (FAILED(obj->Reflector->GetResourceBindingDescByName(GPUBuffer->Name.c_str(), &bindDesc)))
            {
                continue;
            }

            GPUShaderObjectDX11::SReferenceBufferInfo RefBuffer = {(int32)bindDesc.BindPoint, GPUBuffer};
            obj->ReferencedBuffers.push_back(RefBuffer);
        }
    }

    return obj.release();
}

Handle RendererDx11::CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings)
{
    return FindShaderBinding(shaderHandle, bindings.Name.c_str(), D3D_SIT_TEXTURE, RESOURCE_FLAG_TEXTURE);
}

Handle RendererDx11::CreateShaderSamplerBinding(GPUShaderObject* shaderHandle, const char* name)
{
    return FindShaderBinding(shaderHandle, name, D3D_SIT_SAMPLER, RESOURCE_FLAG_SAMPLER);
}

bool RendererDx11::SetSampler(Handle binding, const SamplerDesc* desc)
{
    if (binding < 0 || !(binding & RESOURCE_FLAG_SAMPLER))
        return false;

    ID3D11SamplerState* state = nullptr;
    if (!ResolveSamplerState(samplerStates_, desc, state))
        return false;

    const UINT slot = binding & 0xffff;
    if (binding & SHADER_FLAG_VERTEX)
        ImmediateContext->VSSetSamplers(slot, 1, &state);
    if (binding & SHADER_FLAG_PIXEL)
        ImmediateContext->PSSetSamplers(slot, 1, &state);
    return true;
}

void RendererDx11::BindConstantBuffer(ShaderStage stage, uint32 slot, const GPUBuffer* buffer)
{
    if (!ImmediateContext)
        return;

    const auto* dxBuffer = AsGPUBufferDX11(buffer);
    ID3D11Buffer* native = (dxBuffer && dxBuffer->IsCurrentDevice()) ? dxBuffer->Buffer() : nullptr;
    switch (stage)
    {
    case ShaderStage::Vertex:
        ImmediateContext->VSSetConstantBuffers(slot, 1, &native);
        break;
    case ShaderStage::Pixel:
        ImmediateContext->PSSetConstantBuffers(slot, 1, &native);
        break;
    case ShaderStage::Compute:
        ImmediateContext->CSSetConstantBuffers(slot, 1, &native);
        break;
    }
}

void RendererDx11::BindShaderTexture(ShaderStage stage, uint32 slot, Texture* texture)
{
    if (!ImmediateContext)
        return;

    auto* view = texture ? static_cast<ID3D11ShaderResourceView*>(texture->HALHandle) : nullptr;
    switch (stage)
    {
    case ShaderStage::Vertex:
        ImmediateContext->VSSetShaderResources(slot, 1, &view);
        break;
    case ShaderStage::Pixel:
        ImmediateContext->PSSetShaderResources(slot, 1, &view);
        break;
    case ShaderStage::Compute:
        ImmediateContext->CSSetShaderResources(slot, 1, &view);
        break;
    }
    if (view)
        Profiler::Get().RecordTextureBind();
}

bool RendererDx11::SetShaderSampler(ShaderStage stage, uint32 slot, const SamplerDesc* desc)
{
    if (!D3D11Device || !ImmediateContext)
        return false;

    ID3D11SamplerState* state = nullptr;
    if (!ResolveSamplerState(samplerStates_, desc, state))
        return false;

    switch (stage)
    {
    case ShaderStage::Vertex:
        ImmediateContext->VSSetSamplers(slot, 1, &state);
        break;
    case ShaderStage::Pixel:
        ImmediateContext->PSSetSamplers(slot, 1, &state);
        break;
    case ShaderStage::Compute:
        ImmediateContext->CSSetSamplers(slot, 1, &state);
        break;
    }
    return true;
}

bool RendererDx11::DispatchCompute(const ComputeDispatchDesc& desc)
{
    if (!D3D11Device || !ImmediateContext || !SupportsCompute() ||
        (!renderPassStack_.empty() && !desc.CanRunBetweenPasses(activeColorTarget_, activeDepthTarget_)) ||
        !desc.shader || desc.groupCountX == 0 || desc.groupCountY == 0 || desc.groupCountZ == 0 ||
        desc.groupCountX > D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
        desc.groupCountY > D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
        desc.groupCountZ > D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
        desc.tlasCount > 0)
        return false;

    const auto* dxShader = AsDX11Type(desc.shader);
    if (!dxShader->ComputeShader ||
        (dxShader->DeviceGeneration != 0 && dxShader->DeviceGeneration != DeviceGenerationDX11))
        return false;

    constexpr uint32 kMaxCbSlots = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    constexpr uint32 kMaxSrvSlots = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
    constexpr uint32 kMaxUavSlots = D3D11_PS_CS_UAV_REGISTER_COUNT;
    constexpr uint32 kMaxSamplerSlots = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;

    std::array<ID3D11Buffer*, kMaxCbSlots> cbs{};
    uint32 maxCbSlot = 0;
    for (uint32 i = 0; i < desc.constantCount; ++i)
    {
        if (!desc.constantBuffers)
            return false;
        const auto& b = desc.constantBuffers[i];
        if (b.slot >= kMaxCbSlots || cbs[b.slot])
            return false;
        const auto* dxBuf = AsGPUBufferDX11(b.buffer);
        if (!dxBuf || !dxBuf->IsCurrentDevice() || !dxBuf->Buffer())
            return false;
        cbs[b.slot] = dxBuf->Buffer();
        maxCbSlot = (std::max)(maxCbSlot, b.slot + 1u);
    }

    struct TexRange { const Texture* tex = nullptr; uint32 mip = TextureView::kAllMips; };
    std::vector<ID3D11Buffer*> srvBufList;
    std::vector<ID3D11Buffer*> uavBufList;
    std::vector<TexRange> srvTexList;
    std::vector<TexRange> uavTexList;

    std::array<ID3D11ShaderResourceView*, kMaxSrvSlots> srvs{};
    uint32 maxSrvSlot = 0;
    for (uint32 i = 0; i < desc.srvBufferCount; ++i)
    {
        if (!desc.srvBuffers)
            return false;
        const auto& b = desc.srvBuffers[i];
        if (b.slot >= kMaxSrvSlots || srvs[b.slot])
            return false;
        const auto* dxBuf = AsGPUBufferDX11(b.buffer);
        if (!dxBuf || !dxBuf->IsCurrentDevice() || !dxBuf->SRV())
            return false;
        srvs[b.slot] = dxBuf->SRV();
        srvBufList.push_back(dxBuf->Buffer());
        maxSrvSlot = (std::max)(maxSrvSlot, b.slot + 1u);
    }
    for (uint32 i = 0; i < desc.srvTextureCount; ++i)
    {
        if (!desc.srvTextures)
            return false;
        const auto& b = desc.srvTextures[i];
        if (b.slot >= kMaxSrvSlots || srvs[b.slot])
            return false;
        ID3D11ShaderResourceView* view = GetDx11TextureSrv(b.view.texture, b.view.mipLevel);
        if (!view)
            return false;
        ComPtr<ID3D11Device> owner;
        view->GetDevice(owner.GetAddressOf());
        if (owner.Get() != D3D11Device)
            return false;
        srvs[b.slot] = view;
        srvTexList.push_back({b.view.texture, b.view.mipLevel});
        maxSrvSlot = (std::max)(maxSrvSlot, b.slot + 1u);
    }

    std::array<ID3D11UnorderedAccessView*, kMaxUavSlots> uavs{};
    uint32 maxUavSlot = 0;
    for (uint32 i = 0; i < desc.uavBufferCount; ++i)
    {
        if (!desc.uavBuffers)
            return false;
        const auto& b = desc.uavBuffers[i];
        if (b.slot >= kMaxUavSlots || uavs[b.slot])
            return false;
        auto* dxBuf = AsGPUBufferDX11(b.buffer);
        if (!dxBuf || !dxBuf->IsCurrentDevice() || !dxBuf->UAV())
            return false;
        if (std::find(srvBufList.begin(), srvBufList.end(), dxBuf->Buffer()) != srvBufList.end() ||
            std::find(uavBufList.begin(), uavBufList.end(), dxBuf->Buffer()) != uavBufList.end())
            return false;
        uavs[b.slot] = dxBuf->UAV();
        uavBufList.push_back(dxBuf->Buffer());
        maxUavSlot = (std::max)(maxUavSlot, b.slot + 1u);
    }
    for (uint32 i = 0; i < desc.uavTextureCount; ++i)
    {
        if (!desc.uavTextures)
            return false;
        const auto& b = desc.uavTextures[i];
        if (b.slot >= kMaxUavSlots || uavs[b.slot])
            return false;
        ID3D11UnorderedAccessView* view = GetDx11TextureUav(b.texture, b.mipLevel);
        if (!view)
            return false;
        ComPtr<ID3D11Device> owner;
        view->GetDevice(owner.GetAddressOf());
        if (owner.Get() != D3D11Device)
            return false;
        for (const auto& s : srvTexList)
        {
            if (s.tex == b.texture && (s.mip == TextureView::kAllMips || s.mip == b.mipLevel))
                return false;
        }
        for (const auto& u : uavTexList)
        {
            if (u.tex == b.texture && u.mip == b.mipLevel)
                return false;
        }
        uavs[b.slot] = view;
        uavTexList.push_back({b.texture, b.mipLevel});
        maxUavSlot = (std::max)(maxUavSlot, b.slot + 1u);
    }

    std::array<ID3D11SamplerState*, kMaxSamplerSlots> samplers{};
    uint32 maxSamplerSlot = 0;
    for (uint32 i = 0; i < desc.samplerCount; ++i)
    {
        if (!desc.samplers)
            return false;
        const auto& b = desc.samplers[i];
        if (b.slot >= kMaxSamplerSlots || samplers[b.slot])
            return false;
        ID3D11SamplerState* state = nullptr;
        if (!ResolveSamplerState(samplerStates_, &b.sampler, state) || !state)
            return false;
        samplers[b.slot] = state;
        maxSamplerSlot = (std::max)(maxSamplerSlot, b.slot + 1u);
    }

    // Unbind IA vertex buffer slots 0 & 1 defensively before binding writable vertex/instance buffers as CS UAVs.
    ID3D11Buffer* nullVbs[2] = {nullptr, nullptr};
    UINT zeroStrides[2] = {0, 0};
    UINT zeroOffsets[2] = {0, 0};
    if (renderPassStack_.empty())
        ImmediateContext->IASetVertexBuffers(0, 2, nullVbs, zeroStrides, zeroOffsets);

    const auto* label = desc.debugName && *desc.debugName ? desc.debugName : "Compute";
    BeginLabel(label);
    for (uint32 slot = 0; slot < maxUavSlot; ++slot)
        NameOutput(uavs[slot], label, "Output", slot);
    ImmediateContext->CSSetShader(dxShader->ComputeShader, nullptr, 0);
    if (maxSrvSlot > 0)
        ImmediateContext->CSSetShaderResources(0, maxSrvSlot, srvs.data());
    if (maxUavSlot > 0)
        ImmediateContext->CSSetUnorderedAccessViews(0, maxUavSlot, uavs.data(), nullptr);
    if (maxCbSlot > 0)
        ImmediateContext->CSSetConstantBuffers(0, maxCbSlot, cbs.data());
    if (maxSamplerSlot > 0)
        ImmediateContext->CSSetSamplers(0, maxSamplerSlot, samplers.data());

    ImmediateContext->Dispatch(desc.groupCountX, desc.groupCountY, desc.groupCountZ);
    EndLabel();
    Profiler::Get().RecordComputeDispatch();
    RhiDebugTracker::Get().OnDispatchCompute(desc);

    // Clear compute bindings immediately so subsequent graphics passes bind cleanly without hazard warnings.
    if (maxUavSlot > 0)
    {
        std::array<ID3D11UnorderedAccessView*, kMaxUavSlots> nullUavs{};
        ImmediateContext->CSSetUnorderedAccessViews(0, maxUavSlot, nullUavs.data(), nullptr);
    }
    if (maxSrvSlot > 0)
    {
        std::array<ID3D11ShaderResourceView*, kMaxSrvSlots> nullSrvs{};
        ImmediateContext->CSSetShaderResources(0, maxSrvSlot, nullSrvs.data());
    }
    if (maxCbSlot > 0)
    {
        std::array<ID3D11Buffer*, kMaxCbSlots> nullCbs{};
        ImmediateContext->CSSetConstantBuffers(0, maxCbSlot, nullCbs.data());
    }
    if (maxSamplerSlot > 0)
    {
        std::array<ID3D11SamplerState*, kMaxSamplerSlots> nullSamplers{};
        ImmediateContext->CSSetSamplers(0, maxSamplerSlot, nullSamplers.data());
    }
    ImmediateContext->CSSetShader(nullptr, nullptr, 0);
    return true;
}

void RendererDx11::BindGraphicsProgram(uint32 /*program*/)
{
}

void RendererDx11::BindVertexShader(GPUShaderObject* shaderHandle)
{
    assert(shaderHandle != nullptr);
    auto shader = AsDX11Type(shaderHandle);
    assert(shader->VertexShader != nullptr);

    ImmediateContext->VSSetShader(shader->VertexShader, nullptr, 0);
    Profiler::Get().RecordShaderBind();

    if (shader->ParameterBuffer)
    {
        auto binding = shader->ParameterBuffer;
        ImmediateContext->VSSetConstantBuffers(binding->Slot, 1, &binding->D3DBuffer);
    }

    for (auto& ReferenceBuffer : shader->ReferencedBuffers)
    {
        auto binding = ReferenceBuffer.Buffer;
        ImmediateContext->VSSetConstantBuffers(ReferenceBuffer.Slot, 1, &binding->D3DBuffer);
    }
}

void RendererDx11::BindPixelShader(GPUShaderObject* shaderHandle)
{
    if (!shaderHandle)
    {
        ImmediateContext->PSSetShader(nullptr, nullptr, 0);
        return;
    }
    auto shader = AsDX11Type(shaderHandle);
    assert(shader->PixelShader != nullptr);

    ImmediateContext->PSSetShader(shader->PixelShader, nullptr, 0);
    Profiler::Get().RecordShaderBind();

    if (shader->ParameterBuffer)
    {
        auto binding = shader->ParameterBuffer;
        ImmediateContext->PSSetConstantBuffers(binding->Slot, 1, &binding->D3DBuffer);
    }

    for (auto& ReferenceBuffer : shader->ReferencedBuffers)
    {
        auto binding = ReferenceBuffer.Buffer;
        ImmediateContext->PSSetConstantBuffers(ReferenceBuffer.Slot, 1, &binding->D3DBuffer);
    }
}

void RendererDx11::BindTexture(Handle binding, Texture* texture)
{
    if (binding < 0 || !(binding & RESOURCE_FLAG_TEXTURE))
        return;

    const UINT slot = binding & 0xffff;
    auto* view = texture ? static_cast<ID3D11ShaderResourceView*>(texture->HALHandle) : nullptr;
    if (binding & SHADER_FLAG_VERTEX)
        ImmediateContext->VSSetShaderResources(slot, 1, &view);
    if (binding & SHADER_FLAG_PIXEL)
        ImmediateContext->PSSetShaderResources(slot, 1, &view);
    if (view && ((binding & SHADER_FLAG_VERTEX) || (binding & SHADER_FLAG_PIXEL)))
        Profiler::Get().RecordTextureBind();
}

GPUShaderParameterBuffer* RendererDx11::CreateShaderParameterBuffer(CShaderParameterBuffer* InBuffer)
{
    stringstream stream;

    const string& BufferName = InBuffer->mName;

    stream << "cbuffer " << BufferName << " \n{\n";
    stream << GenerateParameterHLSLCode(InBuffer->mParameterBindings);
    stream << "};\n";

    const String HLSLCode = stream.str();

    stream <<
        "float4 Main(float4 pos : POSITION) : SV_POSITION\n"
        "{\n"
        "    return pos + mViewMatrix[0];\n"
        "}\n";

    const string ShaderName = "DummyShaderToCreateBuffer";
    ShaderCode code;
    code.name = ShaderName;
    code.text = stream.str();
    code.type = BaseShader::VERTEX_SHADER;

    std::unique_ptr<GPUShaderObjectDX11> shader(AsDX11Type(CreateGPUShaderObject(code, nullptr)));
    if (!shader)
        return nullptr;

    GPUShaderParameterBufferDX11* GPUShaderParameterBuffer = CollectShaderParameters(shader->Reflector, BufferName, InBuffer);
    if (GPUShaderParameterBuffer)
        GPUShaderParameterBuffer->HLSLCode = HLSLCode;

    return GPUShaderParameterBuffer;
}

void RendererDx11::UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer* InBuffer, const Array<int8>& InData)
{
    GPUShaderParameterBufferDX11* ParameterBufferDX11 = static_cast<GPUShaderParameterBufferDX11*>(InBuffer);
    ID3D11Buffer* D3D11Buffer = ParameterBufferDX11->D3DBuffer;

    D3D11_MAPPED_SUBRESOURCE res = { 0 };
    HRESULT hr = ImmediateContext->Map(D3D11Buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &res);

    if (FAILED(hr))
    {
        GLog->Error("map shader parameter buffer failed. name : %s", ParameterBufferDX11->Name.c_str());
        return;
    }

    memcpy((int8*)res.pData, InData.data(), InData.size());
    ImmediateContext->Unmap(D3D11Buffer, 0);
}

} // namespace Aurora
