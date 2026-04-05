#include "Core/stdheader.h"
#include "OpenGL/OpenGLShaderLibrary.h"
#include "Shader/Shader.h"
#include "Resource/FileSystem.h"
#include "Core/Log.h"
#include "System/Platform.h"
#include "System/Util.h"

#include <cstdio>
#include <map>
#include <sstream>
#include <vector>

#if defined(__ANDROID__)
#include <GLES3/gl31.h>
#else
#include "OpenGL/glad.h"
#endif

namespace Aurora
{

namespace
{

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
        const size_t end = line.find_last_of("\">");

        if (start == String::npos || end == String::npos)
        {
            return "";
        }

        String includeName = line.substr(start + 1, end - start - 1);
        Util::StringToLower(includeName);
        return includeName;
    }

    void IncludeCode(StringStream& InStream, const String& InCode)
    {
        std::istringstream codeStream(InCode);
        String line;

        while (std::getline(codeStream, line))
        {
            if (!line.empty() && line.back() == '\r')
            {
                line.pop_back();
            }
            if (line.find(IncludeIndentifier) != String::npos)
            {
                const String target = GetIncludeNameFromString(line);
                if (target.empty())
                {
                    GLog->Warning("can not analysis include line \"%s\" in shader %s", line.c_str(), mName.c_str());
                    continue;
                }

                const auto found = mIncludeTargets.find(target);
                if (found == mIncludeTargets.end())
                {
                    GLog->Warning("can not find include \"%s\" in shader %s", target.c_str(), mName.c_str());
                    continue;
                }

                if (found->second)
                {
                    InStream << "// include " << target << "\r";
                    IncludeCode(InStream, *found->second);
                    InStream << "\r"
                             << "// end include " << target << "\r";

                    found->second = nullptr;
                }
            }
            else
            {
                InStream << line << "\n";
            }
        }
    }

    String Build(const CShaderCodeDataBase* IncludeManager, const GLSLBuildOptions& opts)
    {
        for (auto& code : IncludeManager->mShaderCode)
        {
            mIncludeTargets.insert(make_pair(code.first, &code.second));
        }

        StringStream stream;

        stream << opts.versionLine;
        if (!opts.preambleAfterVersion.empty())
        {
            stream << opts.preambleAfterVersion;
        }

        for (const auto& macro : mMarcos)
        {
            stream << "#define " << macro.first << " " << macro.second << "\n";
        }

        IncludeCode(stream, mBaseCode);

        return stream.str();
    }

    const String& mBaseCode;
    const String& mName;
    Array<pair<string, string>> mMarcos;
    std::map<const String, const String*> mIncludeTargets;
};

int UniformDataSize(GLenum InUniformType)
{
    switch (InUniformType)
    {
    case GL_FLOAT:
        return static_cast<int>(sizeof(float));
    case GL_INT:
    case GL_UNSIGNED_INT:
    case GL_BOOL:
        return static_cast<int>(sizeof(int));

    case GL_FLOAT_VEC2:
    case GL_INT_VEC2:
        return 2 * static_cast<int>(sizeof(float));
    case GL_FLOAT_VEC3:
    case GL_INT_VEC3:
        return 3 * static_cast<int>(sizeof(float));
    case GL_FLOAT_VEC4:
    case GL_INT_VEC4:
        return 4 * static_cast<int>(sizeof(float));
    case GL_FLOAT_MAT2:
        return 2 * 2 * static_cast<int>(sizeof(float));
    case GL_FLOAT_MAT3:
        return 3 * 3 * static_cast<int>(sizeof(float));
    case GL_FLOAT_MAT4:
        return 4 * 4 * static_cast<int>(sizeof(float));

    case GL_FLOAT_MAT2x3:
    case GL_FLOAT_MAT3x2:
        return 2 * 3 * static_cast<int>(sizeof(float));
    case GL_FLOAT_MAT2x4:
    case GL_FLOAT_MAT4x2:
        return 2 * 4 * static_cast<int>(sizeof(float));
    case GL_FLOAT_MAT3x4:
    case GL_FLOAT_MAT4x3:
        return 3 * 4 * static_cast<int>(sizeof(float));

    case GL_SAMPLER_2D:
    case GL_SAMPLER_CUBE:
    case GL_SAMPLER_3D:
        /// CPU parameter buffer does not store sampler slots in this path; size 0 avoids bogus layout.
        return 0;

    default:
        assert(0);
    }

    return -1;
}

}  // namespace

