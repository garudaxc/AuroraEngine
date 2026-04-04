#include "FileSystem.h"
#include "Shader.h"
#include "Log.h"
#include "Renderer.h"
#include "PlatformWin.h"
#include "OpenGLContextWGL.h"
#include "glad.h"

namespace Aurora
{

    char const* glErrorString(GLenum const err) noexcept
    {
        switch (err)
        {
            // opengl 2 errors (8)
            case GL_NO_ERROR:
                return "GL_NO_ERROR";

        case GL_INVALID_ENUM:
            return "GL_INVALID_ENUM";

        case GL_INVALID_VALUE:
            return "GL_INVALID_VALUE";

        case GL_INVALID_OPERATION:
            return "GL_INVALID_OPERATION";

        case GL_STACK_OVERFLOW:
            return "GL_STACK_OVERFLOW";

        case GL_STACK_UNDERFLOW:
            return "GL_STACK_UNDERFLOW";

        case GL_OUT_OF_MEMORY:
            return "GL_OUT_OF_MEMORY";

        default:
                assert(!"unknown error");
            return nullptr;
        }
    }

    bool TestNoGLError(const String& Message = "")
    {
        GLenum err;
        bool NoError = true;
        while((err = glGetError()) != GL_NO_ERROR)
        {
            GLog->Error("GL error : %s (%s)", glErrorString(err), Message.c_str());
            NoError = false;
        }

        return NoError;
    }

    
    class CShaderCodeDataBase
    {
    public:
        void Initialize()
        {
            const String ShaderPath = GPlatform->GetShaderFilePath();
            auto ShaderFiles = GPlatform->ListFile(ShaderPath, "*.shader");

            for(auto& fileName : ShaderFiles)
            {
                String fullPath = FileSystem::CombinePath(ShaderPath, fileName);
                FilePtr file(GFileSys->OpenFile(fullPath, false));

                String ShaderCode = file->ReadAsString();

                mShaderCode.insert(make_pair(Util::StringToLower(fileName), ShaderCode));
            }            
        }

        map<String, String> mShaderCode;
        
    };


