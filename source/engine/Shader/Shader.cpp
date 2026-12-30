#include "Core/stdheader.h"
#include "Shader/Shader.h"
#include "Render/RHI/Renderer.h"
#include "Resource/ResourceManager.h"
#include "Resource/FileSystem.h"
#include "Core/Log.h"
#include "Shader/ShaderSystem/AuroraShaderLoader.h"


namespace Aurora
{

    CShaderParameterBuffer* CViewShaderParameterBuffer::Instance = nullptr;


    ShaderParameterBase* CShaderParameterContainer::FindParameter(const String& InName)
    {
        for (auto Parameter : mParameterBindings)
        {
            if(Parameter->mName == InName)
            {
                return Parameter;
            }
        }
        return nullptr;
    }

    bool CShaderParameterContainer::SetParameterFloat(const String& name, float v)
    {
        ShaderParameterBase* p = FindParameter(name);
        if (p == nullptr || p->GetType() != ShaderParameterBase::FLOAT)
        {
            return false;
        }
        const float data[] = {v, 0, 0, 0};
        p->Update(reinterpret_cast<const uint8*>(data));
        return true;
    }

    bool CShaderParameterContainer::SetParameterFloat2(const String& name, const Vector2f& v)
    {
        ShaderParameterBase* p = FindParameter(name);
        if (p == nullptr || p->GetType() != ShaderParameterBase::FLOAT2)
        {
            return false;
        }
        const float data[] = {v.x, v.y, 0, 0};
        p->Update(reinterpret_cast<const uint8*>(data));
        return true;
    }

    bool CShaderParameterContainer::SetParameterFloat3(const String& name, const Vector3f& v)
    {
        ShaderParameterBase* p = FindParameter(name);
        if (p == nullptr || p->GetType() != ShaderParameterBase::FLOAT3)
        {
            return false;
        }
        const float data[] = {v.x, v.y, v.z, 0};
        p->Update(reinterpret_cast<const uint8*>(data));
        return true;
    }

    bool CShaderParameterContainer::SetParameterFloat4(const String& name, const Vector4f& v)
    {
        ShaderParameterBase* p = FindParameter(name);
        if (p == nullptr || p->GetType() != ShaderParameterBase::FLOAT4)
        {
            return false;
        }
        const float data[] = {v.x, v.y, v.z, v.w};
        p->Update(reinterpret_cast<const uint8*>(data));
        return true;
    }

    bool CShaderParameterContainer::SetParameterMatrix(const String& name, const Matrix4f& m)
    {
        ShaderParameterBase* p = FindParameter(name);
        if (p == nullptr || p->GetType() != ShaderParameterBase::MATRIX4X4)
        {
            return false;
        }
        Matrix4f t = m;
        t.TransposeSelf();
        p->Update(reinterpret_cast<const uint8*>(t.Ptr()));
        return true;
    }
    
    BaseShader::BaseShader()
    {
    }

    BaseShader::~BaseShader()
    {
    }

    bool BaseShader::LoadShaderFromFile(ShaderType type, const String& pathname)
    {
        mType = type;
        pathname_ = pathname;
        mDeviceHandle = nullptr;

        if (GFileSys == nullptr)
        {
            if (GLog != nullptr)
            {
                GLog->Error("BaseShader::LoadShaderFromFile: GFileSys is null (\"%s\")", pathname_.c_str());
            }
            return false;
        }

        if (GRenderDevice == nullptr)
        {
            if (GLog != nullptr)
            {
                GLog->Error("BaseShader::LoadShaderFromFile: GRenderDevice is null (\"%s\")", pathname_.c_str());
            }
            return false;
        }

        FilePtr file(GFileSys->OpenFile(pathname_, false));
        if (!file)
        {
            if (GLog != nullptr)
            {
                GLog->Error("BaseShader::LoadShaderFromFile: cannot open shader file \"%s\"", pathname_.c_str());
            }
            return false;
        }

        ShaderCode code;
        code.text = file->ReadAsString();
        code.type = mType;
        code.name = pathname_;

        if (mType == VERTEX_SHADER)
        {
            code.defines.push_back(make_pair("VERTEX_SHADER", "1"));
        }

        if (mType == PIXEL_SHADER)
        {
            code.defines.push_back(make_pair("PIXEL_SHADER", "1"));
        }

        mDeviceHandle = GRenderDevice->CreateGPUShaderObject(code, this);
        if (mDeviceHandle == nullptr)
        {
            if (GLog != nullptr)
            {
                GLog->Error("BaseShader::LoadShaderFromFile: CreateGPUShaderObject failed for \"%s\"",
                            pathname_.c_str());
            }
            return false;
        }

        return true;
    }

    bool BaseShader::InitFromShaderCode(ShaderType type, const string& name, const string& source) 
    {
        mType = type;
        pathname_.clear();
        mName = name;

        if (GRenderDevice == nullptr)
        {
            GLog->Error("BaseShader::InitFromShaderCode: GRenderDevice is null (%s)", name.c_str());
            mDeviceHandle = nullptr;
            return false;
        }

        ShaderCode code;
        code.text = source;
        code.type = mType;
        code.name = name;

        if (mType == VERTEX_SHADER)
        {
            code.defines.push_back(make_pair("VERTEX_SHADER", "1"));
        }

        if (mType == PIXEL_SHADER)
        {
            code.defines.push_back(make_pair("PIXEL_SHADER", "1"));
        }

        mDeviceHandle = GRenderDevice->CreateGPUShaderObject(code, this);
        if (mDeviceHandle == nullptr)
        {
            GLog->Error("BaseShader::InitFromShaderCode: CreateGPUShaderObject failed for \"%s\"", name.c_str());
            return false;
        }
        return true;
    }

