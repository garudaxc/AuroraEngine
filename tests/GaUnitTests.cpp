#include "Animation/SkeletalAnimation.h"
#include "Core/CVarConfig.h"
#include "Core/Config.h"
#include "Core/Timer.h"
#include "Math/MathFunction.h"
#include "Math/Matrix.h"
#include "Math/Quaternion.h"
#include "Render/BloomPass.h"
#include "Render/RenderState.h"
#include "Render/Renderer.h"
#include "Render/ShadowRender.h"
#include "Resource/FileSystem.h"
#include "Scene/AABB.h"
#include "Scene/TangentSpace.h"
#include "Shader/ShaderAsset.h"
#include "System/Platform.h"
#include "System/Util.h"

#if defined(GA_HAS_FBXVIEWER_CORE)
#include "FbxPreviewIpc.h"
#include "FbxScene.h"
#include "FbxTextureRouting.h"
#include "TextureChannelScript.h"
#include <DirectXPackedVector.h>
#endif

#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{

using namespace Aurora;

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

bool NearVec3(const Vector3f& a, const Vector3f& b, float eps = 1e-4f)
{
    return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
}

void TestCVarConfig()
{
    CVar<bool> toggle{"test.Toggle", true, CVarFlags::Engine};
    CVar<std::int32_t> count{"test.Count", 4, CVarFlags::Application};
    CVar<float> size{"test.Size", 18.0f, CVarFlags::Application, {12.0f, 32.0f}};
    CVar<std::string> label{"test.Label", "", CVarFlags::Application};
    auto& registry = GetCommandSystem();
    auto* existing = registry.FindFloatCVar("test.Size");
    GA_CHECK(existing && existing->Get() == 18.0f);
    GA_CHECK(&registry.RegisterFloatCVar("test.Size", 20.0f, 12.0f, 32.0f) == existing);
    GA_CHECK(registry.ListCVarNames(CVarFlags::Application) ==
        (CVarNameList{"test.Count", "test.Label", "test.Size"}));
    GA_CHECK(registry.ListCVarNames(CVarFlags::Engine) == (CVarNameList{"test.Toggle"}));

    const auto directory = std::filesystem::temp_directory_path() /
        ("aurora-cvars-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!std::filesystem::create_directory(directory))
    {
        GA_CHECK(false);
        return;
    }
    const auto path = directory / "initial.cfg";
    const auto exported = directory / "exported.cfg";
    GA_CHECK(LoadCVarConfig(path).status == CVarConfigStatus::Missing);
    GA_CHECK(LoadCVarConfig(directory).status == CVarConfigStatus::ReadFailed);
    const std::string labelValue = u8" 材质\\quoted\" item\n";
    {
        std::ofstream file(path, std::ios::binary);
        file << "\xef\xbb\xbf; CVar test\r\n[Other]\r\ntest.Toggle=true\r\n"
            "[ConsoleVariables]\r\ntest.Toggle=false\r\ntest.Count=2147483648\r\ntest.Count=-23\r\n"
            "test.Unknown=2\r\ntest.Size=nan\r\ntest.Size=22\r\ntest.Size=40\r\n"
            "invalid line\r\ntest.Label=" << FormatCVarValue(labelValue) << "\r\n";
    }
    const auto loaded = LoadCVarConfig(path);
    GA_CHECK(loaded.status == CVarConfigStatus::Ok && loaded.applied == 4 && loaded.diagnostics.size() == 5);
    GA_CHECK(!toggle.Get() && count.Get() == -23 && size.Get() == 22.0f && label.Get() == labelValue);
    GA_CHECK(existing && existing->Get() == size.Get());
    GA_CHECK(registry.SetCVarText("test.Size", "26", CVarSource::CommandLine) == CVarSetResult::Applied);
    GA_CHECK(registry.SetCVarText("test.Size", "22", CVarSource::ConfigFile) == CVarSetResult::LowerPriority);
    const CVarNameList names{"test.Size", "test.Unknown", "test.Count", "test.Toggle", "test.Label", "test.Size"};
    const auto text = ExportCVarConfigText(names);
    GA_CHECK(text.status == CVarConfigStatus::Ok && text.unknownNames == (CVarNameList{"test.Unknown"}));
    GA_CHECK(text.count == 4 && text.text.find("[ConsoleVariables]\ntest.Size=26\n") == 0);
    GA_CHECK(ExportCVarConfigFile(exported, names, CVarFileMode::CreateIfMissing).status == CVarConfigStatus::Ok);
    GA_CHECK(ExportCVarConfigFile(exported, {"test.Size"}, CVarFileMode::CreateIfMissing).status ==
        CVarConfigStatus::AlreadyExists);
    GA_CHECK(ExportCVarConfigFile(exported, {"test.Unknown"}).status == CVarConfigStatus::NoEntries);
    GA_CHECK(registry.SetCVarText("test.Label", "\"\"", CVarSource::ConfigFile) == CVarSetResult::Applied);
    GA_CHECK(registry.SetCVarText("test.Count", "0", CVarSource::ConfigFile) == CVarSetResult::Applied);
    GA_CHECK(registry.SetCVarText("test.Toggle", "true", CVarSource::ConfigFile) == CVarSetResult::Applied);
    GA_CHECK(LoadCVarConfig(exported).applied == 3);
    GA_CHECK(!toggle.Get() && count.Get() == -23 && size.Get() == 26.0f && label.Get() == labelValue);

    std::filesystem::remove(exported);
    std::filesystem::remove(path);
    std::filesystem::remove(directory);
}

void TestConsoleCommands()
{
    CVar<float> size{"consoleTest.Size", 18.0f, CVarFlags::Application, {12.0f, 32.0f},
        "Font size for the test."};
    CVar<std::string> label{"consoleTest.Label", "", CVarFlags::Application};
    auto& registry = GetCommandSystem();
    GA_CHECK(registry.SetCVarText("consoleTest.Size", "20", CVarSource::ConfigFile) == CVarSetResult::Applied);
    GA_CHECK(registry.SetCVarText("consoleTest.Size", "16", CVarSource::CommandLine) == CVarSetResult::Applied);
    GA_CHECK(size.Set(17.0f));
    GA_CHECK(registry.ExecuteConsoleLine("cvar.list consoleTest.Size").lines ==
        (std::vector<std::string>{"consoleTest.Size = 17"}));
    GA_CHECK(registry.ExecuteConsoleLine("consoleTest.Size 24").success && size.Get() == 24.0f);
    GA_CHECK(size.Source() == CVarSource::Console && !size.Set(18.0f));
    const auto detail = registry.ExecuteConsoleLine("help consoleTest.Size");
    GA_CHECK(detail.success && detail.lines.size() == 2 && detail.lines[0].find("range [12, 32]") != std::string::npos &&
        detail.lines[1] == "Font size for the test.");
    const auto outside = registry.ExecuteConsoleLine("consoleTest.Size 40");
    GA_CHECK(!outside.success && size.Get() == 24.0f && outside.lines[0].find("validation") != std::string::npos);
    const auto malformed = registry.ExecuteConsoleLine("consoleTest.Size twenty");
    GA_CHECK(!malformed.success && malformed.lines[0].find("format") != std::string::npos);
    GA_CHECK(size.Set(18.0f, CVarPriority::OverrideConsole) && size.Get() == 18.0f);
    GA_CHECK(registry.SetCVarText("consoleTest.Size", "19", CVarSource::Console) == CVarSetResult::LowerPriority);
    const auto blocked = registry.ExecuteConsoleLine("consoleTest.Size 21");
    GA_CHECK(!blocked.success && blocked.lines[0].find("Code, priority OverrideConsole") != std::string::npos);
    const auto info = registry.DescribeCVar("consoleTest.Size");
    GA_CHECK(info && info->priority == CVarPriority::OverrideConsole && info->source == CVarSource::Code);
    GA_CHECK(size.Set(19.0f, CVarPriority::OverrideConsole) && size.Get() == 19.0f);

    const auto changedLabel = registry.ExecuteConsoleLine(R"(consoleTest.Label "a value with \"quotes\" and \\")");
    GA_CHECK(changedLabel.success);
    GA_CHECK(label.Get() == "a value with \"quotes\" and \\");
    const auto clearedLabel = registry.ExecuteConsoleLine(R"(consoleTest.Label "")");
    GA_CHECK(clearedLabel.success && label.Get().empty());

    const auto echo = [](const Arguments& args) -> CommandResult {
        if (args.NumArgs() != 3)
            return {false, {"Expected two arguments."}};
        return {true, {args.Args(1), args.Args(2)}};
    };
    ConsoleCommand declared{"consoleTest.echo", "Print two arguments.", echo};
    {
        auto scoped = registry.RegisterCommand("consoleTest.scoped", "Instance-owned.", echo);
        const auto result = registry.ExecuteConsoleLine(R"(consoleTest.scoped "two words" "")");
        GA_CHECK(result.success && result.lines == (std::vector<std::string>{"two words", ""}));
        GA_CHECK(registry.ListConsoleNames("consoleTest.s") == (std::vector<std::string>{"consoleTest.scoped"}));
        bool duplicate = false;
        try { auto again = registry.RegisterCommand("consoleTest.echo", "", echo); }
        catch (const std::invalid_argument&) { duplicate = true; }
        GA_CHECK(duplicate);
    }
    GA_CHECK(!registry.ExecuteConsoleLine("consoleTest.scoped").success);
    GA_CHECK(registry.ExecuteConsoleLine("help consoleTest.echo").lines ==
        (std::vector<std::string>{"Print two arguments."}));
    GA_CHECK(registry.ExecuteConsoleLine("cmd.list consoleTest.").lines ==
        (std::vector<std::string>{"consoleTest.echo"}));
    GA_CHECK(!registry.ExecuteConsoleLine("consoleTest.echo \"missing end").success);
    GA_CHECK(!registry.ExecuteConsoleLine("consoleTest.missing").success);
}

void TestMathAndAabb()
{
    const auto translate = Matrix4f::Translate({2.0f, -3.0f, 4.0f});
    auto rotate = Matrix4f::RotateZ(Mathf::HALF_PI);
    const auto composed = rotate * translate;
    const auto inverted = composed.Inverse();
    const Vector3f point{1.0f, 2.0f, 3.0f};
    const Vector3f roundTrip = (point * composed) * inverted;
    GA_CHECK(NearVec3(roundTrip, point));

    Quaternionf q;
    q.RotationAxis(Vector3f::UNIT_Z, Mathf::HALF_PI);
    q.Normalize();
    const Vector3f rotated = q.Transform(Vector3f::UNIT_X);
    GA_CHECK(NearVec3(rotated, Vector3f::UNIT_Y));

    AABB box;
    box.Merge({-1.0f, 0.0f, 2.0f});
    box.Merge({3.0f, 4.0f, -2.0f});
    GA_CHECK(NearVec3(box.vMin, {-1.0f, 0.0f, -2.0f}));
    GA_CHECK(NearVec3(box.vMax, {3.0f, 4.0f, 2.0f}));
    GA_CHECK(box.IsInside({1.0f, 2.0f, 0.0f}));
    GA_CHECK(!box.IsInside({4.0f, 2.0f, 0.0f}));
}

void TestSkeletalAnimation()
{
    using namespace Aurora::Animation;

    std::string error;
    GA_CHECK(!Skeleton::Create({{0, "cycle", {}}}, error));
    GA_CHECK(!Skeleton::Create({{-1, "root", {}}, {2, "bad_parent", {}}}, error));

    const auto skeleton = Skeleton::Create({
        {-1, "root", {{1.0f, 0.0f, 0.0f}, Quaternionf::IDENTITY, {1.0f, 1.0f, 1.0f}}},
        {0, "child", {{0.0f, 2.0f, 0.0f}, Quaternionf::IDENTITY, {1.0f, 1.0f, 1.0f}}},
    }, error);
    GA_CHECK(skeleton != nullptr);

    JointTrack rootTrack;
    rootTrack.translations = {{0.0, {0.0f, 0.0f, 0.0f}}, {1.0, {10.0f, 0.0f, 0.0f}}};
    JointTrack childTrack;
    childTrack.translations = {{0.0, {0.0f, 2.0f, 0.0f}}, {1.0, {0.0f, 6.0f, 0.0f}}};

    const auto clip = AnimationClip::Create(skeleton, 1.0, {rootTrack, childTrack}, error);
    GA_CHECK(clip != nullptr);

    std::vector<LocalTransform> pose;
    GA_CHECK(SamplePose(*clip, 0.5, pose));
    GA_CHECK(pose.size() == 2);
    GA_CHECK(NearVec3(pose[0].translation, {5.0f, 0.0f, 0.0f}));
    GA_CHECK(NearVec3(pose[1].translation, {0.0f, 4.0f, 0.0f}));

    std::vector<Matrix4f> skeletonMatrices;
    GA_CHECK(LocalToSkeleton(*skeleton, pose, skeletonMatrices));
    GA_CHECK(skeletonMatrices.size() == 2);
    const Vector3f childWorld = Vector3f::ZERO * skeletonMatrices[1];
    GA_CHECK(NearVec3(childWorld, {5.0f, 4.0f, 0.0f}));

    const auto binding = SkinBinding::Create(skeleton, {{1, Matrix4f::IDENTITY}}, error);
    GA_CHECK(binding != nullptr);
    std::vector<Matrix4f> skinMatrices;
    GA_CHECK(BuildSkinMatrices(*binding, *skeleton, skeletonMatrices, skinMatrices));
    GA_CHECK(skinMatrices.size() == 1);
    GA_CHECK(NearVec3(Vector3f::ZERO * skinMatrices[0], {5.0f, 4.0f, 0.0f}));

    AnimationPlayer player;
    GA_CHECK(player.Play(clip, PlaybackMode::Once));
    GA_CHECK(player.Update(0.5));
    GA_CHECK(!player.Finished());
    GA_CHECK(Near(static_cast<float>(player.Time()), 0.5f));
    GA_CHECK(player.Update(1.0));
    GA_CHECK(player.Finished());
    GA_CHECK(Near(static_cast<float>(player.Time()), 1.0f));

    player.SetMode(PlaybackMode::Loop);
    GA_CHECK(player.Seek(0.25));
    GA_CHECK(!player.Finished());
    GA_CHECK(player.Update(1.0));
    GA_CHECK(!player.Finished());
    GA_CHECK(Near(static_cast<float>(player.Time()), 0.25f));
}

void TestTangentSpace()
{
    const Vector3f normal{0.0f, 0.0f, 1.0f};
    const std::vector<TangentCorner> corners{
        {{0.0f, 0.0f, 0.0f}, normal, {0.0f, 0.0f}},
        {{1.0f, 0.0f, 0.0f}, normal, {1.0f, 0.0f}},
        {{0.0f, 1.0f, 0.0f}, normal, {0.0f, 1.0f}},
        {{0.0f, 0.0f, 0.0f}, normal, {0.0f, 0.0f}},
        {{1.0f, 0.0f, 0.0f}, normal, {-1.0f, 0.0f}},
        {{0.0f, 1.0f, 0.0f}, normal, {0.0f, 1.0f}},
        {{0.0f, 0.0f, 0.0f}, normal, {0.0f, 0.0f}},
        {{1.0f, 0.0f, 0.0f}, normal, {0.0f, 0.0f}},
        {{0.0f, 1.0f, 0.0f}, normal, {0.0f, 0.0f}},
    };
    const auto tangents = ComputeCornerTangents(corners);
    GA_CHECK(tangents.size() == 9);
    for (std::size_t i = 0; i < 3; ++i)
    {
        GA_CHECK(Near(tangents[i].x, 1.0f) && Near(tangents[i].w, 1.0f));
        GA_CHECK(Near(tangents[i + 3].x, -1.0f) && Near(tangents[i + 3].w, -1.0f));
        GA_CHECK(Near(tangents[i + 6].w, 0.0f));
    }
}

#if defined(GA_HAS_FBXVIEWER_CORE)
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

    std::optional<std::filesystem::path> activeModel;
    FbxViewer::WireframeMode wireframe = FbxViewer::WireframeMode::Off;
    const FbxViewer::PreviewIpcHooks hooks{
        [&](const std::filesystem::path& path, std::string& outError)
        {
            if (path.filename() == "missing.fbx")
            {
                outError = "file not found";
                return false;
            }
            activeModel = path;
            wireframe = FbxViewer::WireframeMode::Off;
            return true;
        },
        [&](FbxViewer::WireframeMode mode) { wireframe = mode; },
        [&]() { return activeModel; },
        [&]() { return wireframe; },
    };

    const auto state0 = FbxViewer::HandlePreviewIpcCommand("get_state", nlohmann::json::object(), hooks);
    GA_CHECK(std::holds_alternative<nlohmann::json>(state0));
    if (const auto* ok = std::get_if<nlohmann::json>(&state0))
    {
        GA_CHECK((*ok)["model_path"].is_null());
        GA_CHECK((*ok)["wireframe"] == "off");
    }

    const auto openBad = FbxViewer::HandlePreviewIpcCommand("open_model", {{"path", ""}}, hooks);
    GA_CHECK(std::holds_alternative<Aurora::NamedPipeError>(openBad));

    const auto openOk = FbxViewer::HandlePreviewIpcCommand(
        "open_model", {{"path", cubePath.u8string()}}, hooks);
    GA_CHECK(std::holds_alternative<nlohmann::json>(openOk));

    const auto setWire = FbxViewer::HandlePreviewIpcCommand("set_wireframe", {{"mode", "overlay"}}, hooks);
    GA_CHECK(std::holds_alternative<nlohmann::json>(setWire));
    if (const auto* ok = std::get_if<nlohmann::json>(&setWire))
    {
        GA_CHECK((*ok)["wireframe"] == "overlay");
    }

    const auto openMissing = FbxViewer::HandlePreviewIpcCommand(
        "open_model", {{"path", (cubePath.parent_path() / "missing.fbx").u8string()}}, hooks);
    GA_CHECK(std::holds_alternative<Aurora::NamedPipeError>(openMissing));
    GA_CHECK(activeModel.has_value());
    GA_CHECK(wireframe == FbxViewer::WireframeMode::Overlay);

    const auto badWire = FbxViewer::HandlePreviewIpcCommand("set_wireframe", {{"mode", "wire"}}, hooks);
    GA_CHECK(std::holds_alternative<Aurora::NamedPipeError>(badWire));

    const auto unknownCmd = FbxViewer::HandlePreviewIpcCommand("ping", nlohmann::json::object(), hooks);
    GA_CHECK(std::holds_alternative<Aurora::NamedPipeError>(unknownCmd));
}
#endif