    class GLRenderDevice : public IRenderDevice
    {
    public:
        ~GLRenderDevice() override;
        GPUShaderObject* CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader) override;
        Texture* CreateTexture(File* file) override;
        Texture* CreateTexture(Texture::Type type, const Texture::Desc& desc) override;
        RenderTarget* CreateRenderTarget(const RenderTarget::Desc& desc) override;
        void Clear(int clearMask, const Color& clearColor, float fDepth, uint8 nStencil) override;
        void Present() override;
        CGPUGeometryBuffer* CreateGeometryBuffer(const CGeometry* InGeometry, CVertexFactory* InVertexFactory) override;
        GPUShaderParameterBuffer* CreateShaderParameterBuffer(CShaderParameterBuffer* InBuffer) override;
        void UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer* InBuffer, const Array<int8>& InData) override;
        RenderTarget* GetFrameBuffer() override;
        RenderTarget* GetDepthStencil() override;
        void GetFrameBufferSize(uint& nWidth, uint& nHeight) override;
        void SetRenderTarget(uint idx, RenderTarget* pRenderTarget) override;
        void SetDepthStencil(RenderTarget* pDepthStencil) override;
        void SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil) override;
        void ExecuteOperator(const RenderOperator& op) override;
        void BindVertexShader(GPUShaderObject* shaderHandle) override;
        void BindPixelShader(GPUShaderObject* shaderHandle) override;
        Handle CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings) override;
        void BindTexture(Handle binding, Texture* texture) override;

        RenderStateObject* CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend, BlendOp op, uint8 WriteMask, bool AlphaToCoverageEnable) override;
        void BindBlendState(RenderStateObject* handle, const Color& BlendFactor) override;
        RenderStateObject* CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode, FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable) override;
        void BindRasterizerState(RenderStateObject* handle) override;

    private:
    };


    CShaderCodeDataBase     ShaderCodeDataBase;

    
    GLRenderDevice::~GLRenderDevice()
    {
    }
    
    static GLRenderDevice GLRenderDevice;
    

    
    bool CreateOpenGLDevice(CScreen* InScreen)
    {
        HWND MainWnd = GetHWNDFromScreen(InScreen);

        RectSize ScreenSize = InScreen->GetSize();

        if (!InitializeOpenGLDeviceWGL(MainWnd, ScreenSize.Width, ScreenSize.Height))
        {
            GLog->Error("InitializeOpenGLDeviceWGL failed!");
            return false;
        }

        ShaderCodeDataBase.Initialize();
        
        GRenderDevice = &GLRenderDevice;
        
        return true;
    }



    struct ShaderMarcoDefine
    {
        String Name;
        String Vaue;        
    };


    class GLShaderCodeBuilder
    {
    public:
        GLShaderCodeBuilder(const String& InBaseCode, const String& InName)
            : mBaseCode(InBaseCode),
            mName(InName)
        {
        }

        const String IncludeIndentifier = "#include";

        static String GetIncludeNameFromString(const String& line)
        {
            const size_t start = line.find_first_of("\"<");
            const size_t end = line .find_last_of("\">");

            if(start == String::npos || end == String::npos)
            {
                return "";
            }

            return Util::StringToLower(line.substr(start + 1, end - start - 1));
        }

        void IncludeCode(StringStream& InStream, const String& InCode)
        {            
            std::istringstream codeStream(InCode);
            String line;

            int NumLine = 0;
            while (std::getline(codeStream, line))
            {
                // Look for the new shader include identifier
                if (line.find(IncludeIndentifier) != String::npos)
                {
                    const String target = GetIncludeNameFromString(line);
                    if(target.empty())
                    {
                        GLog->Warning("can not analysis include line \"%s\" in shader %s", line.c_str(), mName.c_str());
                        continue;                        
                    }

                    const auto found = mIncludeTargets.find(target);
                    if(found == mIncludeTargets.end())
                    {
                        GLog->Warning("can not find include \"%s\" in shader %s", target.c_str(), mName.c_str());
                        continue; 
                    }

                    if(found->second)
                    {
                        InStream << "// include " << target << "\r";
                        IncludeCode(InStream, *found->second);
                        InStream << "\r" << "// end include " << target << "\r";

                        // 一个文件只能include一次，否则可能会无限递归
                        found->second = nullptr;                        
                    }

                }
                else
                {
                    InStream << line << "\n";
                }                
            }
        }

        String Build(const CShaderCodeDataBase* IncludeManager, const BaseShader* Shader)
        {            
            for(auto& code : IncludeManager->mShaderCode)
            {
                mIncludeTargets.insert(make_pair(code.first, &code.second));
            }

            StringStream stream;

            stream << "#version 460\n";

            // for(auto& marco : mMarcos)
            // {
            //     stream << "#define " << marco.first << " " << marco.second << "\r";
            // }

            IncludeCode(stream, mBaseCode);

            return stream.str();
        }


        const String& mBaseCode;
        const String& mName;
        Array<pair<string, string>> mMarcos;
        std::map<const String, const String*> mIncludeTargets;
    };

    void GLSLUniformInfoTest(GLuint InProgram)
    {        
        glUseProgram(InProgram);

        int numUniform = 0;

        glGetProgramiv(InProgram, GL_ACTIVE_UNIFORMS, &numUniform);
        printf("active uniforms %d\n", numUniform);

        {
            for (int Index = 0; Index < numUniform; Index++)
            {
                char Name[256];
                int Size;
                GLenum type;
            
                glGetActiveUniform(InProgram, Index, sizeof(Name), NULL, &Size, &type, Name);
                printf("\t uniform %d %s size %d\n", Index, Name, Size);
            }        
        }
    
        glGetProgramiv(InProgram, GL_ACTIVE_ATTRIBUTES, &numUniform);
        printf("GL_ACTIVE_ATTRIBUTES %d\n", numUniform);
    
        glGetProgramiv(InProgram, GL_ACTIVE_UNIFORM_BLOCKS, &numUniform);
        printf("GL_ACTIVE_UNIFORM_BLOCKS %d\n", numUniform);

        {
            for (int Index = 0; Index < numUniform; Index++)
            {
                char Name[256];
                int Size;
                GLenum type;
            
                glGetActiveUniformBlockName(InProgram, Index, sizeof(Name), NULL, Name);
                printf("\t uniform block %d %s\n", Index, Name);

                int DataSize, SubUniforms;
                glGetActiveUniformBlockiv(InProgram, Index, GL_UNIFORM_BLOCK_DATA_SIZE, &DataSize);
                glGetActiveUniformBlockiv(InProgram, Index, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &SubUniforms);

                printf("\t\tdata size %d, sub-uniforms %d\n", DataSize, SubUniforms);
            }
        
        }
        
        glGetProgramInterfaceiv(InProgram, GL_UNIFORM, GL_MAX_NUM_ACTIVE_VARIABLES, &numUniform);
        printf("program active uniforms %d\n", numUniform);

        int numUniformBlocks = 0;
        glGetProgramInterfaceiv(InProgram, GL_UNIFORM_BLOCK, GL_MAX_NUM_ACTIVE_VARIABLES, &numUniformBlocks);
        printf("program active uniform blocks %d\n", numUniformBlocks);

        int numInput = 0;
        glGetProgramInterfaceiv(InProgram, GL_PROGRAM_INPUT, GL_MAX_NUM_ACTIVE_VARIABLES, &numInput);
        printf("program active program input %d\n", numInput);     

        
        
        
        GLint numBlocks = 0;
        glGetProgramInterfaceiv(InProgram, GL_UNIFORM_BLOCK, GL_ACTIVE_RESOURCES, &numBlocks);
        const GLenum blockProperties[1] = {GL_NUM_ACTIVE_VARIABLES};
        const GLenum activeUnifProp[1] = {GL_ACTIVE_VARIABLES};
        const GLenum unifProperties[3] ={GL_NAME_LENGTH, GL_TYPE, GL_LOCATION};

        for(int blockIx = 0; blockIx < numBlocks; ++blockIx)
        {
            GLint numActiveUnifs = 0;
            glGetProgramResourceiv(InProgram, GL_UNIFORM_BLOCK, blockIx, 1, blockProperties, 1, NULL, &numActiveUnifs);

            if(!numActiveUnifs)
                continue;

            std::vector<GLint> blockUnifs(numActiveUnifs);
            glGetProgramResourceiv(InProgram, GL_UNIFORM_BLOCK, blockIx, 1, activeUnifProp, numActiveUnifs, NULL, &blockUnifs[0]);

            for(int unifIx = 0; unifIx < numActiveUnifs; ++unifIx)
            {
                GLint values[3];
                glGetProgramResourceiv(InProgram, GL_UNIFORM, blockUnifs[unifIx], 3, unifProperties, 3, NULL, values);

                // Get the name. Must use a std::vector rather than a std::string for C++03 standards issues.
                // C++11 would let you use a std::string directly.
                std::vector<char> nameData(values[0]);
                glGetProgramResourceName(InProgram, GL_UNIFORM, blockUnifs[unifIx], nameData.size(), NULL, &nameData[0]);
                std::string name(nameData.begin(), nameData.end() - 1);

                GLog->Info("GLSLUniformInfoTest name %s", name.c_str());
            }
        }
    }

    static int UniformDataSize(GLenum InUniformType)
    {
        switch (InUniformType)
        {
        case GL_FLOAT_VEC2:
        case GL_INT_VEC2:
            return 2 * sizeof(float);         
        case GL_FLOAT_VEC3:
        case GL_INT_VEC3:
            return 3 * sizeof(float);
        case GL_FLOAT_VEC4:
        case GL_INT_VEC4:
            return 4 * sizeof(float);
        case GL_FLOAT_MAT2:
            return 2 * 2 * sizeof(float);            
        case GL_FLOAT_MAT3:
            return 3 * 3 * sizeof(float);
        case GL_FLOAT_MAT4:
            return 4 * 4 * sizeof(float);
            
        case GL_FLOAT_MAT2x3:
        case GL_FLOAT_MAT3x2:
            return 2 * 3 * sizeof(float);
        case GL_FLOAT_MAT2x4:
        case GL_FLOAT_MAT4x2:
            return 2 * 4 * sizeof(float);
        case GL_FLOAT_MAT3x4:
        case GL_FLOAT_MAT4x3:
            return 3 * 4 * sizeof(float);

            default:
                assert(0);
        }

        return -1;
    }

    void CollectGLProgramUniformInfomation(GLuint program, BaseShader* InShader)
    {
        int numUniform = 0;

        glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &numUniform);
        GLog->Info("active uniforms %d\n", numUniform);

        {
            uint16 Offset = 0;
            for (int Index = 0; Index < numUniform; Index++)
            {
                char Name[256];
                int Size;
                GLenum type;

                glGetActiveUniform(program, Index, sizeof(Name), NULL, &Size, &type, Name);
                GLog->Info("\t uniform %d %s size %d\n", Index, Name, Size);

                auto ParameterBinding = InShader->FindParameter(String(Name));
                if (ParameterBinding)
                {
                    ParameterBinding->mSizeInByte = (uint16)UniformDataSize(type);
                    ParameterBinding->mOffset = Offset;
                    Offset += Size;
                }
                else
                {
                    GLog->Warning("Can't find parameter %s in %s", Name, InShader->pathname_.c_str());
                }

                InShader->mBufferMemory.resize(Offset);
            }
        }
        
    }

    class GPUShaderObjectOGL : public GPUShaderObject
    {
    public:
        GLuint program = 0;
    };
    

    GPUShaderObject* GLRenderDevice::CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader)
    {
        
        GLShaderCodeBuilder CodeBuilder(code.text, InShader->mName);
        CodeBuilder.mMarcos = code.defines;

        String buildCode = CodeBuilder.Build(&ShaderCodeDataBase, InShader);
        GLog->Info("shader code:");
        GLog->Info("%s", buildCode.c_str());

        GLog->Info("compile shader %s", code.name.c_str());

        {            
            GLuint glShader = glCreateShader(InShader->mType == BaseShader::VERTEX_SHADER ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);

            const char* data = buildCode.c_str();
            glShaderSource(glShader, 1, &data, NULL);
            glCompileShader(glShader);
            
            GLint state = 0;
            char errorMsg[512];
            glGetShaderiv(glShader, GL_COMPILE_STATUS, &state);
            if (state != GL_TRUE)
            {
                glGetShaderInfoLog(glShader, 512, NULL, errorMsg);
                GLog->Error("compile shader failed %s", InShader->mName.c_str());
                GLog->Error("%s", errorMsg);

                return nullptr;
            }

            GLuint program = glCreateProgram();
            // glProgramParameteri(program, GL_PROGRAM_SEPARABLE, GL_TRUE);
            glAttachShader(program, glShader);
            glLinkProgram(program);
            glGetProgramiv(program, GL_LINK_STATUS, &state);
            if (state != GL_TRUE)
            {
                glGetProgramInfoLog(program, 512, NULL, errorMsg);
                GLog->Error("gl link program  failed %s", InShader->mName.c_str());
                GLog->Error("%s", errorMsg);

                return nullptr;
            }
            // GLSLUniformInfoTest(program);

            CollectGLProgramUniformInfomation(program, InShader);
            
            auto ShaderObject = new GPUShaderObjectOGL();
            ShaderObject->program = program;

            glDetachShader(program, glShader);
            glDeleteShader(glShader);
            
            return ShaderObject;
        }

    }
    
    Texture* GLRenderDevice::CreateTexture(File* file)
    {
        return nullptr;
    }
    
    Texture* GLRenderDevice::CreateTexture(Texture::Type type, const Texture::Desc& desc)
    {
        return nullptr;
    }
    
    RenderTarget* GLRenderDevice::CreateRenderTarget(const RenderTarget::Desc& desc)
    {
        return nullptr;
    }
    
    void GLRenderDevice::Clear(int clearMask, const Color& clearColor, float fDepth, uint8 nStencil)
    {        
        glClearColor(clearColor.r, clearColor.g, clearColor.b, clearColor.a);

        glClearDepthf(fDepth);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    
    void GLRenderDevice::Present()
    {
        glFlush();
    }

    class CGPUGeometryBufferGL : public CGPUGeometryBuffer
    {
    public:    
        GLuint mVertexBuffer = -1;
        GLuint mIndexBuffer = -1;
        GLenum IndexType;
    };
    
#define BUFFER_OFFSET(offset) reinterpret_cast<GLvoid*>(offset)
    CGPUGeometryBuffer* GLRenderDevice::CreateGeometryBuffer(const CGeometry* InGeometry, CVertexFactory* InVertexFactory)
    {        
        GLuint vertexBuffer;
        GLuint indexBuffer;
        
        vector<int8> vertexData;
        InGeometry->PrepareVertexData(vertexData, InVertexFactory->mVertexLayouts);
        
        glGenBuffers(1, &vertexBuffer);
        glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
        glBufferData(GL_ARRAY_BUFFER, (ptrdiff_t)vertexData.size(), vertexData.data(), GL_STATIC_DRAW);

        {
            int Index = 0;
            int Offset = 0;
            uint Stride = InVertexFactory->GetStride();
            for(auto& VertexItem : InVertexFactory->mVertexLayouts)
            {
                uint NumElement = Vertex::NumElement((Vertex::ElemType)(VertexItem.type));
                glEnableVertexAttribArray(Index);
                glVertexAttribPointer(Index, (int)NumElement, GL_FLOAT, GL_FALSE, Stride, BUFFER_OFFSET(Offset));
                Offset += CGeometry::GetSizeOfType((Vertex::ElemType)VertexItem.type);
            }            
        }
        
        //
        // glEnableVertexAttribArray(1);
        // glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(MyVertex), BUFFER_OFFSET(12));
        //
        // glEnableVertexAttribArray(2);
        // glVertexAttribPointer(2, 2, GL_FLOAT,  GL_FALSE, sizeof(MyVertex), BUFFER_OFFSET(28));

        vector<int8> IndexData;
        InGeometry->PrepareIndexData(IndexData);
        
        glGenBuffers(1, &indexBuffer);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, IndexData.size(), IndexData.data(), GL_STATIC_DRAW);

        glBindVertexArray(0);
        
        if(!TestNoGLError("GLRenderDevice::CreateGeometryBuffer"))
        {
            return nullptr;
        }

        CGPUGeometryBufferGL* GPUBuffer = new CGPUGeometryBufferGL();
        GPUBuffer->mVertexBuffer = vertexBuffer;
        GPUBuffer->mIndexBuffer = indexBuffer;

        assert(InGeometry->GetIndexStride() > 0);
        GPUBuffer->IndexType = InGeometry->GetIndexStride() == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
        
        return GPUBuffer;
    }
    
    GPUShaderParameterBuffer* GLRenderDevice::CreateShaderParameterBuffer(CShaderParameterBuffer* InBuffer)
    {
        return new GPUShaderParameterBuffer();
    }
    
    void GLRenderDevice::UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer* InBuffer, const Array<int8>& InData)
    {
        IRenderDevice::UpdateGPUShaderParameterBuffer(InBuffer, InData);
    }

    RenderTarget* GLRenderDevice::GetFrameBuffer()
    {
        return nullptr;
    }
    
    RenderTarget* GLRenderDevice::GetDepthStencil()
    {
        return nullptr;
    }
    
    void GLRenderDevice::GetFrameBufferSize(uint& nWidth, uint& nHeight)
    {
        
    }
    
    void GLRenderDevice::SetRenderTarget(uint idx, RenderTarget* pRenderTarget)
    {
    }
    
    void GLRenderDevice::SetDepthStencil(RenderTarget* pDepthStencil)
    {
    }
    
    void GLRenderDevice::SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil)
    {
    }
    
    void GLRenderDevice::ExecuteOperator(const RenderOperator& op)
    {
        auto GeometryBuffer = static_cast<CGPUGeometryBufferGL*>(op.GeometryBuffer);
        
        glBindVertexArray(GeometryBuffer->mVertexBuffer);
	    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, GeometryBuffer->mIndexBuffer);        
        
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, nullptr);
        
        // glBindVertexArray(0);
    }
    
    
    void GLRenderDevice::BindVertexShader(GPUShaderObject* shaderHandle)
    {
    }
    
    void GLRenderDevice::BindPixelShader(GPUShaderObject* shaderHandle)
    {
    }
    
    Handle GLRenderDevice::CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings)
    {
        return 0;
    }
    
    void GLRenderDevice::BindTexture(Handle binding, Texture* texture)
    {
    }
    
    RenderStateObject* GLRenderDevice::CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend, BlendOp op, uint8 WriteMask, bool AlphaToCoverageEnable)
    {
        return new RenderStateObject();
    }

    
    void GLRenderDevice::BindBlendState(RenderStateObject* handle, const Color& BlendFactor)
    {
    }

    
    RenderStateObject* GLRenderDevice::CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode, FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable)
    {
        return new RenderStateObject;
    }
    
    void GLRenderDevice::BindRasterizerState(RenderStateObject* handle)
    {
    }

    struct VertexLayoutInfo
    {
        
    };
    static vector<VertexLayoutInfo*>  VertexLayouts_;
    
    
}