    void BaseShader::CommitShaderParameter()
    {
        if (!mBufferMemory.empty() && mGPUBuffer != nullptr)
        {
            GRenderDevice->UpdateGPUShaderParameterBuffer(mGPUBuffer, mBufferMemory);
        }
    }

    void BaseShader::BindShader()
    {
        assert(mDeviceHandle != nullptr);
        if (mType == VERTEX_SHADER)
        {
            GRenderDevice->BindVertexShader(mDeviceHandle);
        }

        if (mType == PIXEL_SHADER)
        {
            GRenderDevice->BindPixelShader(mDeviceHandle);
        }
    }

    CViewShaderParameterBuffer::~CViewShaderParameterBuffer()
    {
        /// Clear before member ShaderParameter* subobjects are destroyed; mParameterBindings holds pointers to them.
        mParameterBindings.clear();
        if (Instance == this)
        {
            Instance = nullptr;
        }
    }

    bool CShaderParameterBuffer::CreateDeviceObject()
    {
        assert(mGPUBuffer == nullptr);
        mGPUBuffer = GRenderDevice->CreateShaderParameterBuffer(this);

        return mGPUBuffer != nullptr;
    }
    void CShaderParameterBuffer::Commit() const
    {
        if (!mBufferMemory.empty() && mGPUBuffer != nullptr)
        {
            GRenderDevice->UpdateGPUShaderParameterBuffer(mGPUBuffer, mBufferMemory);
        }
    }

    ModelShaderVS::ModelShaderVS()
    {
    }

    ModelShaderVS::~ModelShaderVS()
    {
        mParameterBindings.clear();
    }

    void ModelShaderVS::Initialize()
    {
        AddShaderParameterBuffer(CViewShaderParameterBuffer::Instance);
        if (GActiveRendererType == RendererType::OpenGL)
        {
            const char* asset = "..\\dev\\data\\shader\\model_unlit.aurashader";
            AuroraLoadedShaderStages loaded;
            const AuroraShaderError err = AuroraLoadShaderAssetFromFile(asset, RendererType::OpenGL, loaded);
            if (err.ok && InitFromShaderCode(VERTEX_SHADER, asset, loaded.vertexSource))
            {
                return;
            }
            if (GLog != nullptr && !err.ok)
            {
                GLog->Error("ModelShaderVS: Aurora shader load failed (%s), falling back.", err.message.c_str());
            }
            LoadShaderFromFile(VERTEX_SHADER, "..\\dev\\data\\shader\\model_gl.vert");
            return;
        }
        LoadShaderFromFile(VERTEX_SHADER, "..\\dev\\data\\shader\\testVS.shader");
    }

    ModelShaderPS::ModelShaderPS()
    {
    }

    ModelShaderPS::~ModelShaderPS()
    {
        mParameterBindings.clear();
    }

    void ModelShaderPS::Initialize()
    {
        AddShaderParameterBuffer(CViewShaderParameterBuffer::Instance);
        if (GActiveRendererType == RendererType::OpenGL)
        {
            const char* asset = "..\\dev\\data\\shader\\model_unlit.aurashader";
            AuroraLoadedShaderStages loaded;
            const AuroraShaderError err = AuroraLoadShaderAssetFromFile(asset, RendererType::OpenGL, loaded);
            if (err.ok && InitFromShaderCode(PIXEL_SHADER, asset, loaded.pixelSource))
            {
                AuroraApplyPropertyDefaults(*this, loaded.document.properties);
                return;
            }
            if (GLog != nullptr && !err.ok)
            {
                GLog->Error("ModelShaderPS: Aurora shader load failed (%s), falling back.", err.message.c_str());
            }
            LoadShaderFromFile(PIXEL_SHADER, "..\\dev\\data\\shader\\model_gl.frag");
            return;
        }
        LoadShaderFromFile(PIXEL_SHADER, "..\\dev\\data\\shader\\testPS2.shader");
    }

    // void ModelShaderPS::CreateBindings()
    // {
    //     if (mDeviceHandle < 0)
    //     {
    //         return;
    //     }
    //
    //     texBinding_.Name = "g_txDiffuse";
    //     texBinding_.handle = GRenderDevice->CreateShaderTextureBinding(mDeviceHandle, texBinding_);
    //
    //     texEnvTex_.Name = "g_txEnv";
    //     texEnvTex_.handle = GRenderDevice->CreateShaderTextureBinding(mDeviceHandle, texEnvTex_);
    // }
    //
    //
    // void ModelShaderPS::BindTextureToRender(Texture* texture, Texture* envTex)
    // {
    //     if (texBinding_.handle >= 0)
    //     {
    //         GRenderDevice->BindTexture(texBinding_.handle, texture);
    //     }
    //
    //     if (texEnvTex_.handle >= 0)
    //     {
    //         GRenderDevice->BindTexture(texEnvTex_.handle, envTex);
    //     }
    // }


}