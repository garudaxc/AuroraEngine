#include "FbxScene.h"
#include "FbxTextureRouting.h"
#include "TextureChannelScript.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace
{
int gFailures = 0;
void Check(bool condition, const char* expr, int line)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL (line %d): %s\n", line, expr);
        ++gFailures;
    }
}
#define GA_CHECK(cond) Check((cond), #cond, __LINE__)

bool Near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

void TestTextureChannelScript()
{
    using namespace FbxViewer::ChannelScript;
    constexpr auto scalar = ValueType::Scalar;
    constexpr auto vec3 = ValueType::Vec3;
    const Bindings bindings{
        {"Mask", "Glow", "Normal"},
        {{"roughnessScale", scalar}, {"roughnessBias", scalar}, {"emissiveColor", vec3}, {"normalStrength", scalar}},
        {{"roughness", scalar}, {"metallic", scalar}, {"opacity", scalar}, {"emissive", vec3}, {"normal", vec3}},
        {{"square", {scalar}, scalar, [](const Value* args) noexcept {
            const auto x = args[0].components[0];
            return Value{ValueType::Scalar, {x * x}};
        }}},
    };

    Diagnostic error;
    const auto check = Program::Compile(
        "// Whitespace, line endings, and assignment delimiters\r\n"
        "roughness = clamp01((1 - Mask.a) * $roughnessScale + $roughnessBias)\n"
        "metallic = Mask.R; opacity = (2 + 3 * 4 - 10) / 8 + square(.5)\n"
        "emissive = Glow.g * $emissiveColor * 2\n"
        "normal = decodeNormal(rgb(Normal.r, Normal.g, Mask.g), $normalStrength, 1)\n", bindings, error);
    GA_CHECK(check.has_value());
    if (!check)
    {
        std::fprintf(stderr, "script error at %zu:%zu: %s\n", error.line, error.column, error.message.c_str());
        return;
    }
    const auto& outputs = check->Outputs();
    GA_CHECK(outputs.size() == 5);
    if (outputs.size() != 5)
        return;
    GA_CHECK(outputs[0].variable.name == "roughness" && outputs[0].variable.type == scalar);
    GA_CHECK(outputs[0].textures == std::vector<std::size_t>{0});
    GA_CHECK((outputs[0].parameters == std::vector<std::size_t>{0, 1}));
    GA_CHECK((outputs[4].textures == std::vector<std::size_t>{2, 0}));
    GA_CHECK(outputs[4].parameters == std::vector<std::size_t>{3});

    const std::vector<Value> samples{
        {ValueType::Vec4, {0.4f, 1.0f, 0.0f, 0.25f}},
        {ValueType::Vec4, {0.0f, 0.75f, 0.0f, 1.0f}},
        {ValueType::Vec4, {128.0f / 255.0f, 1.0f, 1.0f, 1.0f}},
    };
    auto parameters = std::vector<Value>{{scalar, {0.8f}}, {scalar, {0.0f}}, {vec3, {1.0f, 0.5f, 2.0f}}, {scalar, {1.0f}}};
    std::vector<Value> stack;
    Value result;
    GA_CHECK(check->Evaluate(0, samples, parameters, stack, result) && Near(result.components[0], 0.6f));
    GA_CHECK(check->Evaluate(1, samples, {}, stack, result) && Near(result.components[0], 0.4f));
    GA_CHECK(check->Evaluate(2, {}, {}, stack, result) && Near(result.components[0], 0.75f));
    GA_CHECK(check->Evaluate(3, samples, parameters, stack, result));
    GA_CHECK(result.type == vec3 && Near(result.components[0], 1.5f) && Near(result.components[1], 0.75f) &&
        Near(result.components[2], 3.0f));
    GA_CHECK(check->Evaluate(4, samples, parameters, stack, result));
    GA_CHECK(Near(result.components[0], 0.0f) && Near(result.components[1], -std::sqrt(0.5f)) &&
        Near(result.components[2], std::sqrt(0.5f)));

    parameters[0].components[0] = 0.4f;
    GA_CHECK(check->Evaluate(0, samples, parameters, stack, result) && Near(result.components[0], 0.3f));
    parameters[3].components[0] = 0.0f;
    GA_CHECK(check->Evaluate(4, samples, parameters, stack, result) && Near(result.components[2], 1.0f));
    GA_CHECK(!check->Evaluate(0, {}, parameters, stack, result));
    parameters[0].type = vec3;
    GA_CHECK(!check->Evaluate(0, samples, parameters, stack, result));
    GA_CHECK(!check->Evaluate(outputs.size(), samples, parameters, stack, result));

    const auto division = Program::Compile("opacity = -4 / 0 + 1e-2", bindings, error);
    GA_CHECK(division && division->Evaluate(0, {}, {}, stack, result) && Near(result.components[0], 0.01f));
    GA_CHECK(!Program::Compile("opacity = 1\nmetallic = Mask.x", bindings, error));
    GA_CHECK(error.line == 2 && error.column == 17 && error.output == "metallic");
    GA_CHECK(!Program::Compile("normal = rgb(Mask.rg, 0, 1)", bindings, error));
    GA_CHECK(error.message.find("signature") != std::string::npos);
    GA_CHECK(!Program::Compile("normal = Mask.rg + Mask.rgb", bindings, error));
    GA_CHECK(!Program::Compile("metallic = $unknown", bindings, error));
    GA_CHECK(!Program::Compile("metallic = Other.r", bindings, error));
    GA_CHECK(!Program::Compile("metallic = Mask.rgb", bindings, error));
    GA_CHECK(!Program::Compile("metallic = 1; metallic = 0", bindings, error));
    GA_CHECK(!Program::Compile("metallic = clamp01(1", bindings, error));
    GA_CHECK(!Program::Compile("metallic = " + std::string(140, '(') + "1" + std::string(140, ')'), bindings, error));
}