void TestRhiDescriptorsAndShadowMath()
{
    const DepthStencilDesc dsDefault{};
    DepthStencilDesc dsNoWrite{};
    dsNoWrite.depthWrite = false;
    GA_CHECK(dsDefault == DepthStencilDesc{});
    GA_CHECK(!(dsDefault == dsNoWrite));
    GA_CHECK(dsDefault.depthEnable && dsDefault.depthWrite && dsDefault.depthFunc == CompareFunc::Less);

    const BlendDesc blendOpaque{};
    BlendDesc blendAlpha{};
    blendAlpha.blendEnable = true;
    blendAlpha.srcBlend = BlendFactor::SrcAlpha;
    blendAlpha.destBlend = BlendFactor::InvSrcAlpha;
    GA_CHECK(blendOpaque == BlendDesc{});
    GA_CHECK(!(blendOpaque == blendAlpha));
    GA_CHECK(!blendOpaque.blendEnable && blendOpaque.writeMask == 0x0F);

    RenderOutputStateSnapshot snapA{};
    snapA.handles[0] = 0x1234;
    snapA.viewport[2] = 1024.0f;
    RenderOutputStateSnapshot snapB = snapA;
    GA_CHECK(snapA == snapB);
    snapB.handles[5] = 3;
    GA_CHECK(!(snapA == snapB));

    AABB bounds(Vector3f(-1.0f, -1.0f, -1.0f), Vector3f(1.0f, 1.0f, 1.0f));
    Matrix4f worldToClip = Matrix4f::IDENTITY;
    GA_CHECK(FitDirectionalShadow(bounds, Vector3f(0.5f, -0.7f, 1.0f), 1024, worldToClip));
    GA_CHECK(!FitDirectionalShadow(bounds, Vector3f::ZERO, 1024, worldToClip));

    ShaderAsset asset{};
    asset.id = "unit-test-shader";
    asset.pass = ShadowCasterPass;
    GA_CHECK(asset.pass == std::string("ShadowCaster"));
}

