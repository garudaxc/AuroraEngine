#include "Core/stdheader.h"
#include "Core/Log.h"
#include "Scene/TangentSpace.h"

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

static bool TestTangents()
{
    const Vector3f normal{0, 0, 1};
    const std::vector<TangentCorner> triangle{
        {{0, 0, 0}, normal, {0, 0}},
        {{1, 0, 0}, normal, {1, 0}},
        {{0, 1, 0}, normal, {0, 1}},
    };
    auto corners = triangle;
    for (auto corner : triangle)
    {
        corner.uv.x = -corner.uv.x;
        corners.push_back(corner);
    }
    for (auto corner : triangle)
    {
        corner.uv = {2 + corner.uv.y, -corner.uv.x};
        corners.push_back(corner);
    }
    for (auto corner : triangle)
    {
        corner.uv = {0, 0};
        corners.push_back(corner);
    }
    for (auto corner : triangle)
    {
        corner.position = {0, 0, 0};
        corners.push_back(corner);
    }
    const Vector3f hardNormal{0, 0.70710678f, 0.70710678f};
    corners.insert(corners.end(), {
        {{0, 0, 0}, hardNormal, {0, 0}},
        {{0, 1, -1}, hardNormal, {1, 0}},
        {{-1, 0, 0}, hardNormal, {0, 1}},
    });
    const auto tangents = ComputeCornerTangents(corners);
    for (size_t i = 0; i < 3; ++i)
    {
        if (tangents[i].x != 1 || tangents[i].w != 1 ||
            tangents[i + 3].x != -1 || tangents[i + 3].w != -1 ||
            tangents[i + 6].y != 1 || tangents[i + 6].w != 1 ||
            tangents[i + 9].w != 0 || tangents[i + 12].w != 0 ||
            tangents[i + 15].x != 0 || tangents[i + 15].y < 0.70f || tangents[i + 15].w != 1)
            return false;
    }
    const Vector3f positions[] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    const Vector3f normals[] = {normal, normal, normal};
    const Vector2f uv[] = {{0, 0}, {1, 0}, {0, 1}};
    const std::uint32_t indices[] = {0, 1, 2};
    Vector4f indexed[3];
    CalculateTangentArray(3, positions, normals, uv, 1, indices, indexed);
    return indexed[0].x == 1 && indexed[0].w == 1 && indexed[2].x == 1 && indexed[2].w == 1;
}

static void TestLogSafety()
{
    GLog->Info("Pre-initialize log call");
    GLog->Initialize();
    const std::string longMessage(1024, 'x');
    GLog->Info("%s", longMessage.c_str());
    GLog->Finalize();
    GLog->Warning("Post-finalize log call");
}

int main()
{
    TestLogSafety();
    TestParseMinimal();
    TestPreprocessorIfDef();
    if (!TestTangents())
    {
        std::fprintf(stderr, "ShaderSystemTest: tangent generation failed\n");
        return 1;
    }
    std::printf("ShaderSystemTest: ok\n");
    return 0;
}
