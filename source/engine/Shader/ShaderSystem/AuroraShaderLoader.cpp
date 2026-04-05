#include "Shader/ShaderSystem/AuroraShaderLoader.h"
#include "Shader/ShaderSystem/AuroraShaderParser.h"
#include "Shader/ShaderSystem/AuroraShaderPreprocessor.h"
#include "Resource/FileSystem.h"
#include "Core/Log.h"
#include "System/Platform.h"
#include "Shader/Shader.h"

namespace Aurora
{

namespace
{

String ParentDirectory(const String& filePath)
{
    const size_t s = filePath.find_last_of("/\\");
    if (s == String::npos)
    {
        return String();
    }
    return filePath.substr(0, s);
}

void AppendPlatformDefines(RendererType renderer, AuroraShaderApi stageApi, AuroraPreprocessorOptions& opts)
{
    if (renderer == RendererType::OpenGL)
    {
        opts.defines.push_back(make_pair(String("AURORA_PLATFORM_OPENGL"), String("1")));
    }
    else if (renderer == RendererType::DirectX11)
    {
        opts.defines.push_back(make_pair(String("AURORA_PLATFORM_D3D11"), String("1")));
    }

    if (stageApi == AuroraShaderApi::GLSL)
    {
        opts.defines.push_back(make_pair(String("AURORA_API_GLSL"), String("1")));
    }
    else
    {
        opts.defines.push_back(make_pair(String("AURORA_API_HLSL"), String("1")));
    }
}

bool ApiMatchesRenderer(RendererType renderer, AuroraShaderApi api, AuroraShaderError& err, const String& path)
{
    if (renderer == RendererType::OpenGL && api != AuroraShaderApi::GLSL)
    {
        err = AuroraShaderFail("OpenGL requires GLSL shader blocks for this path", path, 0);
        return false;
    }
    if (renderer == RendererType::DirectX11 && api != AuroraShaderApi::HLSL)
    {
        err = AuroraShaderFail("DirectX11 requires HLSL shader blocks for this path", path, 0);
        return false;
    }
    return true;
}

}  // namespace

AuroraShaderError AuroraLoadShaderAssetFromFile(const String& path, RendererType renderer, AuroraLoadedShaderStages& out)
{
    out = AuroraLoadedShaderStages{};
    if (GFileSys == nullptr)
    {
        return AuroraShaderFail("GFileSys is null", path, 0);
    }

    FilePtr file(GFileSys->OpenFile(path, false));
    if (!file)
    {
        return AuroraShaderFail(String("Cannot open shader asset: ") + path, path, 0);
    }

    const String text = file->ReadAsString();
    AuroraShaderDocument doc;
    AuroraShaderError pe = AuroraParseShaderAsset(text, path, doc);
    if (!pe.ok)
    {
        return pe;
    }

    if (!doc.hasVertex || !doc.hasPixel)
    {
        return AuroraShaderFail("Shader asset must contain VertexShader and PixelShader blocks", path, 0);
    }

    AuroraShaderError ae;
    if (!ApiMatchesRenderer(renderer, doc.vertex.api, ae, path))
    {
        return ae;
    }
    if (!ApiMatchesRenderer(renderer, doc.pixel.api, ae, path))
    {
        return ae;
    }

    AuroraPreprocessorOptions vOpts;
    vOpts.mainFileDirectory = ParentDirectory(path);
    if (GPlatform != nullptr)
    {
        vOpts.includeRoots.push_back(GPlatform->GetShaderFilePath());
    }
    AppendPlatformDefines(renderer, doc.vertex.api, vOpts);

    AuroraShaderError perr;
    out.vertexSource = AuroraPreprocessShaderSource(doc.vertex.source, vOpts, perr);
    if (!perr.ok)
    {
        return perr;
    }

    AuroraPreprocessorOptions pOpts = vOpts;
    pOpts.defines.clear();
    AppendPlatformDefines(renderer, doc.pixel.api, pOpts);

    out.pixelSource = AuroraPreprocessShaderSource(doc.pixel.source, pOpts, perr);
    if (!perr.ok)
    {
        return perr;
    }

    out.document = std::move(doc);
    return AuroraShaderOk();
}

void AuroraApplyPropertyDefaults(CShaderParameterContainer& container, const vector<AuroraShaderProperty>& properties)
{
    for (const AuroraShaderProperty& prop : properties)
    {
        ShaderParameterBase* param = container.FindParameter(prop.name);
        if (param == nullptr)
        {
            if (GLog != nullptr)
            {
                GLog->Warning("AuroraApplyPropertyDefaults: no parameter binding \"%s\"", prop.name.c_str());
            }
            continue;
        }

        switch (prop.type)
        {
        case AuroraPropertyType::Float:
            if (param->GetType() != ShaderParameterBase::FLOAT)
            {
                break;
            }
            container.SetParameterFloat(prop.name, prop.defaultValue[0]);
            break;
        case AuroraPropertyType::Float2:
            if (param->GetType() != ShaderParameterBase::FLOAT2)
            {
                break;
            }
            container.SetParameterFloat2(prop.name, Vector2f(prop.defaultValue[0], prop.defaultValue[1]));
            break;
        case AuroraPropertyType::Float3:
            if (param->GetType() != ShaderParameterBase::FLOAT3)
            {
                break;
            }
            container.SetParameterFloat3(prop.name,
                                         Vector3f(prop.defaultValue[0], prop.defaultValue[1], prop.defaultValue[2]));
            break;
        case AuroraPropertyType::Float4:
            if (param->GetType() != ShaderParameterBase::FLOAT4)
            {
                break;
            }
            container.SetParameterFloat4(
                prop.name,
                Vector4f(prop.defaultValue[0], prop.defaultValue[1], prop.defaultValue[2], prop.defaultValue[3]));
            break;
        case AuroraPropertyType::Matrix4x4:
            if (param->GetType() != ShaderParameterBase::MATRIX4X4)
            {
                break;
            }
            container.SetParameterMatrix(prop.name, Matrix4f(prop.defaultValue));
            break;
        }
    }
}

}  // namespace Aurora