void TestTimer()
{
    Timer timer;
    timer.Reset();
    GA_CHECK(!timer.IsStopped());
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    const float t1 = timer.GetTime();
    const float dt1 = timer.GetElapsedTime();
    GA_CHECK(t1 > 0.0f && dt1 > 0.0f);

    timer.Stop();
    GA_CHECK(timer.IsStopped());
    const float frozen = timer.GetTime();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    GA_CHECK(Near(timer.GetTime(), frozen, 1e-6f));
    GA_CHECK(Near(timer.GetElapsedTime(), 0.0f, 1e-6f));

    timer.Start();
    GA_CHECK(!timer.IsStopped());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    GA_CHECK(timer.GetTime() > frozen);
}

void TestPlatformThreadAndLock()
{
    ILock* lock = CreateThreadLock();
    GA_CHECK(lock != nullptr);
    {
        LockObject outer(lock);
        LockObject inner(lock);
    }
    lock->Release();

    struct CounterTask : public ITask
    {
        std::atomic<int> count{0};
        void Run(void* param) override
        {
            const int delta = param != nullptr ? *static_cast<const int*>(param) : 1;
            count.fetch_add(delta);
        }
    };

    int two = 2;
    CounterTask autoTask;
    IThread* autoThread = CreateThread(&autoTask, &two, true);
    GA_CHECK(autoThread != nullptr);
    autoThread->FinishAllTasks(5000);
    GA_CHECK(autoTask.count.load() == 2);
    GA_CHECK(autoThread->GetState() == TS_FINISHED);
    autoThread->Release();

    CounterTask queuedTask;
    IThread* worker = CreateThread(nullptr, nullptr, false);
    GA_CHECK(worker != nullptr);
    for (int i = 0; i < 5; ++i)
    {
        worker->AddTask(&queuedTask, nullptr);
    }
    worker->FinishAllTasks(5000);
    GA_CHECK(queuedTask.count.load() == 5);
    GA_CHECK(worker->GetState() == TS_FINISHED);
    worker->Release();
}

