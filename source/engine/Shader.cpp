#include "stdheader.h"
#include "Shader.h"
#include "Renderer.h"
#include "ResourceManager.h"
#include "FileSystem.h"
#include "Log.h"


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
    }

    void ModelShaderVS::Initialize()
    {
        AddShaderParameterBuffer(CViewShaderParameterBuffer::Instance);
        const char* path = (GActiveRendererType == RendererType::OpenGL) ? "..\\dev\\data\\shader\\model_gl.vert"
                                                                          : "..\\dev\\data\\shader\\testVS.shader";
        LoadShaderFromFile(VERTEX_SHADER, path);
    }

    ModelShaderPS::ModelShaderPS()
    {
    }

    ModelShaderPS::~ModelShaderPS()
    {
    }

    void ModelShaderPS::Initialize()
    {
        AddShaderParameterBuffer(CViewShaderParameterBuffer::Instance);
        const char* path = (GActiveRendererType == RendererType::OpenGL) ? "..\\dev\\data\\shader\\model_gl.frag"
                                                                          : "..\\dev\\data\\shader\\testPS2.shader";
        LoadShaderFromFile(PIXEL_SHADER, path);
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