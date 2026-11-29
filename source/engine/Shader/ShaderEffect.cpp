#include "Shader/ShaderEffect.h"

#include "Core/Log.h"
#include "OpenGL/OpenGLShaderLibrary.h"
#include "OpenGL/glad.h"
#include "Shader/Shader.h"
#include "Shader/ShaderSystem/AuroraShaderLoader.h"

namespace Aurora
{

namespace
{

class OpenGLShaderEffect final : public ShaderEffect
{
public:
    explicit OpenGLShaderEffect(String name)
        : name_(std::move(name))
    {
    }

    bool Init(const String& shaderAssetPath)
    {
        AuroraLoadedShaderStages loaded;
        const AuroraShaderError err = AuroraLoadShaderAssetFromFile(shaderAssetPath, RendererType::OpenGL, loaded);
        if (!err.ok)
        {
            if (GLog != nullptr)
            {
                GLog->Error("OpenGLShaderEffect: failed to load aurashader \"%s\": %s",
                            shaderAssetPath.c_str(),
                            err.message.c_str());
            }
            return false;
        }

        if (!vs_.InitFromShaderCode(BaseShader::VERTEX_SHADER, shaderAssetPath + "#vs", loaded.vertexSource))
        {
            return false;
        }
        if (!ps_.InitFromShaderCode(BaseShader::PIXEL_SHADER, shaderAssetPath + "#ps", loaded.pixelSource))
        {
            return false;
        }

        auto* vo = static_cast<GPUShaderObjectOGL*>(vs_.mDeviceHandle);
        auto* fo = static_cast<GPUShaderObjectOGL*>(ps_.mDeviceHandle);
        if (vo == nullptr || fo == nullptr)
        {
            return false;
        }

        program_ = CombineGLSingleStagePrograms(vo->program, fo->program);
        if (program_ == 0)
        {
            if (GLog != nullptr)
            {
                GLog->Error("OpenGLShaderEffect: failed to link program for \"%s\"", shaderAssetPath.c_str());
            }
            return false;
        }
        return true;
    }

    ~OpenGLShaderEffect() override
    {
        if (program_ != 0)
        {
            glDeleteProgram(static_cast<GLuint>(program_));
            program_ = 0;
        }
    }

    const String& GetName() const override { return name_; }
    RendererType GetRendererType() const override { return RendererType::OpenGL; }

    bool HasParameter(const String& name, ShaderValueType expectedType) const override
    {
        const GLint loc = FindUniformLocation(name);
        if (loc < 0)
        {
            return false;
        }
        (void)expectedType;
        return true;
    }

    void BindProgram() const override
    {
        if (GRenderDevice != nullptr)
        {
            GRenderDevice->BindGraphicsProgram(program_);
        }
    }

    bool ApplyParameter(const String& name, const ShaderValue& value) const override
    {
        const GLint loc = FindUniformLocation(name);
        if (loc < 0)
        {
            return false;
        }

        switch (value.type)
        {
        case ShaderValueType::Float:
            glUniform1f(loc, value.vec.x);
            return true;
        case ShaderValueType::Float2:
            glUniform2f(loc, value.vec.x, value.vec.y);
            return true;
        case ShaderValueType::Float3:
            glUniform3f(loc, value.vec.x, value.vec.y, value.vec.z);
            return true;
        case ShaderValueType::Float4:
            glUniform4f(loc, value.vec.x, value.vec.y, value.vec.z, value.vec.w);
            return true;
        case ShaderValueType::Matrix4x4:
        {
            Matrix4f t = value.mat;
            t.TransposeSelf();
            glUniformMatrix4fv(loc, 1, GL_FALSE, t.Ptr());
            return true;
        }
        case ShaderValueType::Texture2D:
        case ShaderValueType::Sampler:
            // Texture binding path is not wired in this milestone.
            return false;
        }
        return false;
    }

private:
    GLint FindUniformLocation(const String& name) const
    {
        auto it = uniformLocationCache_.find(name);
        if (it != uniformLocationCache_.end())
        {
            return it->second;
        }
        const GLint loc = glGetUniformLocation(static_cast<GLuint>(program_), name.c_str());
        uniformLocationCache_[name] = loc;
        return loc;
    }

private:
    String name_;
    BaseShader vs_;
    BaseShader ps_;
    uint32 program_ = 0;
    mutable map<String, GLint> uniformLocationCache_;
};

}  // namespace

ShaderEffectPtr CreateShaderEffectFromAsset(const String& shaderAssetPath, RendererType rendererType)
{
    if (rendererType != RendererType::OpenGL)
    {
        if (GLog != nullptr)
        {
            GLog->Warning("CreateShaderEffectFromAsset: only OpenGL is supported currently.");
        }
        return nullptr;
    }

    auto effect = make_shared<OpenGLShaderEffect>(shaderAssetPath);
    if (!effect->Init(shaderAssetPath))
    {
        return nullptr;
    }
    return effect;
}

}  // namespace Aurora