void TestUtilProcessPathName()
{
    Config::Initialize();
    const String assetPath = Util::ProcessPathName("Asset:Model\\TestMesh.gltf");
    const String expectedAsset = Config::Get()->GetAssetPath() + "Model/TestMesh.gltf";
    GA_CHECK(assetPath == expectedAsset);

    const String resPath = Util::ProcessPathName("Resource:Textures\\Diffuse_01.PNG");
    const String expectedRes = Config::Get()->GetResourcePath() + "Textures/Diffuse_01.PNG";
    GA_CHECK(resPath == expectedRes);
    Config::Finalize();
}

void TestBloomSettingsAndMipChain()
{
    using namespace Aurora;

    BloomSettings defaults;
    GA_CHECK(defaults.IsActive());

    BloomSettings disabled = defaults;
    disabled.enabled = false;
    GA_CHECK(!disabled.IsActive());

    BloomSettings zeroIntensity = defaults;
    zeroIntensity.intensity = 0.0f;
    GA_CHECK(!zeroIntensity.IsActive());

    BloomSettings dirty;
    dirty.threshold = -2.0f;
    dirty.softKnee = 3.0f;
    dirty.intensity = std::numeric_limits<float>::quiet_NaN();
    dirty.scatter = 2.5f;
    dirty.filterRadius = 0.1f;
    dirty.clampMax = std::numeric_limits<float>::infinity();
    dirty.maxMipCount = 99u;
    dirty.tint = Vector3f(-1.0f, std::numeric_limits<float>::quiet_NaN(), 20.0f);
    const BloomSettings clean = dirty.Sanitized();
    GA_CHECK(clean.threshold == 0.0f);
    GA_CHECK(clean.softKnee == 1.0f);
    GA_CHECK(std::abs(clean.intensity - 0.25f) < 1e-6f);
    GA_CHECK(std::abs(clean.scatter - 0.95f) < 1e-6f);
    GA_CHECK(std::abs(clean.filterRadius - 0.5f) < 1e-6f);
    GA_CHECK(std::abs(clean.clampMax - 64.0f) < 1e-6f);
    GA_CHECK(clean.maxMipCount == BloomPass::MaxPyramidMips);
    GA_CHECK(clean.tint.x == 0.0f && std::abs(clean.tint.y - 1.0f) < 1e-6f && std::abs(clean.tint.z - 16.0f) < 1e-6f);

    const auto hd = BloomPass::ComputeMipSizes(1280, 720, 6);
    GA_CHECK(hd.size() == 6);
    GA_CHECK((hd[0] == std::pair<unsigned, unsigned>{640, 360}));
    GA_CHECK((hd[5] == std::pair<unsigned, unsigned>{20, 11}));

    const auto fhd = BloomPass::ComputeMipSizes(1920, 1080, 6);
    GA_CHECK(fhd.size() == 6);
    GA_CHECK((fhd[0] == std::pair<unsigned, unsigned>{960, 540}));
    GA_CHECK((fhd[5] == std::pair<unsigned, unsigned>{30, 16}));

    const auto odd = BloomPass::ComputeMipSizes(113, 83, 6);
    GA_CHECK(odd.size() == 5);
    GA_CHECK((odd[0] == std::pair<unsigned, unsigned>{56, 41}));
    GA_CHECK((odd[4] == std::pair<unsigned, unsigned>{3, 2}));

    const auto tiny3 = BloomPass::ComputeMipSizes(3, 3, 6);
    GA_CHECK(tiny3.size() == 1);
    GA_CHECK((tiny3[0] == std::pair<unsigned, unsigned>{1, 1}));

    const auto tiny1 = BloomPass::ComputeMipSizes(1, 1, 6);
    GA_CHECK(tiny1.size() == 1);
    GA_CHECK((tiny1[0] == std::pair<unsigned, unsigned>{1, 1}));

    GA_CHECK(BloomPass::ComputeMipSizes(0, 100, 6).empty());
    GA_CHECK(BloomPass::ComputeMipSizes(100, 0, 6).empty());
    GA_CHECK(BloomPass::ComputeMipSizes(100, 100, 0).empty());
}