void TestFbxTextureRouting()
{
    using namespace FbxViewer;
    using namespace FbxViewer::ChannelScript;
    const auto scalar = ValueType::Scalar;
    auto preset = std::make_shared<TextureRoutePreset>();
    TextureRouteInput mask, detail;
    mask.name = "Mask";
    mask.imported = RouteMetallic;
    mask.srgb = true;
    detail.name = "Detail";
    detail.imported = RouteRoughness;
    preset->inputs = {mask, detail};
    preset->parameters = {{"scale", {scalar, {0.8f}}, 0.0f, 1.0f}};
    preset->script = "roughness = (1 - Mask.a) * $scale\n"
        "metallic = Mask.r\nopacity = Mask.a * Detail.r\nemissive = rgb(3, 2, 1)\nao = Detail.r";
    Diagnostic error;
    const auto program = Program::Compile(preset->script,
        {{"Mask", "Detail"}, {{"scale", scalar}},
            {{"roughness", scalar}, {"metallic", scalar}, {"opacity", scalar}, {"emissive", ValueType::Vec3},
                {"ao", scalar}}, {}}, error);
    GA_CHECK(program.has_value());
    if (!program)
        return;
    preset->program = *program;

    TextureRouteRequest request;
    request.preset = preset;
    request.modelPath = std::filesystem::path(GA_TEST_ASSETS_DIR) / "fbx/cube.fbx";
    auto& draw = request.draws.emplace_back();
    draw.slot = RouteSlot{0, 0};
    draw.hasUv0 = true;
    draw.imported[RouteMetallic] = {std::make_shared<TextureImage>(TextureImage{2, 1, {128, 0, 0, 64, 128, 0, 0, 255}}),
        "mask-v1", "Mask.png"};
    draw.imported[RouteRoughness] = {std::make_shared<TextureImage>(TextureImage{1, 1, {128, 0, 0, 255}}),
        "detail-v1", "Detail.png"};
    TextureRouteCache cache;
    const auto initial = cache.Generate(request);
    GA_CHECK(initial.error.empty() && initial.draws.size() == 1);
    if (initial.draws.empty())
        return;
    const auto& first = initial.draws.front();
    const auto read = [](const std::shared_ptr<const RoutedPixels>& texture, std::size_t index = 0) {
        return DirectX::PackedVector::XMConvertHalfToFloat(texture->pixels[index]);
    };
    GA_CHECK(first.images[RouteOpacity]->width == 2);
    GA_CHECK(Near(read(first.images[RouteOpacity]), (64.0f / 255) * (128.0f / 255), 0.0005f));
    GA_CHECK(Near(read(first.images[RouteOpacity], 1), 128.0f / 255, 0.0005f));
    GA_CHECK(Near(read(first.images[RouteMetallic]), 0.21586f, 0.0005f));
    GA_CHECK(Near(read(first.images[RouteRoughness]), (1 - 64.0f / 255) * 0.8f, 0.0005f));
    GA_CHECK(read(first.images[RouteEmissive]) == 3.0f);
    GA_CHECK(Near(read(first.images[RouteAo]), 128.0f / 255, 0.0005f));

    const auto hit = cache.Generate(request);
    GA_CHECK(hit.draws.size() == 1 && hit.draws.front().images == first.images);
    request.overrides[*draw.slot] = {{scalar, {0.4f}}};
    const auto changed = cache.Generate(request);
    GA_CHECK(changed.draws.size() == 1);
    if (changed.draws.empty())
        return;
    GA_CHECK(changed.draws.front().images[RouteRoughness] != first.images[RouteRoughness]);
    GA_CHECK(changed.draws.front().images[RouteOpacity] == first.images[RouteOpacity]);
    GA_CHECK(changed.draws.front().images[RouteAo] == first.images[RouteAo]);

    draw.hasUv0 = false;
    const auto withoutUv0 = cache.Generate(request);
    GA_CHECK(withoutUv0.draws.size() == 1);
    if (withoutUv0.draws.empty())
        return;
    const auto& fallback = withoutUv0.draws.front();
    GA_CHECK(read(fallback.images[RouteOpacity]) == 1.0f && read(fallback.images[RouteAo]) == 1.0f);
    GA_CHECK(read(fallback.images[RouteMetallic]) == 0.0f && read(fallback.images[RouteRoughness]) == 0.5f);
    GA_CHECK(read(fallback.images[RouteEmissive]) == 3.0f);
    GA_CHECK(fallback.diagnostic.find("UV0 unavailable") != std::string::npos);

    draw.hasUv0 = true;
    draw.imported[RouteRoughness] = {};
    const auto missing = cache.Generate(request);
    GA_CHECK(missing.draws.size() == 1);
    if (!missing.draws.empty())
        GA_CHECK(read(missing.draws.front().images[RouteAo]) == 1.0f);
}

void TestFbxSceneAndIpc()
{
    const std::filesystem::path cubePath = std::filesystem::path(GA_TEST_ASSETS_DIR) / "fbx" / "cube.fbx";
    std::string error;
    const auto scene = FbxViewer::LoadFbx(cubePath, error);
    GA_CHECK(scene.has_value());
    if (scene)
    {
        GA_CHECK(scene->meshCount == 1);
        GA_CHECK(scene->meshInstanceCount == 1);
        GA_CHECK(scene->indices.size() / 3 == 12);
    }
}
}

int main()
{
    TestTextureChannelScript();
    TestFbxTextureRouting();
    TestFbxSceneAndIpc();
    return gFailures ? 1 : 0;
}