CShaderCodeDataBase& GetOpenGLShaderCodeDatabase()
{
    static CShaderCodeDataBase s_db;
    return s_db;
}

void InitializeOpenGLShaderCodeDatabase()
{
    GetOpenGLShaderCodeDatabase().Initialize();
}

void CShaderCodeDataBase::Initialize()
{
    if (GFileSys == nullptr)
    {
        if (GLog != nullptr)
        {
            GLog->Warning("CShaderCodeDataBase::Initialize: GFileSys is null, shader include library is empty");
        }
        return;
    }

    const String ShaderPath = GPlatform->GetShaderFilePath();
    auto ShaderFiles = GPlatform->ListFile(ShaderPath, "*.shader");

    for (auto& fileName : ShaderFiles)
    {
        String fullPath = FileSystem::CombinePath(ShaderPath, fileName);
        FilePtr file(GFileSys->OpenFile(fullPath, false));
        if (!file)
        {
            GLog->Warning("CShaderCodeDataBase::Initialize: cannot open \"%s\"", fullPath.c_str());
            continue;
        }

        String ShaderCode = file->ReadAsString();
        if (ShaderCode.empty())
        {
            GLog->Warning("CShaderCodeDataBase::Initialize: empty shader library file \"%s\"", fullPath.c_str());
        }

        mShaderCode.insert(make_pair(Util::StringToLower(fileName), ShaderCode));
    }
}

String BuildGLSLShaderSource(const String& baseCode,
                             const String& shaderName,
                             const Array<pair<string, string>>& defines,
                             const CShaderCodeDataBase& includeDb,
                             const GLSLBuildOptions& opts)
{
    GLShaderCodeBuilder builder(baseCode, shaderName);
    builder.mMarcos = defines;
    return builder.Build(&includeDb, opts);
}

String GetGLShaderInfoLog(unsigned int shader)
{
    GLint len = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
    if (len <= 1)
    {
        return String();
    }
    std::vector<char> buf(static_cast<size_t>(len));
    GLsizei written = 0;
    glGetShaderInfoLog(shader, len, &written, buf.data());
    return String(buf.data());
}

String GetGLProgramInfoLog(unsigned int program)
{
    GLint len = 0;
    glGetProgramiv(program, GL_INFO_LOG_LENGTH, &len);
    if (len <= 1)
    {
        return String();
    }
    std::vector<char> buf(static_cast<size_t>(len));
    GLsizei written = 0;
    glGetProgramInfoLog(program, len, &written, buf.data());
    return String(buf.data());
}