void TestFileSystemCommon()
{
    const auto tempPath = std::filesystem::temp_directory_path() /
        ("aurora-fs-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".txt");
    {
        std::ofstream out(tempPath, std::ios::binary);
        out << "line1\r\nline2\r\n";
    }
    {
        FilePtr file(FileSystem::OpenLocalFileRaw(tempPath.string(), false));
        GA_CHECK(static_cast<bool>(file));
        if (file)
        {
            const std::string text = file->ReadAsString();
            GA_CHECK(text == "line1\nline2\n");
        }
    }
    std::error_code ec;
    std::filesystem::remove(tempPath, ec);
}

} // namespace

int main()
{
    TestMathAndAabb();
    TestSkeletalAnimation();
    TestTangentSpace();
    TestCVarConfig();
    TestConsoleCommands();
    TestRhiDescriptorsAndShadowMath();
    TestTimer();
    TestPlatformThreadAndLock();
    TestUtilProcessPathName();
    TestFileSystemCommon();
    TestBloomSettingsAndMipChain();
#if defined(GA_HAS_FBXVIEWER_CORE)
    TestTextureChannelScript();
    TestFbxTextureRouting();
    TestFbxSceneAndIpc();
#endif

    if (gFailures != 0)
    {
        std::fprintf(stderr, "GaUnitTests: %d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("GaUnitTests: ok\n");
    return 0;
}
