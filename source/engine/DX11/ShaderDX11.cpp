#include "DX11/DX11Internal.h"
#include "DX11/ShaderAssetsDX11.h"
#include "Core/Log.h"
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

} // namespace

GPUShaderObjectDX11::~GPUShaderObjectDX11()
{
    delete ParameterBuffer;
    if (Reflector)
        Reflector->Release();
    if (PixelShader)
        PixelShader->Release();
    if (VertexShader)
        VertexShader->Release();
}

std::unique_ptr<GPUShaderObject> CreateShaderStageDX11(
    bool vertex, const std::string& name, const std::vector<uint8_t>& bytecode)
{
    return CreateStageFromBytecode(vertex, name, bytecode.data(), bytecode.size());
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

    UINT flags = 0;
#ifdef _DEBUG
    flags = D3DCOMPILE_DEBUG;
#endif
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

int ShaderResourceBindingDX11(bool vertex, ShaderResourceKindDX11 kind, uint32_t slot)
{
    return static_cast<Handle>(slot) |
        (kind == ShaderResourceKindDX11::Sampler ? RESOURCE_FLAG_SAMPLER : RESOURCE_FLAG_TEXTURE) |
        (vertex ? SHADER_FLAG_VERTEX : SHADER_FLAG_PIXEL);
}

bool RendererDx11::SetSampler(Handle binding, const SamplerDesc* desc)
{
    if (binding < 0 || !(binding & RESOURCE_FLAG_SAMPLER))
        return false;

    ID3D11SamplerState* state = nullptr;
    if (desc)
    {
        auto cached = std::find_if(samplerStates_.begin(), samplerStates_.end(),
            [&](const auto& item) { return item.first == *desc; });
        if (cached != samplerStates_.end())
            state = cached->second.Get();
        else
        {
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
            state = sampler.Get();
            samplerStates_.emplace_back(*desc, std::move(sampler));
        }
    }

    const UINT slot = binding & 0xffff;
    if (binding & SHADER_FLAG_VERTEX)
        ImmediateContext->VSSetSamplers(slot, 1, &state);
    if (binding & SHADER_FLAG_PIXEL)
        ImmediateContext->PSSetSamplers(slot, 1, &state);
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
