#include "Core/stdheader.h"

#include "Shader/ShaderSystem/AuroraShaderParser.h"
#include "Shader/ShaderSystem/AuroraShaderPreprocessor.h"

#include <cstdio>

using namespace Aurora;

static void TestParseMinimal()
{
    const char* src = R"(
Shader "Test"
{
    Properties { float4 _C = (1, 2, 3, 4); }
    VertexShader GLSL { void main() { gl_Position = vec4(0); } }
    PixelShader GLSL { void main() { } }
}
)";
    AuroraShaderDocument doc;
    AuroraShaderError e = AuroraParseShaderAsset(String(src), String("test"), doc);
    assert(e.ok);
    assert(doc.shaderName == "Test");
    assert(doc.properties.size() == 1);
    assert(doc.properties[0].name == "_C");
    assert(doc.hasVertex && doc.hasPixel);
}

static void TestPreprocessorIfDef()
{
    const char* src = "#ifdef AURORA_PLATFORM_OPENGL\nline_ok\n#endif\n";
    AuroraPreprocessorOptions opts;
    opts.defines.push_back(make_pair(String("AURORA_PLATFORM_OPENGL"), String("1")));
    AuroraShaderError err;
    String out = AuroraPreprocessShaderSource(String(src), opts, err);
    assert(err.ok);
    assert(out.find("line_ok") != String::npos);
}

int main()
{
    TestParseMinimal();
    TestPreprocessorIfDef();
    std::printf("ShaderSystemTest: ok\n");
    return 0;
}