void GLSLUniformInfoTest(unsigned int InProgram)
{
    GLuint program = static_cast<GLuint>(InProgram);
    glUseProgram(program);

    int numUniform = 0;

    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &numUniform);
    printf("active uniforms %d\n", numUniform);

    {
        for (int Index = 0; Index < numUniform; Index++)
        {
            char Name[256];
            int Size;
            GLenum type;

            glGetActiveUniform(program, Index, sizeof(Name), NULL, &Size, &type, Name);
            printf("\t uniform %d %s size %d\n", Index, Name, Size);
        }
    }

    glGetProgramiv(program, GL_ACTIVE_ATTRIBUTES, &numUniform);
    printf("GL_ACTIVE_ATTRIBUTES %d\n", numUniform);

    glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &numUniform);
    printf("GL_ACTIVE_UNIFORM_BLOCKS %d\n", numUniform);

    {
        for (int Index = 0; Index < numUniform; Index++)
        {
            char Name[256];

            glGetActiveUniformBlockName(program, Index, sizeof(Name), NULL, Name);
            printf("\t uniform block %d %s\n", Index, Name);

            int DataSize, SubUniforms;
            glGetActiveUniformBlockiv(program, Index, GL_UNIFORM_BLOCK_DATA_SIZE, &DataSize);
            glGetActiveUniformBlockiv(program, Index, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &SubUniforms);

            printf("\t\tdata size %d, sub-uniforms %d\n", DataSize, SubUniforms);
        }
    }

    glGetProgramInterfaceiv(program, GL_UNIFORM, GL_MAX_NUM_ACTIVE_VARIABLES, &numUniform);
    printf("program active uniforms %d\n", numUniform);

    int numUniformBlocks = 0;
    glGetProgramInterfaceiv(program, GL_UNIFORM_BLOCK, GL_MAX_NUM_ACTIVE_VARIABLES, &numUniformBlocks);
    printf("program active uniform blocks %d\n", numUniformBlocks);

    int numInput = 0;
    glGetProgramInterfaceiv(program, GL_PROGRAM_INPUT, GL_MAX_NUM_ACTIVE_VARIABLES, &numInput);
    printf("program active program input %d\n", numInput);

    GLint numBlocks = 0;
    glGetProgramInterfaceiv(program, GL_UNIFORM_BLOCK, GL_ACTIVE_RESOURCES, &numBlocks);
    const GLenum blockProperties[1] = {GL_NUM_ACTIVE_VARIABLES};
    const GLenum activeUnifProp[1] = {GL_ACTIVE_VARIABLES};
    const GLenum unifProperties[3] = {GL_NAME_LENGTH, GL_TYPE, GL_LOCATION};

    for (int blockIx = 0; blockIx < numBlocks; ++blockIx)
    {
        GLint numActiveUnifs = 0;
        glGetProgramResourceiv(program, GL_UNIFORM_BLOCK, blockIx, 1, blockProperties, 1, NULL, &numActiveUnifs);

        if (!numActiveUnifs)
            continue;

        std::vector<GLint> blockUnifs(static_cast<size_t>(numActiveUnifs));
        glGetProgramResourceiv(program, GL_UNIFORM_BLOCK, blockIx, 1, activeUnifProp, numActiveUnifs, NULL, &blockUnifs[0]);

        for (int unifIx = 0; unifIx < numActiveUnifs; ++unifIx)
        {
            GLint values[3];
            glGetProgramResourceiv(program, GL_UNIFORM, blockUnifs[static_cast<size_t>(unifIx)], 3, unifProperties, 3, NULL, values);

            std::vector<char> nameData(static_cast<size_t>(values[0]));
            glGetProgramResourceName(program, GL_UNIFORM, blockUnifs[static_cast<size_t>(unifIx)], static_cast<GLsizei>(nameData.size()), NULL, &nameData[0]);
            std::string name(nameData.begin(), nameData.end() - 1);

            GLog->Info("GLSLUniformInfoTest name %s", name.c_str());
        }
    }
}

void CollectGLProgramUniformInfomation(unsigned int program, BaseShader* InShader)
{
    GLuint glprog = static_cast<GLuint>(program);
    int numUniform = 0;

    glGetProgramiv(glprog, GL_ACTIVE_UNIFORMS, &numUniform);
    GLog->Info("active uniforms %d\n", numUniform);

    {
        /// `Size` from glGetActiveUniform is the number of array elements (>=1), not bytes.
        uint32 Offset = 0;
        for (int Index = 0; Index < numUniform; Index++)
        {
            char Name[256];
            int Size;
            GLenum type;

            glGetActiveUniform(glprog, Index, sizeof(Name), NULL, &Size, &type, Name);
            GLog->Info("\t uniform %d %s size %d\n", Index, Name, Size);

            auto ParameterBinding = InShader->FindParameter(String(Name));
            if (ParameterBinding)
            {
                const int elemBytes = UniformDataSize(type);
                if (elemBytes < 0)
                {
                    GLog->Warning("Unknown uniform type 0x%x for %s", static_cast<unsigned>(type), Name);
                    InShader->mBufferMemory.resize(static_cast<size_t>(Offset));
                    continue;
                }
                if (elemBytes == 0)
                {
                    /// Samplers etc.: no CPU buffer bytes in this layout.
                    InShader->mBufferMemory.resize(static_cast<size_t>(Offset));
                    continue;
                }

                const uint32 totalBytes = static_cast<uint32>(elemBytes) * static_cast<uint32>(Size);
                if (totalBytes > 65535u)
                {
                    GLog->Warning("Uniform %s exceeds parameter buffer offset range", Name);
                    InShader->mBufferMemory.resize(static_cast<size_t>(Offset));
                    continue;
                }

                ParameterBinding->mSizeInByte = static_cast<uint16>(totalBytes);
                ParameterBinding->mOffset = static_cast<uint16>(Offset);
                Offset += totalBytes;
            }
            else
            {
                GLog->Warning("Can't find parameter %s in %s", Name, InShader->pathname_.c_str());
            }

            InShader->mBufferMemory.resize(static_cast<size_t>(Offset));
        }
    }
}

