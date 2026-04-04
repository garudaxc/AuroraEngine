#pragma once

#include "Types.h"

namespace Aurora
{

class BaseShader;

struct GLSLBuildOptions
{
    String versionLine;
    String preambleAfterVersion;
};

inline GLSLBuildOptions DefaultDesktopGLSLBuildOptions()
{
    GLSLBuildOptions o;
    o.versionLine = "#version 460\n";
    return o;
}

inline GLSLBuildOptions DefaultGLES31GLSLBuildOptions()
{
    GLSLBuildOptions o;
    o.versionLine = "#version 310 es\n";
    o.preambleAfterVersion = "precision highp float;\nprecision highp int;\n";
    return o;
}

class CShaderCodeDataBase
{
public:
    void Initialize();

    map<String, String> mShaderCode;
};

CShaderCodeDataBase& GetOpenGLShaderCodeDatabase();
void InitializeOpenGLShaderCodeDatabase();

String BuildGLSLShaderSource(const String& baseCode,
                             const String& shaderName,
                             const Array<pair<string, string>>& defines,
                             const CShaderCodeDataBase& includeDb,
                             const GLSLBuildOptions& opts);

void CollectGLProgramUniformInfomation(unsigned int program, BaseShader* InShader);
void GLSLUniformInfoTest(unsigned int InProgram);

String GetGLShaderInfoLog(unsigned int shader);
String GetGLProgramInfoLog(unsigned int program);

uint32 CreateCompiledSingleShaderGLProgram(const String& buildCode, BaseShader* InShader);

}  // namespace Aurora