uint32 CreateCompiledSingleShaderGLProgram(const String& buildCode, BaseShader* InShader)
{
    const GLenum glShaderStage =
        InShader->mType == BaseShader::VERTEX_SHADER ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;

    GLuint glShader = glCreateShader(glShaderStage);

    const char* data = buildCode.c_str();
    glShaderSource(glShader, 1, &data, NULL);
    glCompileShader(glShader);

    GLint state = 0;
    glGetShaderiv(glShader, GL_COMPILE_STATUS, &state);
    if (state != GL_TRUE)
    {
        String log = GetGLShaderInfoLog(glShader);
        GLog->Error("compile shader failed %s", InShader->mName.c_str());
        GLog->Error("%s", log.c_str());
        glDeleteShader(glShader);
        return 0;
    }

    GLuint glprogram = glCreateProgram();
    glAttachShader(glprogram, glShader);

#if defined(__ANDROID__)
    // GLES：仅含 VS 或仅含 FS 的 program 不允许 link；保留 attach 的 shader，供 CombineGLSingleStagePrograms 再拼成完整 program。
    // 不在此收集 uniform（未 link 的 program 上查询不可靠）；合并后再用最终 program（若需要可扩展）。
    (void)glShader;
    return static_cast<uint32>(glprogram);
#else
    glLinkProgram(glprogram);
    glGetProgramiv(glprogram, GL_LINK_STATUS, &state);
    if (state != GL_TRUE)
    {
        String log = GetGLProgramInfoLog(glprogram);
        GLog->Error("gl link program  failed %s", InShader->mName.c_str());
        GLog->Error("%s", log.c_str());
        glDetachShader(glprogram, glShader);
        glDeleteShader(glShader);
        glDeleteProgram(glprogram);
        return 0;
    }

    CollectGLProgramUniformInfomation(static_cast<unsigned int>(glprogram), InShader);

    // 保留 shader 仍挂接在 program 上，便于 CombineGLSingleStagePrograms 取出同一 GL shader 对象再并入新 program。
    (void)glShader;

    return static_cast<uint32>(glprogram);
#endif
}

uint32 CombineGLSingleStagePrograms(uint32 vertexOnlyProgram, uint32 fragmentOnlyProgram)
{
    GLuint vp = static_cast<GLuint>(vertexOnlyProgram);
    GLuint fp = static_cast<GLuint>(fragmentOnlyProgram);

    GLint vCount = 0;
    GLint fCount = 0;
    glGetProgramiv(vp, GL_ATTACHED_SHADERS, &vCount);
    glGetProgramiv(fp, GL_ATTACHED_SHADERS, &fCount);
    if (vCount < 1 || fCount < 1)
    {
        if (GLog != nullptr)
        {
            GLog->Error("CombineGLSingleStagePrograms: expected attached shaders in both programs");
        }
        return 0;
    }

    std::vector<GLuint> va(static_cast<size_t>(vCount));
    std::vector<GLuint> fa(static_cast<size_t>(fCount));
    GLsizei w = 0;
    glGetAttachedShaders(vp, vCount, &w, va.data());
    glGetAttachedShaders(fp, fCount, &w, fa.data());

    GLuint vsObj = 0;
    GLuint fsObj = 0;
    for (GLsizei i = 0; i < vCount; ++i)
    {
        GLint t = 0;
        glGetShaderiv(va[static_cast<size_t>(i)], GL_SHADER_TYPE, &t);
        if (t == GL_VERTEX_SHADER)
        {
            vsObj = va[static_cast<size_t>(i)];
            break;
        }
    }
    for (GLsizei i = 0; i < fCount; ++i)
    {
        GLint t = 0;
        glGetShaderiv(fa[static_cast<size_t>(i)], GL_SHADER_TYPE, &t);
        if (t == GL_FRAGMENT_SHADER)
        {
            fsObj = fa[static_cast<size_t>(i)];
            break;
        }
    }

    if (vsObj == 0 || fsObj == 0)
    {
        if (GLog != nullptr)
        {
            GLog->Error("CombineGLSingleStagePrograms: missing VS or FS shader object");
        }
        return 0;
    }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vsObj);
    glAttachShader(prog, fsObj);
    glLinkProgram(prog);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok != GL_TRUE)
    {
        String log = GetGLProgramInfoLog(prog);
        if (GLog != nullptr)
        {
            GLog->Error("CombineGLSingleStagePrograms: link failed");
            GLog->Error("%s", log.c_str());
        }
        glDeleteProgram(prog);
        return 0;
    }

    return static_cast<uint32>(prog);
}

}  // namespace Aurora
