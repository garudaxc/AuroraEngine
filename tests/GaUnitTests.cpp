#include "Animation/SkeletalAnimation.h"
#include "Animation/SkeletonRetarget.h"
#include "Physics/CharacterController.h"
#include "Core/AgentServer.h"
#include "Core/CVarConfig.h"
#include "Core/CheckpointRegistry.h"
#include "Core/Config.h"
#include "Core/DeterministicRandom.h"
#include "Core/InspectHub.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/FrameCapture.h"
#include "Core/Reflection.h"
#include "Core/Serialization.h"
#include "Core/SimulationControl.h"
#include "Core/StartupProfiler.h"
#include "Core/Timer.h"
#include "Math/MathFunction.h"
#include "Math/Matrix.h"
#include "Math/Quaternion.h"
#include "Physics/CameraCollision.h"
#include "Physics/CharacterPhysics.h"
#include "Physics/ColliderLoader.h"
#include "Physics/JoltTypeRegistry.h"
#include "Physics/PhysicsTypes.h"
#include "Physics/PhysicsWorld.h"
#include "Render/PostProcess/BloomPass.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/Textures/AsyncBlockCompressor.h"
#include "Render/Visibility/GpuDrivenScene.h"
#include "Render/Textures/GpuTextureCache.h"
#include "Render/Textures/ManagedTexture.h"
#include "Resource/TextureSource.h"
#include "Render/MeshGen/ProceduralMesh.h"
#include "Render/RHI/RenderState.h"
#include "Render/Diagnostics/RenderVisualization.h"
#include "Render/RHI/Renderer.h"
#include "Render/RHI/RenderProfile.h"
#include "Render/RHI/RhiDebug.h"
#include "Render/Lighting/RtaoPass.h"
#include "Render/Lighting/RtShadowPass.h"
#include "Render/Diagnostics/SceneDiagnostics.h"
#include "Render/Pipeline/SceneDynamicRenderer.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Render/Lighting/ShadowRender.h"
#include "Render/Characters/SkinSssLut.h"
#include "Render/Environment/StudioEnvironment.h"
#include "Render/Terrain/TerrainGenerator.h"
#include "Render/Terrain/TerrainRenderer.h"
#include "Resource/AssetCatalog.h"
#include "Resource/AssetValidation.h"
#include "Resource/AuroraMesh.h"
#include "Resource/FbxAnimationLoader.h"
#include "Resource/FileSystem.h"
#include "Resource/GltfSceneLoader.h"
#include "Resource/GltfStaticScene.h"
#include "GltfTestAsset.h"
#include "Resource/Ktx2Loader.h"
#include "Resource/Texture.h"
#include "Scene/AABB.h"
#include "Scene/InputInjector.h"
#include "Scene/InputState.h"
#include "Scene/InstanceComponent.h"
#include "Scene/LODGroupComponent.h"
#include "Scene/Scene.h"
#include "Scene/Agent/SceneAgentBridge.h"
#include "Scene/SceneComponents.h"
#include "Scene/Procedural/SceneRecipe.h"
#include "Scene/SceneSpatialIndex.h"
#include "Scene/ColliderComponent.h"
#include "Scene/TerrainComponent.h"
#include "Scene/TangentSpace.h"
#include "Scene/Transform.h"
#include "Shader/ShaderAsset.h"
#include "System/Platform.h"
#include "System/Util.h"

#include <algorithm>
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
#include "zip/zlib.h"

int RunMeshGenUnitTests();
int TestTerrainHydrology();
int TestTerrainFeatures();
int RunSceneFrameUnitTests();
int RunParticleEffectUnitTests();
int RunPhysicsUnitTests();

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

void TestRhiDescriptorsAndShadowMath()
{
    // Texture-only compute between nested HDR passes must be explicitly
    // requested, in-frame, and independent of the outer output attachments.
    {
        Texture src(Texture::Desc{}), dst(Texture::Desc{}), outer(Texture::Desc{});
        ComputeTextureBinding input{0, {&src}};
        ComputeRWTextureBinding output{0, &dst};
        ComputeDispatchDesc dispatch{};
        dispatch.srvTextures = &input;
        dispatch.uavTextures = &output;
        dispatch.srvTextureCount = dispatch.uavTextureCount = 1;
        dispatch.recordInFrame = true;
        GA_CHECK(!dispatch.CanRunBetweenPasses(&outer, nullptr));
        dispatch.allowBetweenPasses = true;
        GA_CHECK(dispatch.CanRunBetweenPasses(&outer, nullptr));
        GA_CHECK(!dispatch.CanRunBetweenPasses(&src, nullptr));
        GA_CHECK(!dispatch.CanRunBetweenPasses(&outer, &dst));
        dispatch.uavBufferCount = 1;
        GA_CHECK(!dispatch.CanRunBetweenPasses(&outer, nullptr));
        dispatch.uavBufferCount = 0;
        dispatch.recordInFrame = false;
        GA_CHECK(!dispatch.CanRunBetweenPasses(&outer, nullptr));
    }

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

    const Vector3f shadowLight(0.45f, -0.55f, 0.70f);
    Matrix4f snappedClip = Matrix4f::IDENTITY;
    float texelSize = 0.0f;
    GA_CHECK(FitDirectionalShadow(bounds, shadowLight, 1024, snappedClip, true, &texelSize));
    GA_CHECK(texelSize > 0.0f && std::isfinite(texelSize));
    const float clipLimit = 1.0f - 4.0f / 1024.0f + 1e-4f;
    std::vector<Vector3f> corners;
    bounds.GetVertexPos(corners);
    for (const auto& corner : corners)
    {
        const Vector3f clip = corner * snappedClip;
        GA_CHECK(std::abs(clip.x) <= clipLimit && std::abs(clip.y) <= clipLimit);
        GA_CHECK(clip.z > 0.0f && clip.z < 1.0f);
    }

    const Vector3f shift(0.13f, -0.27f, 0.05f);
    AABB movedBounds(bounds.vMin + shift, bounds.vMax + shift);
    Matrix4f movedClip = Matrix4f::IDENTITY;
    float movedTexelSize = 0.0f;
    GA_CHECK(FitDirectionalShadow(movedBounds, shadowLight, 1024, movedClip, true, &movedTexelSize));
    GA_CHECK(Near(movedTexelSize, texelSize, 1e-5f));
    const Vector3f originDelta = (Vector3f::ZERO * movedClip) - (Vector3f::ZERO * snappedClip);
    const float deltaTexelsX = originDelta.x * (1024.0f * 0.5f);
    const float deltaTexelsY = originDelta.y * (1024.0f * 0.5f);
    GA_CHECK(std::abs(deltaTexelsX - std::round(deltaTexelsX)) < 1e-3f);
    GA_CHECK(std::abs(deltaTexelsY - std::round(deltaTexelsY)) < 1e-3f);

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

void TestAnimationBlending()
{
    std::string err;
    Quaternionf q90;
    QuaternionRotationAxis(q90, Vector3f::UNIT_Z, Mathf::HALF_PI);
    std::vector<Animation::Joint> joints{
        {-1, "Root", {Vector3f::ZERO, Quaternionf::IDENTITY, Vector3f::ONE}},
        {0, "Child", {{0.0f, 0.0f, 1.0f}, Quaternionf::IDENTITY, Vector3f::ONE}},
    };
    auto skel = Animation::Skeleton::Create(joints, err);
    GA_CHECK(static_cast<bool>(skel));

    // Antiparallel quaternion (-q90) must take the shortest arc in BlendPoses
    const std::vector<Animation::LocalTransform> poseA{
        {{0.0f, 0.0f, 0.0f}, Quaternionf::IDENTITY, Vector3f::ONE},
        {{0.0f, 0.0f, 1.0f}, Quaternionf::IDENTITY, Vector3f::ONE},
    };
    const std::vector<Animation::LocalTransform> poseB{
        {{2.0f, 0.0f, 0.0f}, -q90, {2.0f, 2.0f, 2.0f}},
        {{0.0f, 0.0f, 1.0f}, q90, Vector3f::ONE},
    };
    std::vector<Animation::LocalTransform> blended;
    GA_CHECK(Animation::BlendPoses(poseA, poseB, 0.5f, blended));
    GA_CHECK(NearVec3(blended[0].translation, {1.0f, 0.0f, 0.0f}));
    GA_CHECK(NearVec3(blended[0].scale, {1.5f, 1.5f, 1.5f}));
    Quaternionf q45;
    QuaternionRotationAxis(q45, Vector3f::UNIT_Z, Mathf::HALF_PI * 0.5f);
    const float dotAbs = std::abs(blended[0].rotation.w * q45.w + blended[0].rotation.x * q45.x +
        blended[0].rotation.y * q45.y + blended[0].rotation.z * q45.z);
    GA_CHECK(Near(dotAbs, 1.0f, 1e-3f));

    std::vector<Animation::JointTrack> tracksA(2), tracksB(2);
    tracksA[0].translations = {{0.0, {0.0f, 0.0f, 0.0f}}, {1.0, {0.0f, 0.0f, 0.0f}}};
    tracksB[0].translations = {{0.0, {2.0f, 0.0f, 0.0f}}, {1.0, {2.0f, 0.0f, 0.0f}}};
    auto clipA = Animation::AnimationClip::Create(skel, 1.0, std::move(tracksA), err);
    auto clipB = Animation::AnimationClip::Create(skel, 1.0, std::move(tracksB), err);
    GA_CHECK(clipA && clipB);

    Animation::AnimationBlender blender;
    GA_CHECK(blender.Play(clipA, Animation::PlaybackMode::Loop));
    GA_CHECK(blender.CrossFade(clipB, Animation::PlaybackMode::Loop, 0.4));
    GA_CHECK(blender.IsTransitioning());
    GA_CHECK(blender.Update(0.2));
    GA_CHECK(NearVec3(blender.LocalPose()[0].translation, {1.0f, 0.0f, 0.0f}, 1e-3f));
    // Re-crossfading mid-transition must keep continuity
    GA_CHECK(blender.CrossFade(clipA, Animation::PlaybackMode::Loop, 0.2));
    GA_CHECK(NearVec3(blender.LocalPose()[0].translation, {1.0f, 0.0f, 0.0f}, 1e-3f));
    GA_CHECK(blender.Update(0.25));
    GA_CHECK(!blender.IsTransitioning());
    GA_CHECK(NearVec3(blender.LocalPose()[0].translation, {0.0f, 0.0f, 0.0f}, 1e-3f));
}

void TestMixamoRetargeting()
{
    GA_CHECK(Animation::NormalizeJointName("mixamorig:Hips") == "hips");
    GA_CHECK(Animation::NormalizeJointName("mixamorig1:Hips") == "hips");
    GA_CHECK(Animation::NormalizeJointName("mixamorig_Hips") == "hips");
    GA_CHECK(Animation::NormalizeJointName("mixamorigHips") == "hips");
    GA_CHECK(Animation::NormalizeJointName("Hips") == "hips");
    GA_CHECK(Animation::NormalizeJointName("mixamorig:Left_Up_Leg") == "leftupleg");

    std::string err;
    Quaternionf qArmSrc, qArmDst;
    QuaternionRotationAxis(qArmSrc, Vector3f::UNIT_Z, Mathf::HALF_PI);
    QuaternionRotationAxis(qArmDst, Vector3f::UNIT_X, Mathf::HALF_PI);

    std::vector<Animation::Joint> srcJoints{
        {-1, "mixamorig:Hips", {{0.0f, 0.0f, 1.0f}, Quaternionf::IDENTITY, Vector3f::ONE}},
        {0, "mixamorig:Spine", {{0.0f, 0.0f, 0.5f}, qArmSrc, Vector3f::ONE}},
    };
    std::vector<Animation::Joint> dstJoints{
        {-1, "Hips", {{0.0f, 0.0f, 2.0f}, Quaternionf::IDENTITY, Vector3f::ONE}},
        {0, "Spine", {{0.0f, 0.0f, 1.0f}, qArmDst, Vector3f::ONE}},
    };
    auto srcSkel = Animation::Skeleton::Create(srcJoints, err);
    auto dstSkel = Animation::Skeleton::Create(dstJoints, err);
    GA_CHECK(srcSkel && dstSkel);

    const auto match = Animation::MatchSkeletons(*srcSkel, *dstSkel);
    GA_CHECK(match.matchedCount == 2 && match.targetToSource[0] == 0 && match.targetToSource[1] == 1);
    GA_CHECK(match.targetRootMotionJoint == 0);

    // Source animation moves Hips horizontally (+3 in X) and vertically (+0.2 in Z), and bends Spine +45 deg around world X
    Quaternionf qDeltaWorld;
    QuaternionRotationAxis(qDeltaWorld, Vector3f::UNIT_X, Mathf::HALF_PI * 0.5f);
    Quaternionf qSpineAnim;
    // QuaternionMultiply(out, ql, qr) applies qr first then ql; row-vector matrices apply left then right.
    QuaternionMultiply(qSpineAnim, qDeltaWorld, qArmSrc);

    std::vector<Animation::JointTrack> srcTracks(2);
    srcTracks[0].translations = {{0.0, {0.0f, 0.0f, 1.0f}}, {1.0, {3.0f, 1.5f, 1.2f}}};
    srcTracks[0].rotations = {{0.0, Quaternionf::IDENTITY}, {1.0, Quaternionf::IDENTITY}};
    srcTracks[1].rotations = {{0.0, qArmSrc}, {1.0, qSpineAnim}};

    auto srcClip = Animation::AnimationClip::Create(srcSkel, 1.0, std::move(srcTracks), err);
    GA_CHECK(static_cast<bool>(srcClip));

    Animation::RetargetOptions opts;
    opts.stripRootHorizontalMotion = true;
    opts.sampleRateHz = 10.0;
    auto dstClip = Animation::RetargetAnimationClip(*srcClip, dstSkel, opts, err);
    GA_CHECK(static_cast<bool>(dstClip));

    std::vector<Animation::LocalTransform> dstPose;
    std::vector<Matrix4f> dstWorld;
    GA_CHECK(Animation::SamplePose(*dstClip, 1.0, dstPose));
    GA_CHECK(Animation::LocalToSkeleton(*dstSkel, dstPose, dstWorld));

    // Horizontal root motion stripped; Z lifted by 0.2 * (2.0 / 1.0) = +0.4 -> 2.4
    GA_CHECK(NearVec3(dstPose[0].translation, {0.0f, 0.0f, 2.4f}, 1e-3f));

    // Target Spine world orientation at t=1 must equal dstBind(qArmDst) followed by qDeltaWorld
    Matrix4f expectedLocalMat, expectedDeltaMat, expectedWorldMat;
    MatrixFromQuaternion(expectedLocalMat, qArmDst);
    MatrixFromQuaternion(expectedDeltaMat, qDeltaWorld);
    MatrixMultiply(expectedWorldMat, expectedLocalMat, expectedDeltaMat);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            GA_CHECK(Near(dstWorld[1].m[r * 4 + c], expectedWorldMat.m[r * 4 + c], 1e-3f));

    // 1. Centimeter-scale Armature parent (det = 1e-6) must not collapse root translation
    {
        std::vector<Animation::Joint> scaledDstJoints{
            {-1, "Armature", {Vector3f::ZERO, Quaternionf::IDENTITY, {0.01f, 0.01f, 0.01f}}},
            {0, "mixamorig:Hips", {{0.0f, 0.0f, 104.0f}, Quaternionf::IDENTITY, Vector3f::ONE}},
            {1, "mixamorig:Spine", {{0.0f, 0.0f, 20.0f}, Quaternionf::IDENTITY, Vector3f::ONE}},
        };
        auto scaledDstSkel = Animation::Skeleton::Create(scaledDstJoints, err);
        GA_CHECK(static_cast<bool>(scaledDstSkel));
        Animation::RetargetOptions scaledOpts;
        scaledOpts.stripRootHorizontalMotion = true;
        scaledOpts.stripRootVerticalMotion = true;
        auto scaledClip = Animation::RetargetAnimationClip(*srcClip, scaledDstSkel, scaledOpts, err);
        GA_CHECK(static_cast<bool>(scaledClip));
        std::vector<Animation::LocalTransform> scaledPose;
        std::vector<Matrix4f> scaledWorld;
        GA_CHECK(Animation::SamplePose(*scaledClip, 1.0, scaledPose));
        GA_CHECK(Animation::LocalToSkeleton(*scaledDstSkel, scaledPose, scaledWorld));
        GA_CHECK(Near(scaledWorld[1]._43, 1.04f, 1e-3f));
    }

    // 2. A-Pose source (arms down 70 deg) retargeted onto T-Pose target (arms horizontal)
    {
        Quaternionf qDown70, qDown45;
        QuaternionRotationAxis(qDown70, Vector3f::UNIT_Y, 70.0f * Mathf::DEG_TO_RAD);
        QuaternionRotationAxis(qDown45, Vector3f::UNIT_Y, 45.0f * Mathf::DEG_TO_RAD);

        std::vector<Animation::Joint> aPoseSrc{
            {-1, "Hips", {{0.0f, 0.0f, 1.0f}, Quaternionf::IDENTITY, Vector3f::ONE}},
            {0, "LeftArm", {{0.2f, 0.0f, 0.4f}, qDown70, Vector3f::ONE}},
            {1, "LeftForeArm", {{0.3f, 0.0f, 0.0f}, Quaternionf::IDENTITY, Vector3f::ONE}},
        };
        std::vector<Animation::Joint> tPoseDst{
            {-1, "Hips", {{0.0f, 0.0f, 1.0f}, Quaternionf::IDENTITY, Vector3f::ONE}},
            {0, "LeftArm", {{0.2f, 0.0f, 0.4f}, Quaternionf::IDENTITY, Vector3f::ONE}},
            {1, "LeftForeArm", {{0.3f, 0.0f, 0.0f}, Quaternionf::IDENTITY, Vector3f::ONE}},
        };
        auto aSkel = Animation::Skeleton::Create(aPoseSrc, err);
        auto tSkel = Animation::Skeleton::Create(tPoseDst, err);
        GA_CHECK(aSkel && tSkel);

        std::vector<Animation::JointTrack> aTracks(3);
        aTracks[1].rotations = {{0.0, qDown70}, {1.0, qDown45}};
        auto aClip = Animation::AnimationClip::Create(aSkel, 1.0, std::move(aTracks), err);
        GA_CHECK(static_cast<bool>(aClip));

        Animation::RetargetOptions alignOpts;
        alignOpts.alignRestPose = true;
        auto alignedClip = Animation::RetargetAnimationClip(*aClip, tSkel, alignOpts, err);
        GA_CHECK(static_cast<bool>(alignedClip));

        std::vector<Animation::LocalTransform> alignedPose;
        std::vector<Matrix4f> alignedWorld;
        GA_CHECK(Animation::SamplePose(*alignedClip, 1.0, alignedPose));
        GA_CHECK(Animation::LocalToSkeleton(*tSkel, alignedPose, alignedWorld));

        Vector3f armVec(
            alignedWorld[2]._41 - alignedWorld[1]._41,
            alignedWorld[2]._42 - alignedWorld[1]._42,
            alignedWorld[2]._43 - alignedWorld[1]._43);
        armVec.Normalize();
        const float expectedAngle = 45.0f * Mathf::DEG_TO_RAD;
        Vector3f expectedDir(std::cos(expectedAngle), 0.0f, -std::sin(expectedAngle));
        GA_CHECK(armVec.Dot(expectedDir) > 0.99f);
    }
}

void TestGltfAndFbxCharacterAssets()
{
    const std::filesystem::path charDir(GA_CHARACTER_ASSETS_DIR);
    const auto xbotPath = charDir / "Xbot.glb";
    const auto jumpPath = charDir / "animations/Jump.fbx";
    const auto fallPath = charDir / "animations/Jump_Idle.fbx";

    GltfSkinnedScene scene;
    std::string err;
    GA_CHECK(LoadGltfSkinnedScene(xbotPath, scene, err));
    GA_CHECK(scene.skeleton && scene.skeleton->Joints().size() > 50);
    GA_CHECK(scene.characterHeight >= 1.2f && scene.characterHeight <= 2.2f);
    GA_CHECK(scene.animations.size() >= 3);

    auto hasAnim = [&](std::string_view token) {
        for (const auto& a : scene.animations)
        {
            std::string lower = a.name;
            std::transform(lower.begin(), lower.end(), lower.begin(),
                [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            if (lower.find(token) != std::string::npos && a.clip && a.clip->Duration() > 0.0)
                return true;
        }
        return false;
    };
    GA_CHECK(hasAnim("idle"));
    GA_CHECK(hasAnim("walk"));
    GA_CHECK(hasAnim("run"));

    auto findJoint = [&](std::string_view normName) -> int {
        for (std::size_t i = 0; i < scene.skeleton->Joints().size(); ++i)
        {
            if (Animation::NormalizeJointName(scene.skeleton->Joints()[i].name) == normName)
                return static_cast<int>(i);
        }
        return -1;
    };
    const int hipsIdx = findJoint("hips");
    const int leftArmIdx = findJoint("leftarm");
    const int leftForeArmIdx = findJoint("leftforearm");
    const int rightArmIdx = findJoint("rightarm");
    const int rightForeArmIdx = findJoint("rightforearm");
    GA_CHECK(hipsIdx >= 0 && leftArmIdx >= 0 && leftForeArmIdx >= 0 && rightArmIdx >= 0 && rightForeArmIdx >= 0);

    Animation::RetargetOptions opts;
    opts.stripRootHorizontalMotion = true;
    opts.stripRootVerticalMotion = true;
    opts.alignRestPose = true;
    opts.sampleRateHz = 30.0;
    for (const auto& fbx : {jumpPath, fallPath})
    {
        std::vector<Animation::NamedAnimationClip> clips;
        GA_CHECK(Animation::LoadRetargetedFbxClips(fbx, scene.skeleton, opts, clips, err));
        GA_CHECK(!clips.empty());
        if (!clips.empty())
        {
            GA_CHECK(clips[0].matchedJoints >= 40);
            GA_CHECK(clips[0].clip->Duration() > 0.1);
            Animation::AnimationPlayer player;
            GA_CHECK(player.Play(clips[0].clip, Animation::PlaybackMode::Loop));
            GA_CHECK(player.Update(0.15));
            for (const auto& m : player.JointMatrices())
                for (float v : m.m)
                    GA_CHECK(std::isfinite(v));

            for (double frac : {0.0, 0.25, 0.5, 0.75})
            {
                std::vector<Animation::LocalTransform> pose;
                std::vector<Matrix4f> world;
                GA_CHECK(Animation::SamplePose(*clips[0].clip, clips[0].clip->Duration() * frac, pose));
                GA_CHECK(Animation::LocalToSkeleton(*scene.skeleton, pose, world));
                GA_CHECK(world[hipsIdx]._43 >= 0.85f && world[hipsIdx]._43 <= 1.35f);

                if (fbx == fallPath && frac == 0.0)
                {
                    Vector3f lDir(
                        world[leftForeArmIdx]._41 - world[leftArmIdx]._41,
                        world[leftForeArmIdx]._42 - world[leftArmIdx]._42,
                        world[leftForeArmIdx]._43 - world[leftArmIdx]._43);
                    Vector3f rDir(
                        world[rightForeArmIdx]._41 - world[rightArmIdx]._41,
                        world[rightForeArmIdx]._42 - world[rightArmIdx]._42,
                        world[rightForeArmIdx]._43 - world[rightArmIdx]._43);
                    lDir.Normalize();
                    rDir.Normalize();
                    GA_CHECK((lDir.z + rDir.z) * 0.5f < -0.25f);
                }
            }
        }
    }
}

void TestCameraComponentAndCharacter()
{
    Scene scene;
    SceneNode& camNode = scene.CreateNode("Cam");
    auto& cam = camNode.AddComponent<CameraComponent>();
    cam.rigMode_ = CameraRigMode::Follow;
    cam.minPitch_ = -0.25f;
    cam.maxPitch_ = 1.25f;
    cam.minDistance_ = 1.8f;
    cam.maxDistance_ = 12.0f;
    cam.minEyeZ_ = 0.25f;
    cam.orbitTarget_ = cam.orbitGoalTarget_ = {0.0f, 0.0f, 1.3f};
    cam.orbitDistance_ = cam.orbitTargetDistance_ = 4.4f;
    cam.AddOrbitDelta(0.0f, -10.0f, true);
    GA_CHECK(cam.orbitPitch_ >= cam.minPitch_ - 1e-5f);
    cam.AddOrbitDelta(0.0f, 10.0f, true);
    GA_CHECK(cam.orbitPitch_ <= cam.maxPitch_ + 1e-5f);
    cam.orbitPitch_ = cam.orbitGoalPitch_ = -0.25f;
    cam.orbitDistance_ = cam.orbitTargetDistance_ = 10.0f;
    cam.orbitTarget_ = cam.orbitGoalTarget_ = {0.0f, 0.0f, 0.5f};
    cam.SyncNodeFromRig();
    GA_CHECK(cam.GetEye().z >= cam.minEyeZ_ - 1e-5f);
    GA_CHECK(Near(cam.GetForwardXY().Dot(cam.GetRightXY()), 0.0f, 1e-4f));

    CharacterController ctrl;
    ctrl.Reset(Vector3f::ZERO, -Mathf::HALF_PI);
    CharacterMoveInput move{};
    move.cameraForwardXY = cam.GetForwardXY();
    move.cameraRightXY = cam.GetRightXY();
    move.moveForward = 1.0f;
    for (int i = 0; i < 60; ++i)
        ctrl.Update(move, 1.0f / 60.0f);
    GA_CHECK(Near(ctrl.HorizontalSpeed(), ctrl.config.walkSpeed, 0.05f));

    move.sprint = true;
    for (int i = 0; i < 60; ++i)
        ctrl.Update(move, 1.0f / 60.0f);
    GA_CHECK(Near(ctrl.HorizontalSpeed(), ctrl.config.runSpeed, 0.05f));

    move.jumpPressed = true;
    float apex = 0.0f;
    for (int i = 0; i < 60; ++i)
    {
        ctrl.Update(move, 1.0f / 60.0f);
        move.jumpPressed = false;
        apex = (std::max)(apex, ctrl.Position().z);
    }
    GA_CHECK(apex > 0.7f);
    GA_CHECK(ctrl.IsGrounded() && Near(ctrl.Position().z, 0.0f, 1e-4f));
}

void TestReflectionAndSerialization()
{
    LightComponent light;
    light.intensity_ = 3.5f;
    light.color_ = Vector3f(1.0f, 0.8f, 0.6f);

    const nlohmann::json schema = BuildJsonSchema(light.GetTypeDesc());
    GA_CHECK(schema["name"] == "Light");
    GA_CHECK(schema["fields"].is_array() && schema["fields"].size() >= 10);

    const nlohmann::json sumJson = light.Serialize(AgentDetailLevel::Summary);
    GA_CHECK(sumJson.contains("intensity") && sumJson.contains("color"));
    GA_CHECK(!sumJson.contains("shadow_bias"));

    std::string err;
    GA_CHECK(light.ApplyPatch({{"intensity", 9.0}}, true, err));
    GA_CHECK(Near(light.intensity_, 3.5f, 1e-5f)); // dry_run must not mutate

    GA_CHECK(!light.ApplyPatch({{"intensity", -1.0}}, false, err));
    GA_CHECK(!light.ApplyPatch({{"unknown_field", 123}}, false, err));
    GA_CHECK(!light.ApplyPatch({{"light_type", "laser"}}, false, err));

    GA_CHECK(light.ApplyPatch({{"intensity", 6.25}, {"light_type", "point"}}, false, err));
    GA_CHECK(Near(light.intensity_, 6.25f, 1e-5f));
    GA_CHECK(light.lightType_ == LightType::Point);

    // Read-only field rejection on ModelComponent
    ModelComponent model;
    GA_CHECK(!model.ApplyPatch({{"triangle_count", 42}}, false, err));
    GA_CHECK(model.ApplyPatch({{"metallic", 0.9}, {"roughness", 0.2}}, false, err));
    GA_CHECK(Near(model.metallic_, 0.9f, 1e-5f));
    GA_CHECK(Near(model.roughness_, 0.2f, 1e-5f));

    // Nested struct partial patch on PostProcessComponent
    PostProcessComponent pp;
    GA_CHECK(pp.ApplyPatch({{"exposure_ev", 1.5}, {"bloom", {{"intensity", 0.8}}}}, false, err));
    GA_CHECK(Near(pp.exposureEv_, 1.5f, 1e-5f));
    GA_CHECK(Near(pp.bloom_.intensity, 0.8f, 1e-5f));
    GA_CHECK(pp.bloom_.enabled); // untouched field preserved
}

void TestSceneRecipe()
{
    using nlohmann::json;
    const auto dir = std::filesystem::temp_directory_path() /
        ("aurora-recipe-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!std::filesystem::create_directory(dir))
    {
        GA_CHECK(false);
        return;
    }
    const auto host = dir / "animation.bin";
    const auto mesh = dir / "stone.json";
    const auto height = dir / "height.raw";
    const json files = json::array({host.u8string()});
    std::ofstream(host, std::ios::binary) << "pose-a";
    std::ofstream(height, std::ios::binary) << "1234";
    std::ofstream(mesh, std::ios::binary) << R"({
        "nodes":{"box":{"op":"box","size":[1,1,1]}},"output":"box",
        "materials":{"default":{"textures":{"base_color":"rock"}}}
    })";

    Scene source;
    auto& model = source.CreateNode("Stone").AddComponent<ModelComponent>();
    model.source_ = ModelSource::Procedural;
    model.proceduralAsset_ = mesh.u8string();
    auto& terrain = source.CreateNode("Slope").AddComponent<TerrainComponent>();
    terrain.heightSource_ = height.u8string();
    auto scene = source.Serialize(AgentDetailLevel::Full);
    scene["scene_context"] = {{"time", 1.0 / 60.0}, {"seed", 0xff123456789abcdeull}};
    json recipe;
    std::string error;
    GA_CHECK(!BuildSceneRecipe(json::object(), files, recipe, error));
    GA_CHECK(!BuildSceneRecipe(scene, json::object(), recipe, error));
    GA_CHECK(!BuildSceneRecipe(scene, json::array({123}), recipe, error));
    const bool built = BuildSceneRecipe(scene, files, recipe, error);
    GA_CHECK(built);
    if (built)
    {
        GA_CHECK(recipe.at("files").size() == 4);
        GA_CHECK(recipe.at("files").dump().find("texturegen/rock.json") != std::string::npos);
        scene["scene_recipe"] = recipe;
        const auto loaded = json::parse(scene.dump(2));
        GA_CHECK(VerifySceneRecipe(loaded, loaded.at("scene_recipe"), files, error));
        auto edited = loaded;
        edited["scene_context"]["time"] = 0;
        GA_CHECK(!VerifySceneRecipe(edited, recipe, files, error));
        auto invalid = recipe;
        invalid["generator_version"] = 99;
        GA_CHECK(!VerifySceneRecipe(loaded, invalid, files, error));
        invalid = recipe;
        invalid["files"][0]["path"] = (dir / "unauthorized.bin").u8string();
        GA_CHECK(!VerifySceneRecipe(loaded, invalid, files, error));
        GA_CHECK(error.find("unauthorized.bin") == std::string::npos);

        // Same-size edits must be caught even on filesystems with coarse timestamps.
        std::ofstream(host, std::ios::binary) << "pose-b";
        GA_CHECK(!VerifySceneRecipe(loaded, recipe, files, error));
        GA_CHECK(error.find("animation.bin") != std::string::npos);
        std::ofstream(host, std::ios::binary) << "pose-a";
        std::ofstream(height, std::ios::binary) << "1235";
        GA_CHECK(!VerifySceneRecipe(loaded, recipe, files, error));
        GA_CHECK(error.find("Slope") != std::string::npos && error.find("height.raw") != std::string::npos);
        std::ofstream(height, std::ios::binary) << "1234";
        GA_CHECK(VerifySceneRecipe(loaded, recipe, files, error));
        // Providing an effect directory alone must not change a legacy signature.
        json rebuilt;
        GA_CHECK(BuildSceneRecipe(loaded, files, rebuilt, error, dir) && rebuilt == recipe);
    }

    // Only referenced effects add external inputs. Multiple nodes can use one
    // definition. PNG bytes are opaque to the recipe, decoding belongs to the renderer.
    const auto masks = dir / "effects";
    std::filesystem::create_directories(masks / "sprites");
    const auto png = masks / "sprites" / "dust.png";
    const auto energy = masks / "energy.json";
    std::ofstream(png, std::ios::binary) << "mask-a";
    std::ofstream(energy) << R"({"nodes":{"ring":{"op":"Shape","shape":"ring","radius":0.3,"width":0.1}},"output":"ring"})";
    auto fx = json::parse(R"({
        "root":{"children":[
            {"name":"First","components":{"ParticleEffect":{"effect":"hit"}}},
            {"name":"Second","components":{"ParticleEffect":{"effect":"hit"}}}
        ]},
        "procedural_assets":{"effects":{
            "hit":{"version":1,"layers":[
                {"id":"shards","render":{"mask":{"file":"sprites/dust.png"}}},
                {"id":"rim","render":{"mask":{"recipe":"energy","node":"ring"}}}
            ]},
            "unused":{"version":1,"layers":[{"id":"missing","render":{"mask":{"file":"missing.png"}}}]}
        }}
    })");
    json fxRecipe;
    GA_CHECK(!BuildSceneRecipe(fx, files, fxRecipe, error));
    const bool builtEffects = BuildSceneRecipe(fx, files, fxRecipe, error, masks);
    GA_CHECK(builtEffects);
    if (builtEffects)
    {
        const auto& inputs = fxRecipe.at("files");
        GA_CHECK(inputs.size() == 3);
        GA_CHECK(inputs.at(0).at("path") == "effects/sprites/dust.png");
        GA_CHECK(inputs.at(1).at("path") == "effects/energy.json");
        GA_CHECK(VerifySceneRecipe(fx, fxRecipe, files, error, masks));
        std::ofstream(png, std::ios::binary) << "mask-b";
        GA_CHECK(!VerifySceneRecipe(fx, fxRecipe, files, error, masks));
        GA_CHECK(error.find("content changed") != std::string::npos && error.find("dust.png") != std::string::npos);
        std::ofstream(png, std::ios::binary) << "mask-a";
        std::ofstream(energy) << R"({"nodes":{"ring":{"op":"Shape","shape":"ring","radius":0.4,"width":0.1}},"output":"ring"})";
        GA_CHECK(!VerifySceneRecipe(fx, fxRecipe, files, error, masks));
        GA_CHECK(error.find("content changed") != std::string::npos && error.find("energy.json") != std::string::npos);
        auto& layers = fx["procedural_assets"]["effects"]["hit"]["layers"];
        layers[1]["render"]["mask"]["node"] = "unknown";
        GA_CHECK(!BuildSceneRecipe(fx, files, fxRecipe, error, masks));
        GA_CHECK(error.find("unknown") != std::string::npos);
        layers[1]["render"]["mask"]["node"] = "ring";
        layers[0]["render"]["mask"]["file"] = "../outside.png";
        GA_CHECK(!BuildSceneRecipe(fx, files, fxRecipe, error, masks));
        GA_CHECK(error.find("mask.file") != std::string::npos);
    }
    std::filesystem::remove(png);
    std::filesystem::remove(energy);
    std::filesystem::remove(masks / "sprites");
    std::filesystem::remove(masks);
    std::filesystem::remove(mesh);
    GA_CHECK(!BuildSceneRecipe(scene, files, recipe, error));
    GA_CHECK(error.find("Stone") != std::string::npos && error.find("stone.json") != std::string::npos);
    std::filesystem::remove(host);
    std::filesystem::remove(height);
    std::filesystem::remove(dir);
}

void TestSceneGraphAndComponents()
{
    // Transform SRT + LookAt + FromMatrix roundtrip
    Transform tx;
    tx.SetTranslation({1.0f, -2.0f, 3.0f});
    tx.SetEulerDegrees({15.0f, -25.0f, 40.0f});
    tx.SetScale({2.0f, 3.0f, 0.5f});
    const Matrix4f m = tx.GetMatrix();
    const Transform back = Transform::FromMatrix(m);
    GA_CHECK(Near(back.GetTranslation().x, 1.0f, 1e-3f));
    GA_CHECK(Near(back.GetTranslation().y, -2.0f, 1e-3f));
    GA_CHECK(Near(back.GetTranslation().z, 3.0f, 1e-3f));
    GA_CHECK(Near(back.GetScale().x, 2.0f, 1e-3f));
    GA_CHECK(Near(back.GetScale().y, 3.0f, 1e-3f));
    GA_CHECK(Near(back.GetScale().z, 0.5f, 1e-3f));
    const Vector3f testPt(0.5f, 1.2f, -0.7f);
    const Vector3f viaMat = testPt * m;
    const Vector3f viaMethod = tx.TransformPoint(testPt);
    GA_CHECK(Near((viaMat - viaMethod).Length(), 0.0f, 1e-3f));

    Transform look;
    look.LookAt({0.0f, -5.0f, 2.0f}, {0.0f, 0.0f, 0.0f}, Vector3f::UNIT_Z);
    Vector3f expectedFwd(0.0f, 5.0f, -2.0f);
    expectedFwd.Normalize();
    GA_CHECK(Near(look.ForwardDir().Dot(expectedFwd), 1.0f, 1e-4f));
    GA_CHECK(Near(look.RightDir().Dot(expectedFwd), 0.0f, 1e-4f));
    GA_CHECK(Near(look.UpDir().Dot(expectedFwd), 0.0f, 1e-4f));

    // 3-level hierarchy & Reparent(keepWorldTransform=true) & cycle detection
    Scene scene;
    SceneNode& a = scene.CreateNode("A");
    a.SetLocalPosition({10.0f, 0.0f, 0.0f});
    SceneNode& b = scene.CreateNode("B", &a);
    b.SetLocalPosition({0.0f, 5.0f, 0.0f});
    SceneNode& c = scene.CreateNode("C", &b);
    c.SetLocalPosition({0.0f, 0.0f, 2.0f});
    GA_CHECK(c.Path() == "/A/B/C");
    const Vector3f cWorld0 = c.WorldPosition();
    GA_CHECK(Near(cWorld0.x, 10.0f, 1e-4f) && Near(cWorld0.y, 5.0f, 1e-4f) && Near(cWorld0.z, 2.0f, 1e-4f));

    std::string err;
    GA_CHECK(!scene.ReparentNode(a.Id(), c.Id(), true, err)); // cycle rejected
    GA_CHECK(scene.ReparentNode(c.Id(), scene.Root().Id(), true, err));
    const Vector3f cWorld1 = c.WorldPosition();
    GA_CHECK(Near((cWorld1 - cWorld0).Length(), 0.0f, 1e-3f));

    // Active cascade
    a.SetActive(false);
    GA_CHECK(!b.IsActiveInHierarchy());
    a.SetActive(true);
    GA_CHECK(b.IsActiveInHierarchy());

    // Light priority & extraction
    SceneNode& lLow = scene.CreateNode("LowLight");
    auto& ll = lLow.AddComponent<LightComponent>();
    ll.lightType_ = LightType::Point;
    ll.priority_ = 1;
    ll.intensity_ = 3.0f;

    SceneNode& lHigh = scene.CreateNode("KeySun");
    auto& lh = lHigh.AddComponent<LightComponent>();
    lh.lightType_ = LightType::Directional;
    lh.priority_ = 50;
    lh.intensity_ = 4.0f;
    GA_CHECK(lh.SetDirectionToLight({0.0f, -1.0f, 1.0f}, err));

    SceneNode& camNode = scene.CreateNode("MainCamera");
    camNode.AddComponent<CameraComponent>().isPrimary_ = true;
    const ExtractedRenderScene ext = ExtractRenderScene(scene, 16.0f / 9.0f);
    GA_CHECK(ext.hasCamera);
    GA_CHECK(ext.hasPrimaryLight);
    GA_CHECK(ext.lightRig.Count() == 2);
    GA_CHECK(Near(ext.primaryLight.intensity, 4.0f, 1e-4f));

    // Procedural meshes topology & unit normals
    const PrimitiveKind kinds[] = {
        PrimitiveKind::Box, PrimitiveKind::Sphere, PrimitiveKind::Plane,
        PrimitiveKind::Cylinder, PrimitiveKind::Cone,
    };
    for (PrimitiveKind k : kinds)
    {
        const ProceduralMeshData mesh = GenerateProceduralMesh(k, {2.0f, 2.0f, 2.0f}, 16);
        GA_CHECK(!mesh.vertices.empty());
        GA_CHECK(!mesh.indices.empty() && mesh.indices.size() % 3 == 0);
        for (std::uint32_t idx : mesh.indices)
            GA_CHECK(idx < mesh.vertices.size());
        for (const auto& v : mesh.vertices)
        {
            const float nlen = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]);
            GA_CHECK(Near(nlen, 1.0f, 1e-3f));
        }
    }
}

void TestProceduralAgentBridge()
{
    using nlohmann::json;
    Scene scene;
    AgentServer server;
    server.SetMode(AgentMode::Dev);
    SceneAgentBridge bridge(scene);
    bridge.Attach(server);
    auto call = [&](const char* command, json params) {
        return server.DispatchEnvelope(json{{"command", command}, {"params", std::move(params)}});
    };
    const json graph = {{"nodes", {
        {"h", {{"op", "ramp_height"}, {"direction", {1, 0}}, {"start", -1}, {"end", 1}}},
        {"m", {{"op", "heightfield_to_mesh"}, {"size_xy", {2, 2}}, {"height", "h"}, {"resolution_xy", 8}}}
    }}, {"output", "m"}};
    const auto setup = call("scene.batch", {{"ops", json::array({
        {{"op", "define_material"}, {"name", "stone"}, {"material", {{"roughness", 0.8}}}},
        {{"op", "define_mesh"}, {"name", "hill"}, {"mesh_graph", graph}, {"materials", {{"default", "stone"}}}},
        {{"op", "spawn_procedural"}, {"asset", "hill"}, {"name", "Hill"}, {"ref", "hill"},
            {"position", {5, 2, 1}}},
        {{"op", "create_node"}, {"name", "Tag"}, {"parent", "$hill"}, {"position", {0, 0, 1}}},
        {{"op", "spawn_primitive"}, {"name", "Pine"}, {"primitive", "cone"}, {"position", {2, 0, 0}}},
    })}});
    GA_CHECK(setup["ok"] == true);
    if (!setup["ok"].get<bool>()) return;
    auto* tag = scene.FindByPath("/Hill/Tag");
    GA_CHECK(tag && Near(tag->WorldPosition().z, 2.0f, 1e-4f));
    GA_CHECK(call("mesh.delete", {{"name", "stone"}, {"kind", "material"}})["error"]["code"] == "asset_in_use");
    const auto start = bridge.UndoDepth();
    json scatter{{"node", "/Hill"}, {"target_node", "/Pine"}, {"count", 20}, {"seed", 6}};
    const auto edit = call("mesh.scatter_instances", scatter);
    GA_CHECK(edit["ok"] == true && edit["result"]["placed"] == 20);
    if (!edit["ok"].get<bool>()) return;
    GA_CHECK(bridge.UndoDepth() == start + 1);
    const auto page = call("instance.query", {{"node", "/Pine"}, {"limit", 2}});
    GA_CHECK(page["result"]["next_offset"] == 2 && page["revision"] == edit["revision"]);
    const auto old = call("scene.invoke", {{"node", "/Pine"}, {"component", "Instance"},
        {"action", "query_instances"}, {"args", {{"limit", 2}}}});
    GA_CHECK(old["revision"] == edit["revision"] && old["result"]["result"] == page["result"]);
    scatter["count"] = -1;
    GA_CHECK(call("mesh.scatter_instances", scatter)["ok"] == false);
    GA_CHECK(bridge.UndoDepth() == start + 1);
    server.SetMode(AgentMode::ReadOnly);
    GA_CHECK(call("instance.query", {{"node", "/Pine"}})["result"]["total"] == 20);
    GA_CHECK(call("mesh.scatter_instances", scatter)["error"]["code"] == "permission_denied");
    GA_CHECK(call("mesh.preview", json::object())["error"]["code"] == "permission_denied");
    GA_CHECK(call("texture.preview", json::object())["error"]["code"] == "permission_denied");
    json sample{{"node", "/Hill"}, {"space", "world"}, {"points", {{5, 2}, {10, 10}}}};
    GA_CHECK(call("mesh.sample_surface", sample)["result"]["hits"] == 1);
    sample["graph_node"] = "h";
    const auto field = call("mesh.sample_field", sample);
    GA_CHECK(field["ok"] == true && field["result"]["hits"] == 2 && field["revision"] == edit["revision"]);
    server.SetMode(AgentMode::Dev);
    std::string error;
    GA_CHECK(bridge.Undo(error));
    GA_CHECK(!scene.FindByPath("/Pine")->HasComponent<InstanceComponent>());
    GA_CHECK(bridge.Redo(error));
    GA_CHECK(call("instance.query", {{"node", "/Pine"}, {"limit", 2}})["result"] == page["result"]);

    // Rule storage is opt-in. Its edits use the initial accepted placement
    // order, so removing the first item must not redirect the second edit.
    auto source = [&]() { return scene.FindByPath("/Pine")->GetComponent<InstanceComponent>()->SerializeSource(); };
    GA_CHECK(source()["explicit_instances"].size() == 20);
    scatter["count"] = 20;
    scatter["persist_rule"] = true;
    scatter["overrides"] = {
        {"remove", {0}}, {"replace", json::array({{{"index", 1}, {"color_tint", {1, 0, 0}}}})},
        {"add", json::array({{{"position", {1, 2, 3}}}})}
    };
    const auto placed = call("mesh.scatter_instances", scatter);
    GA_CHECK(placed["ok"] == true);
    if (!placed["ok"].get<bool>()) return;
    GA_CHECK(placed["result"]["instance_count"] == 20);
    const auto compact = source();
    GA_CHECK(!compact.contains("explicit_instances"));
    GA_CHECK(compact.at("surface_rule").at("asset") == "hill");
    GA_CHECK(!compact.at("surface_rule").contains("mesh_graph"));
    auto rows = [&]() { return call("instance.query", {{"node", "/Pine"}}).at("result").at("instances"); };
    const auto expected = rows();
    GA_CHECK(expected.at(0).at("position") == page.at("result").at("instances").at(1).at("position"));
    GA_CHECK(expected.at(0).at("color_tint") == json::array({1, 0, 0, 1}));
    GA_CHECK(expected.at(19).at("position") == json::array({1, 2, 3}));
    const auto frozen = json::parse(scene.Serialize().dump());
    GA_CHECK(scene.Deserialize(frozen, error));
    GA_CHECK(rows() == expected && source() == compact);
    GA_CHECK(bridge.Undo(error));
    GA_CHECK(source().contains("explicit_instances"));
    GA_CHECK(bridge.Redo(error));
    GA_CHECK(rows() == expected && source() == compact);
    const auto depth = bridge.UndoDepth();
    for (const auto& bad : json::array({
        {{"remove", {1, 1}}}, {{"remove", {20}}}, {{"remove", {0}}, {"replace", {{{"index", 0}, {"scale", 1}}}}},
        {{"add", {{{"unknown", 1}}}}}, {{"replace", {{{"index", 0}, {"scale", -1}}}}}
    }))
    {
        auto invalid = scatter;
        invalid["overrides"] = bad;
        GA_CHECK(call("mesh.scatter_instances", invalid)["ok"] == false);
        GA_CHECK(rows() == expected && bridge.UndoDepth() == depth);
    }
    auto broken = frozen;
    broken["procedural_assets"]["meshes"]["hill"]["mesh_graph"]["nodes"]["m"]["resolution_xy"] = 12;
    GA_CHECK(!scene.Deserialize(broken, error));
    GA_CHECK(rows() == expected);
    broken = frozen;
    broken["root"]["children"][1]["components"]["Instance"]["surface_rule"]["sampling"]["seed"] = 100;
    GA_CHECK(!scene.Deserialize(broken, error));
    GA_CHECK(rows() == expected);
    // A later edit to the source asset must preserve the authored scatter.
    auto replacement = graph;
    replacement["nodes"]["m"]["resolution_xy"] = 12;
    GA_CHECK(scene.ProceduralAssets().DefineMesh("hill", replacement, json::object(), error));
    GA_CHECK(source().at("surface_rule").contains("mesh_graph"));
    GA_CHECK(scene.Deserialize(scene.Serialize(), error));
    GA_CHECK(rows() == expected);
    scene.FindByPath("/Pine")->GetComponent<InstanceComponent>()->BakeToExplicit();
    GA_CHECK(source()["explicit_instances"].size() == 20 && !source().contains("surface_rule"));
}

void TestSceneAgentBridge()
{
    Scene scene;
    SceneNode& camNode = scene.CreateNode("MainCamera", &scene.Root(), SceneNodeFlags::Locked);
    camNode.AddComponent<CameraComponent>().isPrimary_ = true;

    AgentServer server;
    server.SetMode(AgentMode::Dev);
    SceneAgentBridge bridge(scene);
    bridge.Attach(server);

    auto call = [&](const std::string& cmd, const nlohmann::json& params,
        AgentDetailLevel detail = AgentDetailLevel::Full,
        std::optional<std::uint64_t> expectedRev = std::nullopt) -> nlohmann::json {
        nlohmann::json env{
            {"command", cmd},
            {"params", params},
            {"detail", AgentDetailLevelName(detail)},
        };
        if (expectedRev)
            env["expected_revision"] = *expectedRev;
        return server.DispatchEnvelope(env);
    };

    // Schema & summary tree
    const auto schema = call("scene.schema", nlohmann::json::object());
    GA_CHECK(schema["ok"] == true);
    GA_CHECK(schema["result"]["components"].contains("Light"));
    const auto treeSum = call("scene.tree", nlohmann::json::object(), AgentDetailLevel::Summary);
    GA_CHECK(treeSum["ok"] == true && treeSum["truncated"] == true);

    // Atomic batch with $ref and failure rollback
    const std::size_t baseCount = scene.NodeCount();
    const auto badBatch = call("scene.batch", {{"ops", nlohmann::json::array({
        {{"op", "spawn_primitive"}, {"ref", "tmp"}, {"name", "Tmp"}, {"primitive", "box"}},
        {{"op", "set"}, {"node", "$tmp"}, {"components", {{"Model", {{"metallic", 5.0}}}}}},
    })}});
    GA_CHECK(badBatch["ok"] == false);
    GA_CHECK(badBatch["error"]["code"] == "batch_failed");
    GA_CHECK(scene.NodeCount() == baseCount);

    const auto goodBatch = call("scene.batch", {{"ops", nlohmann::json::array({
        {{"op", "spawn_primitive"}, {"ref", "orb"}, {"name", "Orb"}, {"primitive", "sphere"},
         {"position", {1.0, 2.0, 3.0}}, {"metallic", 0.8}, {"roughness", 0.2}},
        {{"op", "create_node"}, {"name", "OrbLight"}, {"parent", "$orb"},
         {"components", {{"Light", {{"light_type", "point"}, {"intensity", 5.0}}}}}},
    })}});
    GA_CHECK(goodBatch["ok"] == true);
    GA_CHECK(scene.NodeCount() == baseCount + 2);
    GA_CHECK(scene.FindByPath("/Orb/OrbLight") != nullptr);

    // Query & InspectHub
    const auto query = call("scene.query", {{"components", nlohmann::json::array({"Light"})}});
    GA_CHECK(query["ok"] == true && query["result"]["count"] == 1);
    nlohmann::json inspected;
    std::string inspectErr;
    GA_CHECK(InspectHub::Get().Query("scene.by_name.Orb.world_position.2", AgentDetailLevel::Full, inspected, inspectErr));
    GA_CHECK(Near(inspected.get<float>(), 3.0f, 1e-4f));

    // Action invoke on Camera
    const auto invoked = call("scene.invoke", {
        {"node", "/MainCamera"},
        {"component", "Camera"},
        {"action", "look_at"},
        {"args", {{"target", {1.0, 2.0, 3.0}}}},
    });
    GA_CHECK(invoked["ok"] == true);

    // Stale revision rejection
    const std::uint64_t revNow = server.Revision();
    const auto stale = call("scene.set", {{"node", "/Orb"}, {"active", false}}, AgentDetailLevel::Full, revNow - 1);
    GA_CHECK(stale["ok"] == false && stale["error"]["code"] == "stale_revision");

    // Undo / Redo
    GA_CHECK(call("scene.undo", nlohmann::json::object())["ok"] == true); // undo look_at
    GA_CHECK(call("scene.undo", nlohmann::json::object())["ok"] == true); // undo batch
    GA_CHECK(scene.NodeCount() == baseCount);
    GA_CHECK(call("scene.redo", nlohmann::json::object())["ok"] == true); // redo batch
    GA_CHECK(scene.NodeCount() == baseCount + 2);

    // ReadOnly permission enforcement
    server.SetMode(AgentMode::ReadOnly);
    const auto denied = call("scene.spawn_primitive", {{"primitive", "box"}});
    GA_CHECK(denied["ok"] == false && denied["error"]["code"] == "permission_denied");
    server.SetMode(AgentMode::Dev);

    // Save / Load roundtrip (unique file name to avoid parallel test collisions)
    const std::filesystem::path tmpFile = std::filesystem::temp_directory_path() /
        ("aurora_scene_unit_test_" + std::to_string(std::uintptr_t(&scene)) + ".json");
    GA_CHECK(call("scene.save", {{"path", tmpFile.u8string()}})["ok"] == true);
    scene.Clear(false);
    GA_CHECK(scene.NodeCount() == 1);
    GA_CHECK(call("scene.load", {{"path", tmpFile.u8string()}})["ok"] == true);
    GA_CHECK(scene.FindByPath("/Orb/OrbLight") != nullptr);
    std::error_code ec;
    std::filesystem::remove(tmpFile, ec);
}

void TestSceneAgentQueriesAndBatch()
{
    using nlohmann::json;
    Scene scene;
    auto& a = scene.CreateNode("A");
    a.AddComponent<LightComponent>().intensity_ = 4.0f;
    a.SetLocalPosition({1.0f, 2.0f, 3.0f});
    auto& b = scene.CreateNode("B");
    b.AddComponent<LightComponent>().intensity_ = 5.0f;
    b.SetActive(false);
    scene.CreateNode("Other").AddComponent<ModelComponent>().localBounds_ =
        AABB({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f});

    AgentServer server;
    server.SetMode(AgentMode::Dev);
    SceneAgentHooks hooks;
    hooks.onLoadCustomModel = [](SceneNode&, const std::filesystem::path&, std::string&) -> bool {
        throw std::runtime_error("test loader exception");
    };
    SceneAgentBridge bridge(scene, std::move(hooks));
    bridge.Attach(server);
    auto call = [&](const char* command, json params, const char* detail = "summary") {
        return server.DispatchEnvelope({{"command", command}, {"params", std::move(params)}, {"detail", detail}});
    };

    const auto brief = call("scene.schema", {{"component", "Light"}});
    const auto full = call("scene.schema", {{"component", "Light"}}, "full");
    GA_CHECK(brief["truncated"] == true && !brief["omitted"].empty() && full["truncated"] == false);
    GA_CHECK(brief["result"]["components"].size() == 1);
    GA_CHECK(brief["result"]["components"]["Light"]["fields"].size() <
        full["result"]["components"]["Light"]["fields"].size());

    json query{{"components", json::array({"Light"})}, {"limit", 1},
        {"fields", json::array({"name", "components.Light.intensity", "world_position"})}};
    const auto page = call("scene.query", query);
    GA_CHECK(page["truncated"] == true && page["result"]["count"] == 1 && page["result"]["total"] == 2);
    GA_CHECK(page["result"]["next_offset"] == 1);
    const auto& row = page["result"]["nodes"][0];
    GA_CHECK(row.size() == 3 && row["name"] == "A" && row["world_position"][2] == 3);
    GA_CHECK(row["components"]["Light"].size() == 1 && row["components"]["Light"]["intensity"] == 4);
    query["offset"] = 1;
    const auto last = call("scene.query", query);
    GA_CHECK(last["result"]["nodes"][0]["name"] == "B" && !last["result"].contains("next_offset"));
    query["count_only"] = true;
    query["active_only"] = true;
    const auto count = call("scene.query", query);
    GA_CHECK(count["result"]["count"] == 1 && !count["result"].contains("nodes"));
    GA_CHECK(call("scene.query", {{"limit", -1}})["error"]["code"] == "invalid_params");
    GA_CHECK(call("scene.query", {{"fields", json::array({"bogus"})}})["ok"] == false);
    GA_CHECK(call("scene.query", {{"bounds_contains_point", {0, 0, 0}}})["result"]["count"] == 1);
    GA_CHECK(call("scene.query", {{"bounds_intersects", {{"min", {2, 2, 2}}, {"max", {5, 5, 5}}}}})
        ["result"]["count"] == 0);

    json value;
    std::string err;
    GA_CHECK(InspectHub::Get().Query("scene/by_name/A/world_position/1", AgentDetailLevel::Full, value, err));
    GA_CHECK(value == 2);
    GA_CHECK(bridge.BuildInspectValue(AgentDetailLevel::Summary, "by_name.A")["by_name"].size() == 1);
    GA_CHECK(bridge.BuildInspectValue(AgentDetailLevel::Summary, "node_count")["by_name"].empty());
    GA_CHECK(!InspectHub::Get().Query("scene.by_name.Missing", AgentDetailLevel::Full, value, err));

    const auto initialRevision = server.Revision();
    const json create{{"op", "create_node"}, {"name", "Lamps"}, {"ref", "group"}};
    GA_CHECK(call("scene.batch", {{"ops", json::array()}})["error"]["code"] == "invalid_params");
    auto expectRollback = [&](const json& bad) {
        const auto failed = call("scene.batch", {{"ops", json::array({create, bad})}, {"compact", true}});
        GA_CHECK(failed["error"]["code"] == "batch_failed" && failed["error"]["details"]["failed_index"] == 1);
        GA_CHECK(!scene.FindByPath("/Lamps") && scene.NodeCount() == 4);
        GA_CHECK(bridge.UndoDepth() == 0 && server.Revision() == initialRevision);
    };
    expectRollback(create);
    expectRollback({{"op", "spawn_primitive"}, {"primitive", false}});
    expectRollback({{"op", "load_model"}, {"path", "hook.fbx"}});
    const auto created = call("scene.batch", {{"ops", json::array({create,
        {{"op", "spawn_primitive"}, {"name", "Bulb"}, {"parent", "$group"}}})}, {"compact", true}});
    GA_CHECK(created["truncated"] == true && created["result"]["applied_count"] == 2);
    GA_CHECK(!created["result"].contains("results") && created["result"]["refs"]["group"].is_number());
    GA_CHECK(scene.FindByPath("/Lamps/Bulb") && bridge.UndoDepth() == 1);
    GA_CHECK(bridge.Undo(err) && scene.NodeCount() == 4);
    GA_CHECK(bridge.Redo(err) && scene.NodeCount() == 6);
}

void TestSceneAgentDuplicate()
{
    using nlohmann::json;
    Scene scene;
    auto& lantern = scene.CreateNode("Lantern", nullptr, SceneNodeFlags::Locked);
    lantern.AddComponent<LightComponent>().intensity_ = 6.0f;
    lantern.AddTag("original");
    auto& lamp = scene.CreateNode("Lamp", &lantern);
    auto& bulb = scene.CreateNode("Bulb", &lamp);
    bulb.AddComponent<LightComponent>().intensity_ = 1.0f;
    bulb.SetLocalPosition({0.0f, 0.0f, 2.0f});
    const auto baseCount = scene.NodeCount();
    std::string err;
    const auto initial = scene.Revision();
    GA_CHECK(!scene.DuplicateNode(lantern.Id(), &lantern, err));
    GA_CHECK(!scene.DuplicateNode(lantern.Id(), &bulb, err));
    Scene other;
    GA_CHECK(!scene.DuplicateNode(lantern.Id(), &other.Root(), err));
    GA_CHECK(scene.Revision() == initial && scene.NodeCount() == baseCount);

    AgentServer server;
    server.SetMode(AgentMode::Dev);
    SceneAgentBridge bridge(scene);
    bridge.Attach(server);
    auto call = [&](const char* command, const json& params) {
        return server.DispatchEnvelope({{"command", command}, {"params", params}});
    };
    const json overrides{
        {"node", "/Lantern"}, {"name", "Small"}, {"active", false}, {"tags", {"small"}},
        {"transform", {{"position", {1, 0, 0}}, {"scale", {0.5, 0.5, 0.5}}}},
        {"components", {{"Light", {{"intensity", 3.0}}}}}
    };
    server.SetMode(AgentMode::ReadOnly);
    GA_CHECK(call("scene.duplicate_node", overrides)["error"]["code"] == "permission_denied");
    server.SetMode(AgentMode::Dev);
    GA_CHECK(call("scene.duplicate_node", {{"node", "/Lantern"}, {"parent", "/Lantern/Lamp"}})["ok"] == false);
    GA_CHECK(scene.Revision() == initial && scene.NodeCount() == baseCount && bridge.UndoDepth() == 0);
    const auto direct = call("scene.duplicate_node", overrides);
    GA_CHECK(direct["ok"] == true && direct["result"]["path"] == "/Small");
    const SceneNode* small = scene.FindByPath("/Small");
    GA_CHECK(small && !small->IsLocked() && !small->IsActive() && small->HasTag("small") && !small->HasTag("original"));
    GA_CHECK(small && small->GetComponent<LightComponent>() &&
        Near(small->GetComponent<LightComponent>()->intensity_, 3.0f));
    const auto* copiedBulb = scene.FindByPath("/Small/Lamp/Bulb");
    GA_CHECK(copiedBulb && NearVec3(copiedBulb->WorldPosition(), {1.0f, 0.0f, 1.0f}));
    GA_CHECK(bridge.Undo(err) && scene.NodeCount() == baseCount);

    // Preserve the redo stack and agent revision on failed standalone overrides.
    const auto revision = server.Revision();
    json invalid = overrides;
    invalid["transform"]["space"] = false;
    GA_CHECK(call("scene.duplicate_node", invalid)["error"]["code"] == "scene_edit_failed");
    GA_CHECK(scene.NodeCount() == baseCount && bridge.UndoDepth() == 0 && bridge.RedoDepth() == 1);
    GA_CHECK(server.Revision() == revision);

    const json group{{"op", "create_node"}, {"name", "Row"}, {"ref", "row"}};
    const json copy{{"op", "duplicate_node"}, {"node", "/Lantern"}, {"parent", "$row"},
        {"name", "West"}, {"ref", "copy"}, {"transform", {{"position", {2, 0, 0}}}}};
    const json adjust{{"op", "set"}, {"node", "$copy/Lamp/Bulb"},
        {"components", {{"Light", {{"intensity", 8.0}}}}}};
    const json sibling{{"op", "duplicate_node"}, {"node", "$copy/Lamp/Bulb"},
        {"parent", "$copy/Lamp"}, {"name", "Spare"}, {"ref", "spare"}};
    const auto batch = call("scene.batch", {{"compact", true}, {"ops", json::array({group, copy, adjust, sibling})}});
    const auto* spare = scene.FindByPath("/Row/West/Lamp/Spare");
    GA_CHECK(batch["ok"] == true && spare && spare->Id() == batch["result"]["refs"]["spare"].get<NodeId>());
    GA_CHECK(spare && spare->GetComponent<LightComponent>() && spare->GetComponent<LightComponent>()->Owner() == spare &&
        Near(spare->GetComponent<LightComponent>()->intensity_, 8.0f));
    const auto* original = scene.FindByPath("/Lantern/Lamp/Bulb");
    GA_CHECK(original && original->GetComponent<LightComponent>() &&
        Near(original->GetComponent<LightComponent>()->intensity_, 1.0f));
    GA_CHECK(bridge.UndoDepth() == 1 && bridge.RedoDepth() == 0);
    GA_CHECK(bridge.Undo(err) && scene.NodeCount() == baseCount);
    GA_CHECK(bridge.Redo(err) && scene.FindByPath("/Row/West/Lamp/Spare"));
    GA_CHECK(bridge.Undo(err) && scene.NodeCount() == baseCount);

    auto reject = [&](const json& op) {
        const auto before = server.Revision();
        const auto failed = call("scene.batch", {{"ops", json::array({group, copy, op})}});
        GA_CHECK(failed["error"]["code"] == "batch_failed" && failed["error"]["details"]["failed_index"] == 2);
        GA_CHECK(server.Revision() == before && bridge.UndoDepth() == 0 && bridge.RedoDepth() == 1);
        GA_CHECK(scene.NodeCount() == baseCount && !scene.FindByPath("/Row"));
    };
    reject({{"op", "duplicate_node"}, {"node", "$copy"}, {"parent", "$copy/Lamp"}});
    reject({{"op", "duplicate_node"}, {"node", "$copy"}, {"ref", "copy"}});
    reject({{"op", "duplicate_node"}, {"node", "$copy"}, {"components", {{"Light", {{"intensity", -1}}}}}});
    reject({{"op", "delete_node"}, {"node", "$copy/../Lamp"}});
    reject({{"op", "delete_node"}, {"node", "$copy/Missing"}});

    const json sameName{{"op", "create_node"}, {"name", "Lamp"}, {"parent", "$copy"}};
    const auto ambiguous = call("scene.batch", {{"ops", json::array({group, copy, sameName, adjust})}});
    GA_CHECK(ambiguous["error"]["code"] == "batch_failed" && ambiguous["error"]["details"]["failed_index"] == 3);
    GA_CHECK(scene.NodeCount() == baseCount);

    // Slash-containing ref names predate relative paths. Resolve an exact match first.
    const json legacy{{"op", "create_node"}, {"name", "Legacy"}, {"ref", "copy/Lamp"}};
    const json rename{{"op", "set"}, {"node", "$copy/Lamp"}, {"name", "Renamed"}};
    GA_CHECK(call("scene.batch", {{"ops", json::array({group, copy, legacy, rename})}})["ok"] == true);
    GA_CHECK(scene.FindByPath("/Renamed") && scene.FindByPath("/Row/West/Lamp"));
}

void TestSceneAgentPropertyHistory()
{
    using nlohmann::json;
    Scene scene;
    scene.CreateNode("Lamp").AddComponent<LightComponent>().intensity_ = 2.0f;
    scene.CreateNode("Post").AddComponent<PostProcessComponent>().bloom_.intensity = 0.2f;
    AgentServer server;
    server.SetMode(AgentMode::Dev);
    SceneAgentBridge bridge(scene);
    bridge.Attach(server);
    auto call = [&](const char* command, const json& params) {
        return server.DispatchEnvelope({{"command", command}, {"params", params}});
    };
    // Reacquire components after structural undo/redo.
    auto lamp = [&]() -> LightComponent* {
        SceneNode* n = scene.FindByPath("/Lamp");
        return n ? n->GetComponent<LightComponent>() : nullptr;
    };
    auto post = [&]() -> PostProcessComponent* {
        SceneNode* n = scene.FindByPath("/Post");
        return n ? n->GetComponent<PostProcessComponent>() : nullptr;
    };
    auto changeLight = [](float intensity) {
        return json{{"op", "set"}, {"node", "/Lamp"}, {"components", {{"Light", {{"intensity", intensity}}}}}};
    };
    auto changeBloom = [](float intensity) {
        return json{{"op", "set"}, {"node", "/Post"},
            {"components", {{"PostProcess", {{"bloom", {{"intensity", intensity}}}}}}}};
    };
    std::string err;
    json single = changeLight(3.0f);
    single.erase("op");
    GA_CHECK(call("scene.set", single)["ok"] == true);
    lamp()->range_ = 42.0f;
    GA_CHECK(bridge.Undo(err) && Near(lamp()->intensity_, 2.0f) && Near(lamp()->range_, 42.0f));
    GA_CHECK(bridge.Redo(err) && Near(lamp()->intensity_, 3.0f) && Near(lamp()->range_, 42.0f));

    json edits = json::array({changeLight(4.0f), changeBloom(0.4f), changeLight(5.0f), changeBloom(0.5f)});
    GA_CHECK(call("scene.batch", {{"ops", edits}})["ok"] == true);
    GA_CHECK(bridge.UndoDepth() == 2 && Near(lamp()->intensity_, 5.0f) && Near(post()->bloom_.intensity, 0.5f));
    post()->bloom_.threshold = 2.0f;
    GA_CHECK(bridge.Undo(err) && Near(lamp()->intensity_, 3.0f) && Near(post()->bloom_.intensity, 0.2f));
    GA_CHECK(Near(post()->bloom_.threshold, 2.0f));
    GA_CHECK(bridge.Redo(err) && Near(lamp()->intensity_, 5.0f) && Near(post()->bloom_.intensity, 0.5f));
    GA_CHECK(Near(post()->bloom_.threshold, 2.0f));

    // A failed multi-property edit must not push history or commit an earlier operation.
    edits.push_back(changeLight(-1.0f));
    GA_CHECK(call("scene.batch", {{"ops", edits}})["ok"] == false);
    GA_CHECK(bridge.UndoDepth() == 2 && Near(lamp()->intensity_, 5.0f) && Near(post()->bloom_.intensity, 0.5f));

    const json mixed = json::array({changeLight(6.0f), {{"op", "create_node"}, {"name", "Marker"}}});
    GA_CHECK(call("scene.batch", {{"ops", mixed}})["ok"] == true);
    GA_CHECK(bridge.Undo(err) && !scene.FindByPath("/Marker") && Near(lamp()->intensity_, 5.0f));
    GA_CHECK(bridge.Undo(err) && Near(lamp()->intensity_, 3.0f));
    GA_CHECK(bridge.Redo(err) && Near(lamp()->intensity_, 5.0f));
    GA_CHECK(bridge.Redo(err) && scene.FindByPath("/Marker") && Near(lamp()->intensity_, 6.0f));

    // Read-only fields are serialized, but cannot be replayed as inverse patches.
    scene.FindByPath("/Marker")->AddComponent<ModelComponent>();
    const json invalid = json::array({changeLight(7.0f), {{"op", "set"}, {"node", "/Marker"},
        {"components", {{"Model", {{"vertex_count", 9}}}}}}});
    const auto rejected = call("scene.batch", {{"ops", invalid}});
    GA_CHECK(rejected["error"]["code"] == "batch_failed" && Near(lamp()->intensity_, 6.0f));
}

void TestHardeningAndP0P1Features()
{
    using nlohmann::json;

    // 1. MatrixInverse & Matrix4::Inverse with non-uniform scale and singular matrix.
    {
        Matrix4f s = Matrix4f::Scale({2.0f, 3.0f, 4.0f});
        Matrix4f t = Matrix4f::Translate({5.0f, -6.0f, 7.0f});
        Matrix4f m, inv, prod;
        MatrixMultiply(m, s, t);
        MatrixInverse(inv, m);
        MatrixMultiply(prod, m, inv);
        GA_CHECK(Near(prod._11, 1.0f, 1e-4f) && Near(prod._22, 1.0f, 1e-4f) &&
                 Near(prod._33, 1.0f, 1e-4f) && Near(prod._44, 1.0f, 1e-4f) &&
                 Near(prod._41, 0.0f, 1e-4f) && Near(prod._42, 0.0f, 1e-4f) && Near(prod._43, 0.0f, 1e-4f));
        Matrix4f mInv = m.Inverse();
        MatrixMultiply(prod, m, mInv);
        GA_CHECK(Near(prod._11, 1.0f, 1e-4f) && Near(prod._22, 1.0f, 1e-4f) && Near(prod._33, 1.0f, 1e-4f));
        Matrix4f singular = Matrix4f::ZERO;
        Matrix4f out = Matrix4f::IDENTITY;
        MatrixInverse(out, singular);
        bool isZero = true;
        for (int i = 0; i < 16; ++i)
        {
            if (out.m[i] != 0.0f)
                isZero = false;
        }
        GA_CHECK(isZero);
    }

    // 2. Scaled parent SetWorldPosition & ReparentNode.
    {
        Scene s;
        auto& parent = s.CreateNode("Parent");
        parent.SetLocalScale({2.0f, 2.0f, 2.0f});
        parent.SetLocalPosition({1.0f, 0.0f, 0.0f});
        auto& child = s.CreateNode("Child", &parent);
        child.SetWorldPosition({5.0f, 4.0f, 6.0f});
        const Vector3f wp = child.WorldPosition();
        GA_CHECK(Near(wp.x, 5.0f, 1e-4f) && Near(wp.y, 4.0f, 1e-4f) && Near(wp.z, 6.0f, 1e-4f));
        const Vector3f lp = child.LocalTransform().GetTranslation();
        GA_CHECK(Near(lp.x, 2.0f, 1e-4f) && Near(lp.y, 2.0f, 1e-4f) && Near(lp.z, 3.0f, 1e-4f));
    }

    // 3. Duplicate / reserved node ID rejection & malformed JSON safety.
    {
        Scene s;
        s.CreateNode("Valid");
        const json goodDoc = s.Serialize(AgentDetailLevel::Full);
        json dupDoc = goodDoc;
        json extra = goodDoc["root"]["children"][0];
        extra["name"] = "DupId";
        dupDoc["root"]["children"].push_back(extra);
        std::string err;
        GA_CHECK(!s.Deserialize(dupDoc, err));
        GA_CHECK(s.NodeCount() == 2 && s.FindByPath("/Valid") != nullptr);

        json badType = goodDoc;
        badType["root"]["children"][0]["active"] = "yes";
        GA_CHECK(!s.Deserialize(badType, err));
        GA_CHECK(s.NodeCount() == 2 && s.FindByPath("/Valid") != nullptr);
    }

    // 4. Reflection ParseUInt64 signed non-negative & float overflow rejection.
    {
        std::uint64_t u = 0;
        std::string err;
        GA_CHECK(ReflectionDetail::ParseUInt64(json(42), u, std::nullopt, std::nullopt, err) && u == 42u);
        GA_CHECK(!ReflectionDetail::ParseUInt64(json(-1), u, std::nullopt, std::nullopt, err));
        float f = 0.0f;
        GA_CHECK(!ReflectionDetail::FieldTraits<float>::FromJson(json(1e300), f, std::nullopt, std::nullopt, err));
        std::int64_t i64 = 0;
        GA_CHECK(!ReflectionDetail::ParseInt64(json((std::numeric_limits<std::uint64_t>::max)()), i64, std::nullopt, std::nullopt, err));
    }

    // 5. CameraComponent wide FOV roundtrip & inverted clamp bounds safety.
    {
        Scene s;
        auto& camNode = s.CreateNode("Cam");
        auto& cam = camNode.AddComponent<CameraComponent>();
        cam.fovDeg_ = 140.0f;
        cam.minPitch_ = 1.0f;
        cam.maxPitch_ = -1.0f;
        cam.ClampRigAngles();
        GA_CHECK(cam.minPitch_ <= cam.maxPitch_);
        const json doc = s.Serialize(AgentDetailLevel::Full);
        Scene s2;
        std::string err;
        GA_CHECK(s2.Deserialize(doc, err));
        auto* cam2 = s2.FindFirstComponent<CameraComponent>(false);
        GA_CHECK(cam2 && Near(cam2->fovDeg_, 140.0f, 1e-3f));
    }

    // 6. SceneDiagnostics CPU test: empty camera, external node state, cbuffer_hdr, render.refresh.
    {
        Scene s;
        auto& box = s.CreateNode("HdrBox");
        auto& bm = box.AddComponent<ModelComponent>();
        bm.source_ = ModelSource::Primitive;
        bm.overrideMaterial_ = true;
        bm.emissive_ = Vector3f(4.0f, 0.5f, 0.0f);
        bm.SetStats(AABB({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}), 24, 12, 1, 1, false);
        AgentServer server;
        server.SetMode(AgentMode::Dev);
        SceneAgentBridge bridge(s);
        bridge.Attach(server);

        auto publishFrame = [&](bool withCamera) {
            ExtractedRenderScene extracted = ExtractRenderScene(s, 16.0f / 9.0f);
            extracted.hasCamera = withCamera;
            if (!extracted.dynamicModels.empty())
            {
                extracted.dynamicModels[0].meshReady = true;
                extracted.dynamicModels[0].submittedDraws = 1;
                extracted.dynamicModels[0].solidDraws = 1;
            }
            SceneFrameInfo info;
            info.width = 640;
            info.height = 360;
            info.left = 80;
            info.top = 40;
            info.dynamicReceivesShadow = true;
            ScopedSceneCounters counters(false);
            bridge.Diagnostics().Publish(extracted, info, counters);
        };

        publishFrame(false);
        const auto noCamFrustum = server.DispatchEnvelope({{"command", "camera.frustum"}, {"params", json::object()}});
        GA_CHECK(noCamFrustum["ok"] == false && noCamFrustum["error"]["code"] == "invalid_camera");

        const auto matResp = server.DispatchEnvelope({
            {"command", "render.material_status"},
            {"params", {{"node", "/HdrBox"}}},
        });
        GA_CHECK(matResp["ok"] == true);
        const auto& row = matResp["result"]["nodes"][0];
        GA_CHECK(row["source"] == "cbuffer_hdr" && Near(row["effective_emissive"][0].get<float>(), 4.0f, 1e-4f));

        AgentHostHooks hooks;
        hooks.renderDiagnosticFrame = [&](std::string&) {
            publishFrame(false);
            return true;
        };
        server.SetHostHooks(hooks);
        const auto refreshResp = server.DispatchEnvelope({{"command", "render.refresh"}, {"params", json::object()}});
        GA_CHECK(refreshResp["ok"] == true && refreshResp["result"]["refreshed"] == true &&
                 refreshResp["result"]["stale"] == false);

        // A view switch (e.g. the UV page) may draw UI only and return true
        // without publishing a scene frame. Never acknowledge the old serial.
        publishFrame(true);
        const auto frustum = server.DispatchEnvelope({{"command", "camera.frustum"}, {"params", json::object()}});
        GA_CHECK(frustum["ok"] == true && frustum["result"]["viewport"] == json::array({80, 40, 640, 360}));
        hooks.renderDiagnosticFrame = [](std::string&) { return true; };
        server.SetHostHooks(hooks);
        const auto skipped = server.DispatchEnvelope({{"command", "render.refresh"}, {"params", json::object()}});
        GA_CHECK(skipped["ok"] == false && skipped["error"]["code"] == "frame_unavailable");
        GA_CHECK(!GpuDrivenScene::ConsumeExactReadbackRequest());
        const auto waiting = server.DispatchEnvelope({{"command", "texture.wait"}, {"params", json::object()}});
        GA_CHECK(waiting["ok"] == false && waiting["error"]["code"] == "refresh_failed");
    }

    // 7. set_where, delete_where, scene.overlaps & CommitExternalEdit incremental undo.
    {
        Scene s;
        auto& a = s.CreateNode("A");
        a.SetTags({"grp"});
        auto& am = a.AddComponent<ModelComponent>();
        am.source_ = ModelSource::Primitive;
        am.localBounds_ = AABB({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f});
        auto& b = s.CreateNode("B");
        b.SetTags({"grp"});
        b.SetLocalPosition({1.0f, 0.0f, 0.0f});
        auto& bm = b.AddComponent<ModelComponent>();
        bm.source_ = ModelSource::Primitive;
        bm.localBounds_ = AABB({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f});

        AgentServer server;
        server.SetMode(AgentMode::Dev);
        SceneAgentBridge bridge(s);
        bridge.Attach(server);
        const auto ov = server.DispatchEnvelope({{"command", "scene.overlaps"}, {"params", json::object()}});
        GA_CHECK(ov["ok"] == true && ov["result"]["total"] == 1);

        const auto sw = server.DispatchEnvelope({
            {"command", "scene.batch"},
            {"params", {{"ops", json::array({
                {{"op", "set_where"}, {"where", {{"tag", "grp"}}},
                 {"components", {{"Model", {{"roughness", 0.25}}}}}},
            })}}},
        });
        GA_CHECK(sw["ok"] == true && sw["result"]["results"][0]["matched"] == 2);
        GA_CHECK(Near(am.roughness_, 0.25f) && Near(bm.roughness_, 0.25f));

        // Incremental undo of transform & name
        const auto txEdit = server.DispatchEnvelope({
            {"command", "scene.set"},
            {"params", {{"node", "/A"}, {"name", "ARenamed"}, {"transform", {{"position", {5.0, 0.0, 0.0}}}}}},
        });
        GA_CHECK(txEdit["ok"] == true && s.FindByPath("/ARenamed") != nullptr);
        std::string err;
        GA_CHECK(bridge.Undo(err) && s.FindByPath("/A") != nullptr && Near(a.LocalTransform().GetTranslation().x, 0.0f, 1e-4f));

        // CommitExternalEdit (Inspector transaction; reacquire node after full-snapshot undo)
        const std::uint64_t revBefore = server.Revision();
        json snap = bridge.CaptureUndoState();
        b.SetLocalPosition({9.0f, 0.0f, 0.0f});
        bridge.CommitExternalEdit(std::move(snap), "ui.transform");
        GA_CHECK(server.Revision() == revBefore + 1);
        GA_CHECK(bridge.Undo(err));
        const SceneNode* bAfter = s.FindByPath("/B");
        GA_CHECK(bAfter && Near(bAfter->LocalTransform().GetTranslation().x, 1.0f, 1e-4f));

        const auto dw = server.DispatchEnvelope({
            {"command", "scene.batch"},
            {"params", {{"ops", json::array({
                {{"op", "delete_where"}, {"where", {{"tag", "grp"}}}},
            })}}},
        });
        GA_CHECK(dw["ok"] == true && dw["result"]["results"][0]["deleted_count"] == 2 && s.NodeCount() == 1);
    }

    // SceneAgentBridge onSceneRestored must survive Attach() and be cleared on destruction.
    {
        Scene s;
        const json saved = s.Serialize(AgentDetailLevel::Full);
        AgentServer server;
        int restoreCount = 0;
        {
            SceneAgentHooks hooks;
            hooks.onSceneRestored = [&](Scene&) { ++restoreCount; };
            SceneAgentBridge bridge(s, std::move(hooks));
            bridge.Attach(server);
            std::string err;
            GA_CHECK(s.Deserialize(saved, err));
            GA_CHECK(restoreCount == 1);
        }
        std::string err;
        GA_CHECK(s.Deserialize(saved, err));
        GA_CHECK(restoreCount == 1);
    }
}

void TestProfiler()
{
    Profiler& prof = Profiler::Get();
    prof.ResetHistory();

    // Default state: off and overlay hidden.
    GA_CHECK(!prof.IsEnabled());
    GA_CHECK(prof.OverlayMode() == 0);
    GA_CHECK(!prof.IsCapturing());

    // Calling capture APIs while disabled must be a complete no-op.
    prof.BeginFrame();
    {
        GA_PROFILE_SCOPE_CAT("DisabledScope", ProfileCategory::Render);
        prof.RecordDrawCall(RenderOperator::PT_TRIANGLELIST, 36, 1, true, false);
    }
    prof.EndFrame();
    GA_CHECK(prof.HistoryCount() == 0);
    GA_CHECK(prof.LatestFrame() == nullptr);

    // Register profiler CVars and verify console commands control enabled/overlay state.
    RegisterProfilerCVars();
    auto& cmd = GetCommandSystem();
    const auto statUnit = cmd.ExecuteConsoleLine("stat unit");
    GA_CHECK(statUnit.success);
    GA_CHECK(prof.IsEnabled());
    GA_CHECK(prof.OverlayMode() == 1);
    const auto* enabledVal = cmd.FindCVar("prof.Enabled");
    const auto* modeVal = cmd.FindCVar("prof.OverlayMode");
    GA_CHECK(enabledVal && std::get<bool>(*enabledVal));
    GA_CHECK(modeVal && std::get<std::int32_t>(*modeVal) == 1);

    // Verify nested scopes, sibling merging, primitive math, and per-scope render attribution.
    prof.BeginFrame();
    {
        GA_PROFILE_SCOPE_CAT("Parent", ProfileCategory::Frame);
        {
            GA_PROFILE_SCOPE_CAT("ShadowPass", ProfileCategory::Shadow);
            prof.RecordRenderPass();
            prof.RecordDrawCall(RenderOperator::PT_TRIANGLELIST, 36, 1, true, false);
            prof.RecordBufferUpdate(256);
        }
        {
            GA_PROFILE_SCOPE_CAT("ParticlePass", ProfileCategory::Render);
            prof.RecordComputeDispatch(2);
            prof.RecordDrawCall(RenderOperator::PT_TRIANGLESTRIP, 4, 1000000, false, true);
        }
        {
            GA_PROFILE_SCOPE_CAT("DebugPass", ProfileCategory::Render);
            prof.RecordDrawCall(RenderOperator::PT_LINELIST, 20, 1, false, false);
            prof.RecordDrawCall(RenderOperator::PT_LINESTRIP, 5, 1, false, false);
            prof.RecordDrawCall(RenderOperator::POINT_LIST, 8, 1, false, false);
        }
        // Repeated sibling scope should merge in hierarchyNodes.
        {
            GA_PROFILE_SCOPE_CAT("ChildA", ProfileCategory::Update);
        }
        {
            GA_PROFILE_SCOPE_CAT("ChildA", ProfileCategory::Update);
        }
    }
    prof.RecordUiDrawStats(3, 120, 240);
    prof.EndFrame();

    const FrameSnapshot* snap = prof.LatestFrame();
    GA_CHECK(snap != nullptr);
    if (snap)
    {
        const auto& rs = snap->renderStats;
        GA_CHECK(rs.drawCalls == 5);
        GA_CHECK(rs.drawIndexedCalls == 1);
        GA_CHECK(rs.drawNonIndexedCalls == 3);
        GA_CHECK(rs.drawInstancedCalls == 1);
        GA_CHECK(rs.computeDispatches == 2);
        GA_CHECK(rs.renderPasses == 1);
        GA_CHECK(rs.triangles == 2000012ull);
        GA_CHECK(rs.lines == 14ull);
        GA_CHECK(rs.points == 8ull);
        GA_CHECK(rs.vertices == 4000069ull);
        GA_CHECK(rs.instances == 1000000ull);
        GA_CHECK(rs.bufferUpdates == 1);
        GA_CHECK(rs.bufferUploadBytes == 256ull);
        GA_CHECK(rs.uiDrawCalls == 3);
        GA_CHECK(rs.uiTriangles == 120ull);
        GA_CHECK(rs.uiVertices == 240ull);

        bool foundParent = false, foundShadow = false, foundParticle = false, foundChildA = false;
        for (const auto& node : snap->hierarchyNodes)
        {
            GA_CHECK(node.selfMs >= 0.0);
            GA_CHECK(node.inclusiveMs >= node.selfMs - 1e-6);
            if (node.name && std::string(node.name) == "Parent")
            {
                foundParent = true;
                GA_CHECK(node.drawCalls == 5);
                GA_CHECK(node.computeDispatches == 2);
                GA_CHECK(node.triangles == 2000012ull);
            }
            else if (node.name && std::string(node.name) == "ShadowPass")
            {
                foundShadow = true;
                GA_CHECK(node.drawCalls == 1);
                GA_CHECK(node.triangles == 12ull);
            }
            else if (node.name && std::string(node.name) == "ParticlePass")
            {
                foundParticle = true;
                GA_CHECK(node.drawCalls == 1);
                GA_CHECK(node.computeDispatches == 2);
                GA_CHECK(node.triangles == 2000000ull);
            }
            else if (node.name && std::string(node.name) == "ChildA")
            {
                foundChildA = true;
                GA_CHECK(node.callCount == 2);
            }
        }
        GA_CHECK(foundParent && foundShadow && foundParticle && foundChildA);
        GA_CHECK(!snap->flatHotspots.empty());
    }

    // Verify ring buffer cap (240 frames) and pause freeze.
    for (int i = 0; i < 260; ++i)
    {
        prof.BeginFrame();
        GA_PROFILE_SCOPE_CAT("Tick", ProfileCategory::Frame);
        prof.EndFrame();
    }
    GA_CHECK(prof.HistoryCount() == Profiler::HistoryCapacity);
    const std::uint64_t frozenIndex = prof.LatestFrame() ? prof.LatestFrame()->frameIndex : 0;
    GA_CHECK(cmd.ExecuteConsoleLine("prof.pause").success);
    prof.BeginFrame();
    prof.EndFrame();
    GA_CHECK(prof.LatestFrame() && prof.LatestFrame()->frameIndex == frozenIndex);
    GA_CHECK(cmd.ExecuteConsoleLine("prof.resume").success);

    // Verify stat profiler, prof.summary, and stat off.
    GA_CHECK(cmd.ExecuteConsoleLine("stat profiler").success);
    GA_CHECK(prof.OverlayMode() == 2);
    const auto summary = cmd.ExecuteConsoleLine("prof.summary 5");
    GA_CHECK(summary.success && !summary.lines.empty());
    GA_CHECK(cmd.ExecuteConsoleLine("stat off").success);
    GA_CHECK(prof.OverlayMode() == 0);
    GA_CHECK(!prof.IsEnabled());
}

void TestRenderVisualizationAndRtaoSettings()
{
    RegisterRenderVisualizationCVars();
    RegisterRtaoCVars();
    RegisterRtShadowCVars();

    for (int i = 0; i < static_cast<int>(RenderVisualizationMode::Count); ++i)
    {
        const auto mode = static_cast<RenderVisualizationMode>(i);
        const char* name = RenderVisualizationModeName(mode);
        const char* label = RenderVisualizationModeLabel(mode);
        GA_CHECK(name && name[0] != '\0');
        GA_CHECK(label && label[0] != '\0');
        RenderVisualizationMode parsed = RenderVisualizationMode::Lit;
        GA_CHECK(ParseRenderVisualizationMode(name, parsed));
        GA_CHECK(parsed == mode);
    }

    RenderVisualizationMode parsed{};
    GA_CHECK(ParseRenderVisualizationMode("BASECOLOR", parsed) && parsed == RenderVisualizationMode::BaseColor);
    GA_CHECK(ParseRenderVisualizationMode("albedo", parsed) && parsed == RenderVisualizationMode::BaseColor);
    GA_CHECK(ParseRenderVisualizationMode("world-normal", parsed) && parsed == RenderVisualizationMode::WorldNormal);
    GA_CHECK(ParseRenderVisualizationMode("combined-ao", parsed) && parsed == RenderVisualizationMode::CombinedAO);
    GA_CHECK(!ParseRenderVisualizationMode("nonexistent-mode", parsed));

    GA_CHECK(GetHdrDisplayMode(RenderVisualizationMode::Lit) == HdrDisplayMode::AcesTonemap);
    GA_CHECK(GetHdrDisplayMode(RenderVisualizationMode::DirectLighting) == HdrDisplayMode::AcesTonemap);
    GA_CHECK(GetHdrDisplayMode(RenderVisualizationMode::IndirectLighting) == HdrDisplayMode::AcesTonemap);
    GA_CHECK(GetHdrDisplayMode(RenderVisualizationMode::Emissive) == HdrDisplayMode::AcesTonemap);
    GA_CHECK(GetHdrDisplayMode(RenderVisualizationMode::BaseColor) == HdrDisplayMode::SrgbEncodeOnly);
    GA_CHECK(GetHdrDisplayMode(RenderVisualizationMode::RTAO) == HdrDisplayMode::SrgbEncodeOnly);
    GA_CHECK(GetHdrDisplayMode(RenderVisualizationMode::CombinedAO) == HdrDisplayMode::SrgbEncodeOnly);
    GA_CHECK(GetHdrDisplayMode(RenderVisualizationMode::WorldNormal) == HdrDisplayMode::RawLinear);

    GA_CHECK(VisualizationUsesSky(RenderVisualizationMode::Lit));
    GA_CHECK(!VisualizationUsesSky(RenderVisualizationMode::BaseColor));
    GA_CHECK(VisualizationUsesBloom(RenderVisualizationMode::Lit));
    GA_CHECK(!VisualizationUsesBloom(RenderVisualizationMode::RTAO));

    SetRenderVisualizationCVar(RenderVisualizationMode::BaseColor);
    GA_CHECK(GetRenderVisualizationCVar() == RenderVisualizationMode::BaseColor);
    SetRenderVisualizationCVar(RenderVisualizationMode::Lit);
    GA_CHECK(GetRenderVisualizationCVar() == RenderVisualizationMode::Lit);

    RtaoSettings raw{};
    raw.radius = 999.0f;
    raw.bias = -1.0f;
    raw.intensity = 5.0f;
    raw.power = 0.01f;
    raw.samplesPerPixel = 100;
    raw.denoisePasses = 99;
    raw.depthSigma = -0.5f;
    raw.normalSigma = 9999.0f;
    const RtaoSettings clean = raw.Sanitized();
    GA_CHECK(Near(clean.radius, 8.0f, 1e-4f));
    GA_CHECK(Near(clean.bias, 0.0005f, 1e-5f));
    GA_CHECK(Near(clean.intensity, 2.0f, 1e-4f));
    GA_CHECK(Near(clean.power, 0.5f, 1e-4f));
    GA_CHECK(clean.samplesPerPixel == 16);
    GA_CHECK(clean.denoisePasses == 3);
    GA_CHECK(Near(clean.depthSigma, 0.001f, 1e-5f));
    GA_CHECK(Near(clean.normalSigma, 256.0f, 1e-3f));

    RtShadowSettings rawShadow{};
    rawShadow.lightAngularRadiusDeg = 42.0f;
    rawShadow.bias = -0.1f;
    rawShadow.maxDistance = 9999.0f;
    rawShadow.samplesPerPixel = 64;
    rawShadow.denoisePasses = -2;
    rawShadow.depthSigma = 2.0f;
    rawShadow.normalSigma = 0.0f;
    const RtShadowSettings cleanShadow = rawShadow.Sanitized();
    GA_CHECK(Near(cleanShadow.lightAngularRadiusDeg, 10.0f, 1e-4f));
    GA_CHECK(Near(cleanShadow.bias, 0.0005f, 1e-5f));
    GA_CHECK(Near(cleanShadow.maxDistance, 500.0f, 1e-3f));
    GA_CHECK(cleanShadow.samplesPerPixel == 16);
    GA_CHECK(cleanShadow.denoisePasses == 0);
    GA_CHECK(Near(cleanShadow.depthSigma, 0.5f, 1e-4f));
    GA_CHECK(Near(cleanShadow.normalSigma, 1.0f, 1e-4f));
}

void TestSurfaceFormatsAndKtx2()
{
    GA_CHECK(!Surface::IsCompressed(Surface::FMT_R16G16F));
    GA_CHECK(Surface::GetStride(Surface::FMT_R16G16F) == 4);
    GA_CHECK(Surface::GetNumElement(Surface::FMT_R16G16F) == 2);
    GA_CHECK(Surface::ComputeMipSize(Surface::FMT_R16G16F, 16, 8) == 16 * 8 * 4);

    GA_CHECK(Surface::IsCompressed(Surface::FMT_ASTC_4x4_SRGB));
    GA_CHECK(Surface::GetBlockExtent(Surface::FMT_ASTC_4x4_SRGB) == 4);
    GA_CHECK(Surface::GetBlockBytes(Surface::FMT_ASTC_4x4_SRGB) == 16);
    GA_CHECK(Surface::ComputeMipSize(Surface::FMT_ASTC_4x4_SRGB, 4, 4) == 16);
    GA_CHECK(Surface::ComputeMipSize(Surface::FMT_ASTC_4x4_SRGB, 2, 2) == 16);

    GA_CHECK(Surface::IsCompressed(Surface::FMT_ASTC_6x6_UNORM));
    GA_CHECK(Surface::GetBlockExtent(Surface::FMT_ASTC_6x6_UNORM) == 6);
    GA_CHECK(Surface::ComputeMipSize(Surface::FMT_ASTC_6x6_UNORM, 12, 12) == 64);

    GA_CHECK(Surface::IsCompressed(Surface::FMT_BC7_UNORM));
    GA_CHECK(Surface::GetBlockExtent(Surface::FMT_BC7_UNORM) == 4);
    GA_CHECK(Surface::GetBlockBytes(Surface::FMT_BC7_UNORM) == 16);
    GA_CHECK(Surface::ComputeMipSize(Surface::FMT_BC7_UNORM, 8, 8) == 64);

    // M0.1 desktop BC formats (BC1/BC4 = 8 B/block, BC5/BC7 = 16 B/block) + mip chain accounting.
    GA_CHECK(Surface::IsCompressed(Surface::FMT_BC1_UNORM));
    GA_CHECK(Surface::IsCompressed(Surface::FMT_BC1_SRGB));
    GA_CHECK(Surface::GetBlockExtent(Surface::FMT_BC1_SRGB) == 4);
    GA_CHECK(Surface::GetBlockBytes(Surface::FMT_BC1_SRGB) == 8);
    GA_CHECK(Surface::ComputeMipSize(Surface::FMT_BC1_SRGB, 8, 8) == 32);
    GA_CHECK(Surface::ComputeMipSize(Surface::FMT_BC1_SRGB, 5, 3) == 16); // 2x1 blocks * 8 B
    GA_CHECK(Surface::ComputeMipChainSize(Surface::FMT_BC1_SRGB, 8, 8, 4) == 32 + 8 + 8 + 8);

    GA_CHECK(Surface::IsCompressed(Surface::FMT_BC4_UNORM));
    GA_CHECK(Surface::GetBlockBytes(Surface::FMT_BC4_UNORM) == 8);
    GA_CHECK(Surface::ComputeMipSize(Surface::FMT_BC4_UNORM, 4, 4) == 8);

    GA_CHECK(Surface::IsCompressed(Surface::FMT_BC5_UNORM));
    GA_CHECK(Surface::GetBlockExtent(Surface::FMT_BC5_UNORM) == 4);
    GA_CHECK(Surface::GetBlockBytes(Surface::FMT_BC5_UNORM) == 16);
    GA_CHECK(Surface::ComputeMipSize(Surface::FMT_BC5_UNORM, 8, 8) == 64);
    GA_CHECK(Surface::ComputeMipChainSize(Surface::FMT_BC5_UNORM, 8, 8, 4) == 64 + 16 + 16 + 16);
    GA_CHECK(Surface::ComputeMipChainSize(Surface::FMT_R8G8B8A8, 4, 4, 3) == 64 + 16 + 4);
    GA_CHECK(Surface::ComputeMipChainSize(Surface::FMT_R8G8B8A8, 2, 2, 1, 6) == 96);

    auto makeKtx2 = [](uint32_t vkFmt, uint32_t w, uint32_t h, const std::vector<size_t>& mipSizes) {
        size_t tableEnd = 80 + mipSizes.size() * 24;
        size_t total = tableEnd;
        for (size_t s : mipSizes)
            total += s;
        std::vector<uint8_t> buf(total, 0);
        const uint8_t m[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
        std::memcpy(buf.data(), m, 12);
        auto wu32 = [&](size_t off, uint32_t v) { std::memcpy(buf.data() + off, &v, 4); };
        auto wu64 = [&](size_t off, uint64_t v) { std::memcpy(buf.data() + off, &v, 8); };
        wu32(12, vkFmt);
        wu32(20, w);
        wu32(24, h);
        wu32(36, 1);
        wu32(40, static_cast<uint32_t>(mipSizes.size()));
        size_t offset = tableEnd;
        for (size_t i = 0; i < mipSizes.size(); ++i)
        {
            wu64(80 + i * 24 + 0, offset);
            wu64(80 + i * 24 + 8, mipSizes[i]);
            wu64(80 + i * 24 + 16, mipSizes[i]);
            offset += mipSizes[i];
        }
        return buf;
    };

    // Synthesize a valid 2-mip uncompressed KTX2 ASTC 4x4 UNORM buffer (4x4 + 2x2).
    std::vector<uint8_t> ktx = makeKtx2(157, 4, 4, {16, 16});

    Ktx2ImageData parsed;
    std::string err;
    GA_CHECK(ParseKtx2Memory(ktx.data(), ktx.size(), parsed, err));
    GA_CHECK(parsed.width == 4 && parsed.height == 4 && parsed.mipLevels == 2);
    GA_CHECK(parsed.format == Surface::FMT_ASTC_4x4_UNORM);
    GA_CHECK(parsed.mips.size() == 2 && parsed.mips[0].size() == 16 && parsed.mips[1].size() == 16);

    ktx[0] = 0x00;
    GA_CHECK(!ParseKtx2Memory(ktx.data(), ktx.size(), parsed, err));

    // Verify BC1_SRGB (134), BC4_UNORM (139), BC5_UNORM (141), BC7_UNORM (145) KTX2 parsing.
    const auto ktxBc1 = makeKtx2(134, 8, 8, {32, 8, 8, 8});
    GA_CHECK(ParseKtx2Memory(ktxBc1.data(), ktxBc1.size(), parsed, err) &&
        parsed.format == Surface::FMT_BC1_SRGB && parsed.mipLevels == 4 &&
        parsed.mips[0].size() == 32 && parsed.mips[3].size() == 8);

    const auto ktxBc4 = makeKtx2(139, 4, 4, {8, 8});
    GA_CHECK(ParseKtx2Memory(ktxBc4.data(), ktxBc4.size(), parsed, err) &&
        parsed.format == Surface::FMT_BC4_UNORM && parsed.mipLevels == 2 && parsed.mips[0].size() == 8);

    const auto ktxBc5 = makeKtx2(141, 8, 8, {64, 16, 16, 16});
    GA_CHECK(ParseKtx2Memory(ktxBc5.data(), ktxBc5.size(), parsed, err) &&
        parsed.format == Surface::FMT_BC5_UNORM && parsed.mipLevels == 4 &&
        parsed.mips[0].size() == 64 && parsed.mips[1].size() == 16);

    const auto ktxBc7 = makeKtx2(145, 8, 8, {64, 16});
    GA_CHECK(ParseKtx2Memory(ktxBc7.data(), ktxBc7.size(), parsed, err) &&
        parsed.format == Surface::FMT_BC7_UNORM && parsed.mipLevels == 2);

    // Reject truncated mip payload.
    std::vector<uint8_t> ktxShort = ktxBc5;
    ktxShort.pop_back();
    GA_CHECK(!ParseKtx2Memory(ktxShort.data(), ktxShort.size(), parsed, err));

    // Reject unsupported supercompression scheme.
    std::vector<uint8_t> ktxSuper = ktxBc5;
    uint32_t zstd = 2;
    std::memcpy(ktxSuper.data() + 44, &zstd, 4);
    GA_CHECK(!ParseKtx2Memory(ktxSuper.data(), ktxSuper.size(), parsed, err));

    // GpuTextureCache baseline stats & null estimate safety.
    GpuTextureCache cache;
    const auto cacheStats = cache.Stats();
    GA_CHECK(cacheStats.cachedTextures == 0 && cacheStats.totalVramBytes == 0);
    GA_CHECK(GpuTextureCache::EstimateTextureBytes(nullptr) == 0);
}

void TestGltfStaticScene()
{
    const auto glbPath = std::filesystem::temp_directory_path() /
        ("aurora-static-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".glb");
    GltfStaticScene scene;
    std::string err;
    const bool loaded = Tests::WriteMultiMaterialGlb(glbPath, err) && LoadGltfStaticScene(glbPath, scene, err);
    std::error_code ec;
    std::filesystem::remove(glbPath, ec);
    GA_CHECK(loaded);
    if (!loaded)
    {
        std::fprintf(stderr, "Static GLB round trip failed: %s\n", err.c_str());
        return;
    }
    GA_CHECK(scene.subMeshes.size() == 8);
    GA_CHECK(!scene.vertices.empty() && !scene.indices.empty());
    GA_CHECK(scene.bounds.vMax.x > scene.bounds.vMin.x &&
        scene.bounds.vMax.y > scene.bounds.vMin.y &&
        scene.bounds.vMax.z > scene.bounds.vMin.z);
    const Vector3f ext = scene.bounds.vMax - scene.bounds.vMin;
    GA_CHECK(ext.x > 0.05f && ext.y > 0.05f && ext.z > 0.1f);
    size_t validNormals = 0;
    size_t validTangents = 0;
    for (const auto& v : scene.vertices)
    {
        const float nLen = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]);
        if (std::isfinite(nLen) && std::fabs(nLen - 1.0f) < 0.05f)
            ++validNormals;
        if (std::fabs(v.tangent[3]) > 0.5f)
            ++validTangents;
    }
    GA_CHECK(validNormals == scene.vertices.size());
    GA_CHECK(validTangents > scene.vertices.size() / 2);
}

void TestSkinSssAndBrdfLut()
{
    std::vector<Vector4f> brdf;
    StudioEnvironment::GenerateBrdfLutTable(32, brdf);
    GA_CHECK(brdf.size() == 32u * 32u);
    for (const auto& px : brdf)
    {
        GA_CHECK(std::isfinite(px.x) && std::isfinite(px.y) && std::isfinite(px.z) && std::isfinite(px.w));
        GA_CHECK(px.x >= 0.0f && px.x <= 1.0f && px.y >= 0.0f && px.y <= 1.0f && px.z >= 0.0f && px.z <= 1.0f);
        GA_CHECK(px.x + px.y <= 1.05f);
    }

    std::vector<Vector4f> sss;
    SkinSssLut::GenerateTable(32, sss);
    GA_CHECK(sss.size() == 32u * 32u);
    for (const auto& px : sss)
    {
        GA_CHECK(std::isfinite(px.x) && std::isfinite(px.y) && std::isfinite(px.z) && std::isfinite(px.w));
        GA_CHECK(px.x >= 0.0f && px.x <= 1.0f && px.y >= 0.0f && px.y <= 1.0f && px.z >= 0.0f && px.z <= 1.0f);
    }
    const Vector4f litBack = sss[24 * 32 + 0];
    const Vector4f litFront = sss[24 * 32 + 31];
    GA_CHECK(litFront.x > litBack.x && litFront.y > litBack.y && litFront.z > litBack.z);
    // At the terminator on high curvature, hemoglobin red scatters further than green and blue.
    const Vector4f term = sss[24 * 32 + 15];
    GA_CHECK(term.x > term.y && term.y >= term.z);
}

void TestLogRingBuffer()
{
    Log log;
    log.SetCurrentFrame(7);
    log.Info("info-one");
    log.Warning("warn-one");
    log.Error("err-one");

    const std::uint64_t latest = log.LatestSeq();
    GA_CHECK(latest == 3);

    bool truncated = false;
    const auto all = log.QueryLogs(0, LogSeverity::Info, 10, &truncated);
    GA_CHECK(!truncated && all.size() == 3);
    GA_CHECK(all[0].seq == 1 && all[0].frame == 7 && all[0].severity == LogSeverity::Info);
    GA_CHECK(all[1].seq == 2 && all[1].severity == LogSeverity::Warning);
    GA_CHECK(all[2].seq == 3 && all[2].severity == LogSeverity::Error);

    // LogSeverity ordering: Error(0) < Warning(1) < Info(2)
    const auto warningsAndErrors = log.QueryLogs(0, LogSeverity::Warning, 10, &truncated);
    GA_CHECK(!truncated && warningsAndErrors.size() == 2);
    GA_CHECK(warningsAndErrors[0].severity == LogSeverity::Warning);
    GA_CHECK(warningsAndErrors[1].severity == LogSeverity::Error);

    const auto onlyErrors = log.QueryLogs(0, LogSeverity::Error, 10, &truncated);
    GA_CHECK(!truncated && onlyErrors.size() == 1 && onlyErrors[0].message == "err-one");

    const auto incremental = log.QueryLogs(1, LogSeverity::Info, 1, &truncated);
    GA_CHECK(truncated && incremental.size() == 1 && incremental[0].seq == 2);

    // Ring buffer capacity overwrite check
    log.ClearHistory();
    for (std::size_t i = 0; i < Log::MaxHistoryEntries + 50; ++i)
        log.Info("ring-%zu", i);
    const auto capped = log.QueryLogs(0, LogSeverity::Info, Log::MaxHistoryEntries + 100, &truncated);
    GA_CHECK(!truncated && capped.size() == Log::MaxHistoryEntries);
    GA_CHECK(capped.front().message == "ring-50");
    GA_CHECK(capped.back().message == "ring-" + std::to_string(Log::MaxHistoryEntries + 49));

    // Concurrent writes safety check
    log.ClearHistory();
    std::vector<std::thread> writers;
    for (int t = 0; t < 4; ++t)
    {
        writers.emplace_back([&log, t]() {
            for (int i = 0; i < 64; ++i)
                log.Info("t%d-%d", t, i);
        });
    }
    for (auto& th : writers)
        th.join();
    const auto concurrent = log.QueryLogs(0, LogSeverity::Info, Log::MaxHistoryEntries);
    GA_CHECK(concurrent.size() == 256);
}

void TestSimulationControl()
{
    SimulationControl& sim = SimulationControl::Get();
    sim.Reset();
    GA_CHECK(!sim.IsPaused() && sim.FrameIndex() == 0 && Near(static_cast<float>(sim.TotalSimTime()), 0.0f));

    float dt = 0.0f;
    GA_CHECK(sim.TryAdvanceRealtimeFrame(0.02f, dt) && Near(dt, 0.02f));
    sim.RecordAdvancedFrame(dt);
    GA_CHECK(sim.FrameIndex() == 1 && Near(static_cast<float>(sim.TotalSimTime()), 0.02f));
    if (GLog)
        GA_CHECK(GLog->LatestSeq() >= 0);

    sim.SetFixedDt(0.01f);
    sim.SetTimeScale(2.0f);
    GA_CHECK(sim.TryAdvanceRealtimeFrame(0.5f, dt) && Near(dt, 0.02f));
    sim.RecordAdvancedFrame(dt);
    GA_CHECK(sim.FrameIndex() == 2 && Near(static_cast<float>(sim.TotalSimTime()), 0.04f));

    sim.Pause();
    GA_CHECK(sim.IsPaused());
    GA_CHECK(!sim.TryAdvanceRealtimeFrame(0.016f, dt) && dt == 0.0f);
    GA_CHECK(Near(sim.ComputeStepDt(0.0f), 0.01f));
    GA_CHECK(Near(sim.ComputeStepDt(0.025f), 0.025f));

    sim.SetRandomSeed(12345u);
    GA_CHECK(sim.RandomSeed() == 12345u);
    const auto snap = sim.Snapshot();
    GA_CHECK(snap.mode == SimulationMode::Paused && snap.frameIndex == 2 && snap.randomSeed == 12345u);

    sim.Resume();
    GA_CHECK(!sim.IsPaused());
    sim.Reset();
}

void TestAgentServerCore()
{
    using nlohmann::json;
    CVar<float> agentFloat{"test.agent.Scale", 1.5f, CVarFlags::Application, {0.5f, 4.0f}, "Scale factor"};

    AgentServer server;
    server.SetMode(AgentMode::ReadOnly);

    // 1. Capabilities summary vs full
    const auto capSum = server.DispatchEnvelope(json{{"command", "agent.capabilities"}, {"detail", "summary"}});
    GA_CHECK(capSum["ok"] == true && capSum["detail"] == "summary" && capSum["truncated"] == true);
    GA_CHECK(!capSum["omitted"].empty());
    GA_CHECK(!capSum["result"]["commands"][0].contains("params_schema"));

    const auto capFull = server.DispatchEnvelope(json{{"command", "agent.capabilities"}, {"detail", "full"}});
    GA_CHECK(capFull["ok"] == true && capFull["detail"] == "full" && capFull["truncated"] == false);
    GA_CHECK(capFull["result"]["commands"][0].contains("params_schema"));

    // 2. ReadOnly permission enforcement
    const auto deniedSet = server.DispatchEnvelope(json{
        {"command", "cvar.set"},
        {"params", json{{"name", "test.agent.Scale"}, {"value", 2.0f}}},
    });
    GA_CHECK(deniedSet["ok"] == false && deniedSet["error"]["code"] == "permission_denied");

    const auto statusOk = server.DispatchEnvelope(json{{"command", "agent.status"}});
    GA_CHECK(statusOk["ok"] == true && statusOk["result"]["mode"] == "readonly");

    // 3. Dev mode mutations, revision protection, and CVar describe/set
    server.SetMode(AgentMode::Dev);
    const std::uint64_t revBefore = server.Revision();

    const auto badValue = server.DispatchEnvelope(json{
        {"command", "cvar.set"},
        {"params", json{{"name", "test.agent.Scale"}, {"value", 99.0f}}},
    });
    GA_CHECK(badValue["ok"] == false && badValue["error"]["code"] == "invalid_value");

    const auto setOk = server.DispatchEnvelope(json{
        {"command", "cvar.set"},
        {"params", json{{"name", "test.agent.Scale"}, {"value", 2.5f}}},
    });
    GA_CHECK(setOk["ok"] == true && Near(setOk["result"]["value"].get<float>(), 2.5f));
    GA_CHECK(server.Revision() > revBefore);

    const auto stale = server.DispatchEnvelope(json{
        {"command", "agent.status"},
        {"expected_revision", revBefore},
    });
    GA_CHECK(stale["ok"] == false && stale["error"]["code"] == "stale_revision");
    GA_CHECK(!stale["error"]["hint"].get<std::string>().empty());

    const auto desc = server.DispatchEnvelope(json{
        {"command", "cvar.describe"},
        {"params", json{{"name", "test.agent.Scale"}}},
    });
    GA_CHECK(desc["ok"] == true && desc["result"]["type"] == "float" &&
             Near(desc["result"]["range"]["max"].get<float>(), 4.0f));

    // 4. Simulation step hook + Profiler snapshot/diff + Logs query
    SimulationControl::Get().Reset();
    int steppedCalls = 0;
    float lastDt = 0.0f;
    AgentHostHooks hooks;
    hooks.stepOneFrame = [&](float dt) {
        ++steppedCalls;
        lastDt = dt;
        SimulationControl::Get().RecordAdvancedFrame(dt);
        return true;
    };
    server.SetHostHooks(hooks);
    const auto stepResp = server.DispatchEnvelope(json{
        {"command", "sim.step"},
        {"params", json{{"frames", 4}, {"dt", 0.02}}},
    });
    GA_CHECK(stepResp["ok"] == true && steppedCalls == 4 && Near(lastDt, 0.02f));
    GA_CHECK(stepResp["result"]["simulation"]["frame_index"] == 4);
    GA_CHECK(!stepResp["result"].contains("frame_timings"));
    {
        auto& profiler = Profiler::Get();
        const bool enabled = profiler.IsEnabled(), paused = profiler.IsPaused();
        profiler.SetEnabled(false);
        const json request{{"command", "sim.step"}, {"params", {{"frames", 250}, {"timings", true}}}};
        const auto disabled = server.DispatchEnvelope(request);
        GA_CHECK(!disabled["ok"].get<bool>() && steppedCalls == 4);
        profiler.SetEnabled(true);
        profiler.SetPaused(false);
        auto timedHooks = hooks;
        timedHooks.stepOneFrame = [&](float dt) {
            profiler.BeginFrame();
            hooks.stepOneFrame(dt);
            profiler.EndFrame();
            return true;
        };
        server.SetHostHooks(timedHooks);
        const auto startCapture = [&](int frames) {
            return server.DispatchEnvelope({{"command", "profiler.capture.start"},
                {"params", {{"mode", "passes"}, {"frames", frames}, {"warmup", 1}}}});
        };
        GA_CHECK(!startCapture(257)["ok"].get<bool>());
        const auto capture = startCapture(2);
        GA_CHECK(capture["ok"] == true);
        GA_CHECK(!startCapture(1)["ok"].get<bool>());
        if (capture["ok"] == true)
        {
            const auto id = capture["result"]["capture_id"];
            for (unsigned i = 0; i != 3; ++i)
            {
                profiler.BeginFrame();
                GA_CHECK(FrameCapture::Passes());
                FrameCapture::Gpu("Downsample", 0.5, 5);
                FrameCapture::Gpu("Downsample", 0.25, 5);
                FrameCapture::Material("solid");
                FrameCapture::Material("solid");
                FrameCapture::Present("queued");
                if (i == 2)
                    for (int j = 0; j < 130; ++j) FrameCapture::Gpu("Extra", 0.0, 6);
                profiler.EndFrame();
            }
            const auto page = [&](int offset) {
                return server.DispatchEnvelope({{"command", "profiler.capture.read"}, {"detail","full"},
                    {"params", {{"capture_id",id},{"offset",offset},{"limit",1}}}});
            };
            const auto first = page(0);
            GA_CHECK(first["ok"] == true);
            if (first["ok"] == true)
            {
                const auto& result = first.at("result");
                GA_CHECK(result["count"] == 2 && result["running"] == false && result["next_offset"] == 1);
                GA_CHECK(result["gpu_dropped"] == 4 && result["gpu_valid"] == 0);
                const auto& row = result.at("frames").at(0);
                GA_CHECK(row["scene_gpu_ms"].is_null() && row["passes"].size() == 2);
                GA_CHECK(row["passes"].at(1)["name"] == "Downsample" && row["passes"].at(1)["ms"] == 0.25);
                GA_CHECK(row["material_bindings"]["solid"] == 2 && row["present"] == "queued");
                const auto next = page(1);
                GA_CHECK(next["result"]["next_offset"].is_null());
                GA_CHECK(next["result"]["frames"].at(0)["passes"].size() == 128);
            }
            GA_CHECK(!FrameCapture::Active());
            GA_CHECK(!page(-1)["ok"].get<bool>());
        }
        const auto timed = server.DispatchEnvelope(request);
        GA_CHECK(timed["ok"] == true && steppedCalls == 254);
        if (timed["ok"] == true)
        {
            const auto& samples = timed["result"]["frame_timings"];
            GA_CHECK(samples.size() == 250);
            GA_CHECK(samples.back()["frame_index"].get<std::uint64_t>() ==
                samples.front()["frame_index"].get<std::uint64_t>() + 249);
            GA_CHECK(samples.back()["frame_time_ms"] == profiler.LatestFrame()->frameTimeMs);
            GA_CHECK(samples.back()["gpu_stages"].is_array());
        }
        server.SetHostHooks(hooks);
        profiler.SetEnabled(enabled);
        profiler.SetPaused(paused);
    }

    if (GLog)
    {
        GLog->ClearHistory();
        GLog->Warning("agent-test-warning");
        const auto logsResp = server.DispatchEnvelope(json{
            {"command", "logs.query"},
            {"params", json{{"min_severity", "warning"}}},
        });
        GA_CHECK(logsResp["ok"] == true && logsResp["result"]["count"] >= 1);
    }

    const json baseProf{
        {"summary", json{{"fps", 60.0}, {"avg_frame_ms", 16.0}}},
        {"latest_frame", json{{"frame_time_ms", 16.0}, {"render_stats", json{{"draw_calls", 100}, {"triangles", 50000}}}}},
    };
    const json curProf{
        {"summary", json{{"fps", 50.0}, {"avg_frame_ms", 20.0}}},
        {"latest_frame", json{{"frame_time_ms", 20.0}, {"render_stats", json{{"draw_calls", 120}, {"triangles", 60000}}}}},
    };
    const auto diffResp = server.DispatchEnvelope(json{
        {"command", "profiler.diff"},
        {"params", json{{"baseline", baseProf}, {"current", curProf}}},
    });
    GA_CHECK(diffResp["ok"] == true && Near(diffResp["result"]["draw_calls"]["delta"].get<float>(), 20.0f));
    GA_CHECK(Near(diffResp["result"]["frame_time_ms"]["pct"].get<float>(), 25.0f));

    // 5. Custom command + alias + unregister
    server.RegisterCommand(
        AgentCommandSpec{"custom.ping", "app", "Ping test", json::object(), AgentPermission::ReadOnly, false},
        [](const json&, const AgentRequestContext&) {
            return AgentResponse::Ok(json{{"pong", true}});
        });
    server.RegisterAlias("ping", "custom.ping");
    const auto pingResp = server.DispatchEnvelope(json{{"command", "ping"}});
    GA_CHECK(pingResp["ok"] == true && pingResp["result"]["pong"] == true);
    GA_CHECK(server.UnregisterAlias("ping"));
    GA_CHECK(server.UnregisterCommand("custom.ping"));
    const auto unknownResp = server.DispatchEnvelope(json{{"command", "ping"}});
    GA_CHECK(unknownResp["ok"] == false && unknownResp["error"]["code"] == "unknown_command");

    SimulationControl::Get().Reset();
}

void TestAgentCommandSchemas()
{
    using nlohmann::json;
    AgentServer server;
    auto registerProbe = [&](AgentSchema schema) {
        server.RegisterCommand({"test.probe", "test", "Schema probe", std::move(schema)},
            [](const json&, const AgentRequestContext&) { return AgentResponse::Ok("pong"); });
    };
    auto capabilities = [&](const char* detail, const char* prefix = "test.probe", const char* category = "test") {
        return server.DispatchEnvelope({
            {"command", "agent.capabilities"}, {"detail", detail},
            {"params", {{"prefix", prefix}, {"category", category}}},
        });
    };

    static int builds;
    builds = 0;
    registerProbe(AgentSchema::Deferred([] { return json{{"version", ++builds}}; }));
    server.RegisterAlias("probe", "test.probe");
    GA_CHECK(server.DispatchEnvelope({{"command", "probe"}, {"detail", "full"}})["result"] == "pong");
    const auto summary = capabilities("summary");
    GA_CHECK(summary["truncated"] == true && summary["omitted"] == json::array({"params_schema"}));
    GA_CHECK(summary["result"]["count"] == 1 && !summary["result"]["commands"][0].contains("params_schema"));
    GA_CHECK(capabilities("full", "test.other")["result"]["count"] == 0);
    GA_CHECK(capabilities("full", "test.probe", "other")["result"]["count"] == 0);
    GA_CHECK(builds == 0);

    const auto full = capabilities("full");
    GA_CHECK(builds == 1 && full["result"]["commands"][0]["params_schema"]["version"] == 1);
    GA_CHECK(full["result"]["aliases"]["probe"] == "test.probe");
    GA_CHECK(capabilities("full") == full && builds == 1);

    // Replacing the command must replace its cached schema without invalidating its alias.
    json dynamicSchema{{"version", 2}};
    registerProbe(dynamicSchema);
    dynamicSchema["version"] = 3;
    GA_CHECK(server.DispatchEnvelope({{"command", "probe"}})["result"] == "pong");
    GA_CHECK(capabilities("full")["result"]["commands"][0]["params_schema"]["version"] == 2);
    registerProbe(R"(null)"_schema);
    const auto nullSchema = capabilities("full");
    const auto& command = nullSchema["result"]["commands"][0];
    GA_CHECK(command.contains("params_schema") && command["params_schema"].is_null());
    GA_CHECK(capabilities("full") == nullSchema);
    registerProbe(R"({})"_schema);
    GA_CHECK(capabilities("full")["result"]["commands"][0]["params_schema"] == json::object());
    GA_CHECK(builds == 1);
}

void TestInputInjectorAndReplay()
{
    EventDispatcher dispatcher;
    InputState state;
    state.Attach(&dispatcher);
    InputInjector injector;

    unsigned int codeW = 0, codeSpace = 0, codeTab = 0;
    GA_CHECK(ParseKeyCodeName("KeyW", codeW) && codeW == KeyEvent::KEYCODE_W);
    GA_CHECK(ParseKeyCodeName("space", codeSpace) && codeSpace == KeyEvent::KEYCODE_SPACE);
    GA_CHECK(ParseKeyCodeName("Tab", codeTab) && codeTab == KeyEvent::KEYCODE_TAB);

    // key_tap: frame 0 down (WasKeyPressed), frame 1 up (WasKeyReleased)
    injector.ScheduleKeyTap(codeSpace);
    injector.TickFrame(&dispatcher);
    GA_CHECK(state.IsKeyDown(codeSpace) && state.WasKeyPressed(codeSpace));
    state.BeginNextFrame();
    injector.TickFrame(&dispatcher);
    GA_CHECK(!state.IsKeyDown(codeSpace) && state.WasKeyReleased(codeSpace));
    state.BeginNextFrame();

    // key_hold(3): held on frames 0, 1, 2; released on frame 3
    injector.StartRecording(&dispatcher);
    injector.ScheduleKeyHold(codeW, 3);
    for (int f = 0; f < 3; ++f)
    {
        injector.TickFrame(&dispatcher);
        GA_CHECK(state.IsKeyDown(codeW));
        state.BeginNextFrame();
    }
    injector.TickFrame(&dispatcher);
    GA_CHECK(!state.IsKeyDown(codeW) && state.WasKeyReleased(codeW));
    const auto recorded = injector.StopRecording(&dispatcher);
    GA_CHECK(recorded.size() == 2);
    state.BeginNextFrame();

    // Replay recorded events
    injector.Replay(recorded);
    injector.TickFrame(&dispatcher);
    GA_CHECK(state.IsKeyDown(codeW) && state.WasKeyPressed(codeW));
    state.BeginNextFrame();
    injector.TickFrame(&dispatcher);
    injector.TickFrame(&dispatcher);
    state.BeginNextFrame();
    injector.TickFrame(&dispatcher);
    GA_CHECK(!state.IsKeyDown(codeW) && state.WasKeyReleased(codeW));
    state.BeginNextFrame();

    // Mouse drag: right button stays down during interpolated moves, releases after last move
    injector.ScheduleMouseDrag(1, 100, 200, 200, 200, 2);
    injector.TickFrame(&dispatcher);
    GA_CHECK(state.IsMouseButtonDown(InputState::MouseButton::Right));
    state.BeginNextFrame();
    injector.TickFrame(&dispatcher);
    GA_CHECK(state.IsMouseButtonDown(InputState::MouseButton::Right) && Near(state.MoveDeltaX(), 50.0f));
    state.BeginNextFrame();
    injector.TickFrame(&dispatcher);
    GA_CHECK(state.IsMouseButtonDown(InputState::MouseButton::Right) && Near(state.MoveDeltaX(), 50.0f));
    state.BeginNextFrame();
    injector.TickFrame(&dispatcher);
    GA_CHECK(!state.IsMouseButtonDown(InputState::MouseButton::Right));

    // Clear releases held keys automatically
    injector.ScheduleKeyHold(codeTab, 10);
    injector.TickFrame(&dispatcher);
    GA_CHECK(state.IsKeyDown(codeTab));
    injector.Clear(&dispatcher);
    GA_CHECK(!state.IsKeyDown(codeTab));

    state.Detach();
}

void TestTouchInputInjectorAndAgentCommands()
{
    struct RecordingTouchListener : public TouchEventListener
    {
        std::vector<TouchEvent> events;
        void OnTouchEvent(const TouchEvent& event) override { events.push_back(event); }
    };

    EventDispatcher dispatcher;
    RecordingTouchListener listener;
    dispatcher.AddTouchEventListener(&listener);
    InputInjector injector;

    // touch_tap + recording
    injector.StartRecording(&dispatcher);
    injector.ScheduleTouchTap(120, 240, 3);
    injector.TickFrame(&dispatcher);
    injector.TickFrame(&dispatcher);
    const auto tapRecorded = injector.StopRecording(&dispatcher);
    GA_CHECK(listener.events.size() == 2);
    GA_CHECK(listener.events[0].Type == TouchEvent::TouchDown && listener.events[0].PointerId == 3);
    GA_CHECK(listener.events[1].Type == TouchEvent::TouchUp && listener.events[1].PointerId == 3);
    GA_CHECK(tapRecorded.size() == 2 && tapRecorded[0].kind == "touch_down" && tapRecorded[0].pointerId == 3);
    GA_CHECK(tapRecorded[1].kind == "touch_up" && tapRecorded[1].pointerId == 3);

    // replay touch events
    listener.events.clear();
    injector.Replay(tapRecorded);
    injector.TickFrame(&dispatcher);
    injector.TickFrame(&dispatcher);
    GA_CHECK(listener.events.size() == 2 && listener.events[0].Type == TouchEvent::TouchDown &&
             listener.events[1].Type == TouchEvent::TouchUp);

    // touch_drag: down + 2 moves + up
    listener.events.clear();
    injector.ScheduleTouchDrag(100, 100, 200, 150, 2, 0);
    for (int f = 0; f < 4; ++f)
        injector.TickFrame(&dispatcher);
    GA_CHECK(listener.events.size() == 4);
    GA_CHECK(listener.events[0].Type == TouchEvent::TouchDown && Near(listener.events[0].xPos, 100.0f));
    GA_CHECK(listener.events[1].Type == TouchEvent::TouchMove && Near(listener.events[1].xPos, 150.0f));
    GA_CHECK(listener.events[2].Type == TouchEvent::TouchMove && Near(listener.events[2].xPos, 200.0f));
    GA_CHECK(listener.events[3].Type == TouchEvent::TouchUp && Near(listener.events[3].yPos, 150.0f));

    // touch_pinch: 2 fingers down + 2 moves each + 2 fingers up = 8 events
    listener.events.clear();
    injector.ScheduleTouchPinch(500, 300, 100, 200, 2);
    for (int f = 0; f < 4; ++f)
        injector.TickFrame(&dispatcher);
    GA_CHECK(listener.events.size() == 8);
    GA_CHECK(listener.events[0].Type == TouchEvent::TouchDown && listener.events[0].PointerId == 0 && Near(listener.events[0].xPos, 450.0f));
    GA_CHECK(listener.events[1].Type == TouchEvent::TouchDown && listener.events[1].PointerId == 1 && Near(listener.events[1].xPos, 550.0f));
    GA_CHECK(listener.events[6].Type == TouchEvent::TouchUp && Near(listener.events[6].xPos, 400.0f));
    GA_CHECK(listener.events[7].Type == TouchEvent::TouchUp && Near(listener.events[7].xPos, 600.0f));

    // Clear cancels active touches
    listener.events.clear();
    injector.ScheduleTouchDrag(10, 20, 50, 60, 5, 2);
    injector.TickFrame(&dispatcher);
    GA_CHECK(listener.events.size() == 1 && listener.events[0].Type == TouchEvent::TouchDown);
    injector.Clear(&dispatcher);
    GA_CHECK(listener.events.size() == 2 && listener.events[1].Type == TouchEvent::TouchCancel &&
             listener.events[1].PointerId == 2);

    // AgentServer touch commands + defaultOutputDir relative path resolution
    AgentServer server;
    server.SetMode(AgentMode::Dev);
    const std::filesystem::path tempOutDir = std::filesystem::temp_directory_path() / "aurora_agent_touch_test";
    std::filesystem::path savedPath;
    AgentHostHooks hooks;
    hooks.eventDispatcher = &dispatcher;
    hooks.inputInjector = &injector;
    hooks.defaultOutputDir = tempOutDir;
    hooks.queryViewportSize = []() { return std::pair<int, int>{1000, 500}; };
    hooks.captureFrame = [](FramePixels& out, bool, std::string&) {
        out.width = 2;
        out.height = 2;
        out.rgba.assign(16, 200);
        return true;
    };
    hooks.savePng = [&savedPath](FramePixels&, const std::filesystem::path& p, std::string&) {
        savedPath = p;
        return true;
    };
    server.SetHostHooks(hooks);

    const auto tapRes = server.DispatchEnvelope(nlohmann::json{
        {"command", "input.touch_tap"},
        {"params", {{"x", 0.5}, {"y", 0.4}, {"normalized", true}}},
    });
    GA_CHECK(tapRes.value("ok", false) && tapRes["result"]["x"] == 500 && tapRes["result"]["y"] == 200);

    const auto dragRes = server.DispatchEnvelope(nlohmann::json{
        {"command", "input.touch_drag"},
        {"params", {{"from", {0.1, 0.5}}, {"to", {0.9, 0.5}}, {"frames", 4}, {"normalized", true}}},
    });
    GA_CHECK(dragRes.value("ok", false) && dragRes["result"]["from"][0] == 100 && dragRes["result"]["to"][0] == 900);

    const auto pinchRes = server.DispatchEnvelope(nlohmann::json{
        {"command", "input.touch_pinch"},
        {"params", {{"center", {0.5, 0.5}}, {"start_distance", 0.2}, {"end_distance", 0.4}, {"frames", 6}, {"normalized", true}}},
    });
    GA_CHECK(pinchRes.value("ok", false) && pinchRes["result"]["start_distance"] == 100 && pinchRes["result"]["end_distance"] == 200);

    const auto shotRes = server.DispatchEnvelope(nlohmann::json{
        {"command", "capture.screenshot"},
        {"params", {{"output", "rel_shot.png"}}},
    });
    GA_CHECK(shotRes.value("ok", false));
    GA_CHECK(savedPath == std::filesystem::absolute(tempOutDir / "rel_shot.png"));

    // ReadOnly mode blocks touch commands
    server.SetMode(AgentMode::ReadOnly);
    const auto denied = server.DispatchEnvelope(nlohmann::json{
        {"command", "input.touch_tap"},
        {"params", {{"x", 10}, {"y", 20}}},
    });
    GA_CHECK(!denied.value("ok", true) && denied["error"]["code"] == "permission_denied");

    injector.Reset(&dispatcher);
    dispatcher.RemoveTouchEventListener(&listener);
    std::error_code ec;
    std::filesystem::remove_all(tempOutDir, ec);
}

void TestInspectHubAndWaitUntil()
{
    using nlohmann::json;
    InspectHub hub;
    int counter = 0;
    ScopedInspectNode node(hub, "demo", "Demo node", [&counter](AgentDetailLevel) {
        return json{
            {"count", counter},
            {"pos", json::array({1.0, 2.0, static_cast<double>(counter)})},
            {"nested", json{{"flag", counter >= 3}}},
        };
    });

    const auto list = hub.List();
    GA_CHECK(list.size() == 1 && list[0].path == "demo");

    json val;
    std::string err;
    GA_CHECK(hub.Query("demo.nested.flag", AgentDetailLevel::Summary, val, err) && val == false);
    GA_CHECK(hub.Query("demo/pos/1", AgentDetailLevel::Summary, val, err) && Near(val.get<float>(), 2.0f));
    GA_CHECK(!hub.Query("demo.missing", AgentDetailLevel::Summary, val, err));

    AgentServer server;
    server.SetMode(AgentMode::Dev);
    AgentHostHooks hooks;
    hooks.inspectHub = &hub;
    hooks.stepOneFrame = [&counter](float dt) {
        ++counter;
        SimulationControl::Get().RecordAdvancedFrame(dt);
        return true;
    };
    server.SetHostHooks(hooks);
    SimulationControl::Get().Reset();

    const auto waitHit = server.DispatchEnvelope(json{
        {"command", "sim.wait_until"},
        {"params", json{{"path", "demo.count"}, {"op", "gte"}, {"value", 3}, {"max_frames", 10}, {"dt", 0.016}}},
    });
    GA_CHECK(waitHit["ok"] == true && waitHit["result"]["matched"] == true &&
             waitHit["result"]["frames_waited"] == 3);

    const auto waitTimeout = server.DispatchEnvelope(json{
        {"command", "sim.wait_until"},
        {"params", json{{"path", "demo.count"}, {"op", "eq"}, {"value", 99}, {"max_frames", 2}, {"dt", 0.016}}},
    });
    GA_CHECK(waitTimeout["ok"] == true && waitTimeout["result"]["matched"] == false &&
             waitTimeout["result"]["frames_waited"] == 2);

    node.Reset();
    GA_CHECK(hub.List().empty());
    SimulationControl::Get().Reset();
}

void TestCheckpointRegistry()
{
    using nlohmann::json;
    CheckpointRegistry registry;
    int hp = 100;
    ScopedCheckpointProvider prov(registry, "player", CheckpointProvider{
        [&hp]() { return json{{"hp", hp}}; },
        [&hp](const json& data, std::string&) { hp = data.value("hp", hp); return true; },
    });
    // Dependency order must win even when the dependent key sorts first.
    int restoredHp = 0;
    ScopedCheckpointProvider dependent(registry, "character", CheckpointProvider{
        []() { return json::object(); },
        [&](const json&, std::string&) { restoredHp = hp; return true; },
        CheckpointProvider::Phase::Dependent,
    });

    AgentServer server;
    server.SetMode(AgentMode::Dev);
    AgentHostHooks hooks;
    hooks.checkpoints = &registry;
    server.SetHostHooks(hooks);

    const auto saved = server.DispatchEnvelope(json{
        {"command", "sim.checkpoint_save"},
        {"params", json{{"id", "cp1"}}},
    });
    GA_CHECK(saved["ok"] == true && saved["result"]["id"] == "cp1");
    hp = 42;

    const auto listed = server.DispatchEnvelope(json{{"command", "sim.checkpoint_list"}});
    GA_CHECK(listed["ok"] == true && listed["result"]["count"] == 1);

    const std::uint64_t revBefore = server.Revision();
    const auto restored = server.DispatchEnvelope(json{
        {"command", "sim.checkpoint_restore"},
        {"params", json{{"id", "cp1"}}},
    });
    GA_CHECK(restored["ok"] == true && hp == 100 && server.Revision() > revBefore);
    GA_CHECK(restoredHp == 100);

    const auto missing = server.DispatchEnvelope(json{
        {"command", "sim.checkpoint_restore"},
        {"params", json{{"id", "nope"}}},
    });
    GA_CHECK(missing["ok"] == false && missing["error"]["code"] == "checkpoint_not_found");
}

void TestRhiDebugModelAndPixelDecode()
{
    using nlohmann::json;
    // HalfToFloat sanity checks: 0.0, 1.0, -2.5
    GA_CHECK(Near(HalfToFloat(0x0000u), 0.0f));
    GA_CHECK(Near(HalfToFloat(0x3C00u), 1.0f));
    GA_CHECK(Near(HalfToFloat(0xC100u), -2.5f));

    // SampleRawTargetPixel for RGBA8, R32F, RGBA16F
    std::vector<std::uint8_t> rgba8{255, 128, 0, 255};
    std::array<float, 4> px{};
    GA_CHECK(SampleRawTargetPixel(rgba8, 1, 1, Surface::FMT_R8G8B8A8, 0, 0, px));
    GA_CHECK(Near(px[0], 1.0f) && Near(px[2], 0.0f));

    float depthVal = 0.75f;
    std::vector<std::uint8_t> r32(4);
    std::memcpy(r32.data(), &depthVal, 4);
    GA_CHECK(SampleRawTargetPixel(r32, 1, 1, Surface::FMT_R32F, 0, 0, px));
    GA_CHECK(Near(px[0], 0.75f));

    std::uint16_t hdr[4]{0x3C00u, 0x0000u, 0x3C00u, 0x3C00u};
    std::vector<std::uint8_t> rgba16f(8);
    std::memcpy(rgba16f.data(), hdr, 8);
    FramePixels converted;
    json stats;
    GA_CHECK(ConvertRawTargetToRgba8(rgba16f, 1, 1, Surface::FMT_A16B16G16R16F, converted, &stats));
    GA_CHECK(converted.rgba.size() == 4 && converted.rgba[0] > 100 && converted.rgba[1] == 0);
    GA_CHECK(stats["non_black_ratio"].get<double>() > 0.5);

    // RhiDebugTracker model recording & summary/full trimming
    RhiDebugTracker tracker;
    tracker.BeginFrameCapture(42, "vulkan");
    tracker.OnPushDebugGroup("FrameRoot");
    RenderPassDesc pass{};
    pass.debugName = "HdrOpaque";
    pass.useActiveColor = true;
    tracker.OnBeginRenderPass(pass, nullptr, nullptr, 1280, 720);
    RenderOperator op{};
    op.PrimType = RenderOperator::PT_TRIANGLELIST;
    op.IndexCount = 36;
    op.InstanceCount = 1;
    op.debugName = "CubeDraw";
    tracker.OnDraw(op);
    ComputeDispatchDesc disp{};
    disp.groupCountX = 8;
    disp.groupCountY = 8;
    disp.groupCountZ = 1;
    disp.debugName = "SkinningCompute";
    tracker.OnDispatchCompute(disp);
    // Do not call OnEndRenderPass with a real device in CPU unit test; finalize directly.
    tracker.OnPopDebugGroup();
    tracker.EndFrameCapture();

    bool truncated = false;
    std::vector<std::string> omitted;
    const json sumJson = tracker.FrameToJson(AgentDetailLevel::Summary, truncated, omitted);
    GA_CHECK(truncated && !omitted.empty() && sumJson["total_draws"] == 1 && sumJson["total_dispatches"] == 1);
    const json fullJson = tracker.FrameToJson(AgentDetailLevel::Full, truncated, omitted);
    GA_CHECK(fullJson["works"].size() == 2 && fullJson["passes"][0]["name"] == "HdrOpaque");

    json work0;
    GA_CHECK(tracker.WorkToJson(0, work0) && work0["debug_name"] == "CubeDraw");
}

void TestAssetValidationAndPatchRollback()
{
    using nlohmann::json;
    const json validPreset{
        {"schema_version", 1},
        {"name", "test-fixture"},
        {"camera", json{{"axis", "front"}, {"fov_deg", 60.0}}},
        {"lighting", json{{"direction", json::array({0.5, -0.7, 1.0})}, {"intensity", 2.5}, {"shadows", true}}},
        {"environment", json{{"exposure_ev", 0.0}, {"show_sky", true}, {"bloom", true}}},
        {"display", json{{"surface", "material"}, {"wireframe", "off"}}},
    };
    GA_CHECK(ValidateScenePresetJson(validPreset).valid);

    json invalidPreset = validPreset;
    invalidPreset["schema_version"] = 2;
    invalidPreset["environment"]["exposure_ev"] = 12.0;
    const auto invalidReport = ValidateScenePresetJson(invalidPreset);
    GA_CHECK(!invalidReport.valid && invalidReport.errors.size() >= 2);

    const auto tempDir = std::filesystem::temp_directory_path() /
        ("aurora-asset-patch-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(tempDir);
    const auto presetFile = tempDir / "fixture.json";
    const std::string originalText = validPreset.dump() + "\r\n";
    {
        std::ofstream f(presetFile, std::ios::binary);
        f << originalText;
    }

    auto readPreset = [&]() {
        std::ifstream f(presetFile, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    };
    AssetPatchJournal journal;
    json result;
    std::string error;
    // dry_run does not modify file
    GA_CHECK(journal.PatchJsonFile(presetFile, "scene_preset",
        {{"set", "environment.exposure_ev", 1.5}}, true, result, error));
    GA_CHECK(result["dry_run"] == true && result["token"].is_null());
    GA_CHECK(readPreset() == originalText);

    // invalid patch is rejected without writing
    GA_CHECK(!journal.PatchJsonFile(presetFile, "scene_preset",
        {{"set", "environment.exposure_ev", 99.0}}, false, result, error));
    GA_CHECK(readPreset() == originalText);

    const std::vector<AssetPatchOp> ops{{"set", "environment.exposure_ev", -1.25}};
#if defined(_WIN32)
    // MSVC streams share read/write but not delete. This blocks replacement
    // after the temporary file has closed, while an in-place write would succeed.
    {
        std::ifstream blockReplace(presetFile, std::ios::binary);
        GA_CHECK(blockReplace.is_open());
        json failed;
        error.clear();
        GA_CHECK(!journal.PatchJsonFile(presetFile, "scene_preset", ops, false, failed, error));
        GA_CHECK(!error.empty() && !failed.contains("token"));
        GA_CHECK(readPreset() == originalText);
    }
#endif

    GA_CHECK(journal.PatchJsonFile(presetFile, "scene_preset", ops, false, result, error));
    const std::string token = result["token"].get<std::string>();
    GA_CHECK(!token.empty());
    const auto patched = readPreset();
    GA_CHECK(json::parse(patched)["environment"]["exposure_ev"] == -1.25);
#if defined(_WIN32)
    {
        std::ifstream blockReplace(presetFile, std::ios::binary);
        GA_CHECK(blockReplace.is_open());
        error.clear();
        GA_CHECK(!journal.Rollback(token, result, error));
        GA_CHECK(!error.empty() && readPreset() == patched);
    }
#endif
    // Retry with the same token, restoring the original formatting and line ending.
    GA_CHECK(journal.Rollback(token, result, error));
    GA_CHECK(readPreset() == originalText);
    GA_CHECK(!journal.Rollback(token, result, error));
    GA_CHECK(std::filesystem::remove(presetFile));
    GA_CHECK(std::filesystem::is_empty(tempDir));
    std::filesystem::remove_all(tempDir);
}

void TestStartupProfiler()
{
    StartupProfiler& sp = StartupProfiler::Get();
    sp.ResetForTesting();
    GA_CHECK(!sp.IsActive());
    sp.BeginProcess("UnitTestApp");
    GA_CHECK(sp.IsActive());
    sp.SetMetadata("renderer", "vulkan");
    {
        GA_STARTUP_SCOPE("phase.outer", "test");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        {
            GA_STARTUP_SCOPE("phase.inner", "test");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        GA_STARTUP_MARK("mid_point");
        {
            GA_STARTUP_SCOPE("phase.inner", "test");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    sp.MarkFirstFrameComplete();
    GA_CHECK(!sp.IsActive());
    GA_CHECK(sp.IsCompleted());

    // After sealing, new scopes must not be recorded.
    {
        GA_STARTUP_SCOPE("phase.after_seal", "test");
    }

    const auto summaryDoc = sp.ToJson(false);
    GA_CHECK(summaryDoc["schema_version"] == 1);
    GA_CHECK(summaryDoc["app"] == "UnitTestApp");
    GA_CHECK(summaryDoc["completed"] == true);
    GA_CHECK(summaryDoc["metadata"]["renderer"] == "vulkan");
    GA_CHECK(summaryDoc["summary"]["pre_main_ms"].get<double>() >= 0.0);
    GA_CHECK(summaryDoc["summary"]["to_first_frame_ms"].get<double>() >= 0.0);
    GA_CHECK(summaryDoc["summary"]["total_since_process_create_ms"].get<double>() >= 0.0);
    GA_CHECK(!summaryDoc.contains("spans"));

    const auto fullDoc = sp.ToJson(true);
    GA_CHECK(fullDoc.contains("spans"));
    GA_CHECK(fullDoc["spans"].size() == 3);
    bool foundOuter = false;
    bool foundInnerAgg = false;
    bool foundAfterSeal = false;
    for (const auto& s : fullDoc["spans"])
    {
        const double dur = s["duration_ms"].get<double>();
        const double self = s["self_ms"].get<double>();
        GA_CHECK(dur >= 0.0 && self >= 0.0 && self <= dur + 1e-6);
        if (s["name"] == "phase.outer")
            foundOuter = (s["parent_id"] == -1 && s["depth"] == 0);
        if (s["name"] == "phase.after_seal")
            foundAfterSeal = true;
    }
    for (const auto& a : fullDoc["aggregated"])
    {
        if (a["name"] == "phase.inner")
            foundInnerAgg = (a["call_count"] == 2);
    }
    GA_CHECK(foundOuter && foundInnerAgg && !foundAfterSeal);

    const auto tempPath = std::filesystem::temp_directory_path() /
        ("aurora-startup-prof-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    std::string writeError;
    GA_CHECK(sp.WriteJsonFile(tempPath, writeError));
    {
        std::ifstream f(tempPath, std::ios::binary);
        const auto parsed = nlohmann::json::parse(f);
        GA_CHECK(parsed["app"] == "UnitTestApp");
        GA_CHECK(parsed["spans"].size() == 3);
    }
    std::error_code ec;
    std::filesystem::remove(tempPath, ec);

    AgentServer server;
    server.SetMode(AgentMode::ReadOnly);
    const auto resp = server.DispatchEnvelope(nlohmann::json{
        {"command", "profiler.startup"},
        {"params", nlohmann::json::object()},
        {"detail", "full"},
    });
    GA_CHECK(resp["ok"] == true);
    GA_CHECK(resp["result"]["completed"] == true);
    GA_CHECK(resp["result"]["spans"].size() == 3);

    sp.ResetForTesting();
}

void TestDeterministicRandom()
{
    // Bit-exact PCG32 golden reproducibility & advance parity
    DeterministicRng a(42ull, 54ull);
    DeterministicRng b(42ull, 54ull);
    std::vector<std::uint32_t> seqA;
    for (int i = 0; i < 64; ++i)
    {
        const auto va = a.NextUInt32();
        const auto vb = b.NextUInt32();
        GA_CHECK(va == vb);
        seqA.push_back(va);
    }

    // Standard PCG32 reference first output for (42, 54)
    GA_CHECK(seqA[0] == 0xa15c02b7u);
    GA_CHECK(seqA[1] == 0x7b47f409u);

    // Advance(k) must match stepping k times
    DeterministicRng jumped(42ull, 54ull);
    jumped.Advance(37ull);
    GA_CHECK(jumped.NextUInt32() == seqA[37]);
    GA_CHECK(jumped.NextUInt32() == seqA[38]);

    // Fork creates independent streams without mutating parent state
    DeterministicRng parent1(1337ull, 7ull);
    DeterministicRng parent2(1337ull, 7ull);
    DeterministicRng fPos = parent1.Fork("position");
    DeterministicRng fCol = parent1.Fork("color");
    GA_CHECK(parent1.NextUInt32() == parent2.NextUInt32());
    GA_CHECK(fPos.NextUInt32() != fCol.NextUInt32());

    // Distribution bounds & finite values
    DeterministicRng dist(987654321ull, 11ull);
    double normalSum = 0.0;
    for (int i = 0; i < 1000; ++i)
    {
        const float f = dist.NextFloat01();
        GA_CHECK(std::isfinite(f) && f >= 0.0f && f < 1.0f);
        const int r = dist.RangeInt(-5, 5);
        GA_CHECK(r >= -5 && r <= 5);
        const float n = dist.NextNormal(2.0f, 0.5f);
        GA_CHECK(std::isfinite(n));
        normalSum += n;
        const Vector2f disk = dist.NextInUnitDisk();
        GA_CHECK(disk.x * disk.x + disk.y * disk.y <= 1.0001f);
        const Vector3f sphere = dist.NextOnUnitSphere();
        GA_CHECK(std::fabs(sphere.Length() - 1.0f) < 1e-4f);
    }
    const double mean = normalSum / 1000.0;
    GA_CHECK(mean > 1.7 && mean < 2.3);
}

void TestInstanceComponentProcedural()
{
#if defined(_WIN32)
    // First foreground boulder of the packaged ridge scene. Android Clang
    // consumed XYZ, while existing Windows desktop assets used ZYX.
    const auto original = GetRenderProfile();
    for (auto profile : {RenderProfile::Desktop, RenderProfile::Mobile})
    {
        GA_CHECK(SetRenderProfile(profile));
        Scene ridge;
        auto& field = ridge.CreateNode("ForegroundBoulders").AddComponent<InstanceComponent>();
        field.mode_ = InstanceDistributionMode::ScatterBox;
        field.seed_ = 7001;
        field.boxExtents_ = Vector3f(16, 6, 2);
        field.count_ = 1;
        field.MarkDirty();
        field.EnsureGenerated(AABB(Vector3f(-.5f, -.5f, -.4f), Vector3f(.5f, .5f, .4f)));
        GA_CHECK(field.InstanceCount() == 1);
        const auto expected = profile == RenderProfile::Mobile
            ? Vector3f(-4.02386f, .63565f, .51071f) : Vector3f(4.08568f, .63565f, -.50298f);
        GA_CHECK((field.Instances().at(0).position - expected).LengthSQ() < 1e-8f);
    }
    GA_CHECK(SetRenderProfile(original));
#endif
    Scene scene;
    auto& node = scene.CreateNode("Grove");
    auto& model = node.AddComponent<ModelComponent>();
    model.source_ = ModelSource::Primitive;
    model.primitiveKind_ = PrimitiveKind::Box;
    model.primitiveSize_ = Vector3f(1.0f, 1.0f, 2.0f);
    const AABB protoBounds(Vector3f(-0.5f, -0.5f, -1.0f), Vector3f(0.5f, 0.5f, 1.0f));
    model.SetStats(protoBounds, 24, 12);

    auto& inst = node.AddComponent<InstanceComponent>();

    // 1. Grid mode (centered 3x2x1 = 6 instances)
    inst.mode_ = InstanceDistributionMode::Grid;
    inst.gridX_ = 3u;
    inst.gridY_ = 2u;
    inst.gridZ_ = 1u;
    inst.gridSpacing_ = Vector3f(2.0f, 4.0f, 1.0f);
    inst.centered_ = true;
    inst.pivotAlign_ = InstancePivotAlign::Bottom;
    inst.MarkDirty();
    inst.EnsureGenerated(protoBounds);
    GA_CHECK(inst.InstanceCount() == 6u);
    GA_CHECK(std::fabs(inst.Instances()[0].position.x - (-2.0f)) < 1e-4f);
    GA_CHECK(std::fabs(inst.Instances()[0].position.y - (-2.0f)) < 1e-4f);
    // Bottom pivot alignment lifts a [-1, 1] box by +1.0 so its base sits at z = 0
    GA_CHECK(std::fabs(inst.Instances()[0].position.z - 1.0f) < 1e-4f);
    GA_CHECK(std::fabs(node.LocalBounds().vMin.z - 0.0f) < 1e-4f);

    // 2. Substream independence: changing color variation must NOT perturb position/rotation/scale
    inst.mode_ = InstanceDistributionMode::ScatterDisk;
    inst.seed_ = 7777ull;
    inst.count_ = 120u;
    inst.innerRadius_ = 1.0f;
    inst.outerRadius_ = 8.0f;
    inst.minDistance_ = 0.65f;
    inst.clusterCount_ = 4u;
    inst.clusterRadius_ = 2.0f;
    inst.rotationMinDeg_ = Vector3f(-5.0f, -5.0f, 0.0f);
    inst.rotationMaxDeg_ = Vector3f(5.0f, 5.0f, 360.0f);
    inst.scaleMin_ = Vector3f(0.6f, 0.6f, 0.6f);
    inst.scaleMax_ = Vector3f(1.5f, 1.5f, 1.5f);
    inst.colorMode_ = InstanceColorMode::None;
    inst.MarkDirty();
    inst.EnsureGenerated(protoBounds);

    const auto baseline = inst.Instances();
    GA_CHECK(!baseline.empty());

    // Hard min_distance constraint check
    for (std::size_t i = 0; i < baseline.size(); ++i)
    {
        for (std::size_t j = i + 1; j < baseline.size(); ++j)
        {
            const float dx = baseline[i].position.x - baseline[j].position.x;
            const float dy = baseline[i].position.y - baseline[j].position.y;
            GA_CHECK(std::sqrt(dx * dx + dy * dy) >= inst.minDistance_ - 1e-4f);
        }
    }

    inst.colorMode_ = InstanceColorMode::HsvJitter;
    inst.colorTintA_ = Vector4f(0.4f, 0.75f, 0.35f, 1.0f);
    inst.hsvJitter_ = Vector3f(0.08f, 0.2f, 0.2f);
    inst.MarkDirty();
    inst.EnsureGenerated(protoBounds);
    GA_CHECK(inst.InstanceCount() == baseline.size());
    bool anyColorDiff = false;
    for (std::size_t i = 0; i < baseline.size(); ++i)
    {
        const auto& cur = inst.Instances()[i];
        GA_CHECK(std::fabs(cur.position.x - baseline[i].position.x) < 1e-6f);
        GA_CHECK(std::fabs(cur.position.y - baseline[i].position.y) < 1e-6f);
        GA_CHECK(std::fabs(cur.position.z - baseline[i].position.z) < 1e-6f);
        GA_CHECK(std::fabs(cur.scale.x - baseline[i].scale.x) < 1e-6f);
        if (std::fabs(cur.colorTint.x - baseline[i].colorTint.x) > 1e-3f)
            anyColorDiff = true;
    }
    GA_CHECK(anyColorDiff);

    // 3. Path mode
    inst.mode_ = InstanceDistributionMode::Path;
    inst.count_ = 5u;
    inst.pathPoints_ = {Vector3f(0, 0, 0), Vector3f(4, 0, 0), Vector3f(4, 4, 0)};
    inst.lateralSpread_ = 0.0f;
    inst.positionJitter_ = Vector3f::ZERO;
    inst.pivotAlign_ = InstancePivotAlign::None;
    inst.MarkDirty();
    inst.EnsureGenerated(protoBounds);
    GA_CHECK(inst.InstanceCount() == 5u);
    GA_CHECK(std::fabs(inst.Instances()[0].position.x - 0.0f) < 1e-4f);
    GA_CHECK(std::fabs(inst.Instances()[2].position.x - 4.0f) < 1e-4f);
    GA_CHECK(std::fabs(inst.Instances()[2].position.y - 0.0f) < 1e-4f);
    GA_CHECK(std::fabs(inst.Instances()[4].position.x - 4.0f) < 1e-4f);
    GA_CHECK(std::fabs(inst.Instances()[4].position.y - 4.0f) < 1e-4f);

    // 4. GpuInstanceData packing & cofactor normal math parity with row-vector convention
    InstanceRecord rec;
    rec.position = Vector3f(3.0f, -2.0f, 1.5f);
    Transform rotTr;
    rotTr.SetEulerDegrees(Vector3f(15.0f, -25.0f, 40.0f));
    rec.rotation = rotTr.GetRotation();
    rec.scale = Vector3f(2.0f, 0.5f, 3.0f);
    rec.colorTint = Vector4f(0.5f, 0.8f, 1.0f, 1.0f);

    const Matrix4f localMat = BuildInstanceLocalMatrix(rec);
    const GpuInstanceData gpu = PackGpuInstanceData(rec);
    const Vector3f testPos(1.25f, -0.75f, 2.5f);
    const Vector3f expectedPos = testPos * localMat;
    const Vector3f shaderPos(
        testPos.x * gpu.row0[0] + testPos.y * gpu.row0[1] + testPos.z * gpu.row0[2] + gpu.row0[3],
        testPos.x * gpu.row1[0] + testPos.y * gpu.row1[1] + testPos.z * gpu.row1[2] + gpu.row1[3],
        testPos.x * gpu.row2[0] + testPos.y * gpu.row2[1] + testPos.z * gpu.row2[2] + gpu.row2[3]);
    GA_CHECK((expectedPos - shaderPos).Length() < 1e-4f);

    // Cross-check shader cofactor normal transform against orthogonality with transformed tangents
    const Vector3f r0(gpu.row0[0], gpu.row1[0], gpu.row2[0]);
    const Vector3f r1(gpu.row0[1], gpu.row1[1], gpu.row2[1]);
    const Vector3f r2(gpu.row0[2], gpu.row1[2], gpu.row2[2]);
    const Vector3f c0 = Vector3f::Cross(r1, r2);
    const Vector3f c1 = Vector3f::Cross(r2, r0);
    const Vector3f c2 = Vector3f::Cross(r0, r1);
    Vector3f localN(0.3f, -0.6f, 0.74f);
    localN.Normalize();
    Vector3f localT = Vector3f::Cross(localN, Vector3f::UNIT_X);
    localT.Normalize();
    const Vector3f worldT = r0 * localT.x + r1 * localT.y + r2 * localT.z;
    Vector3f worldN = c0 * localN.x + c1 * localN.y + c2 * localN.z;
    worldN.Normalize();
    GA_CHECK(std::fabs(Vector3f::Dot(worldT, worldN)) < 1e-4f);

    // 5. Actions: bake_to_explicit, query_instances pagination, Scene serialize/deserialize roundtrip
    bool ok = false;
    std::string err;
    const auto baked = inst.InvokeAction("bake_to_explicit", nlohmann::json::object(), ok, err);
    GA_CHECK(ok && err.empty());
    GA_CHECK(inst.mode_ == InstanceDistributionMode::Explicit);
    GA_CHECK(inst.explicitInstances_.size() == 5u);

    const auto page = inst.InvokeAction("query_instances", nlohmann::json{{"offset", 1}, {"limit", 2}}, ok, err);
    GA_CHECK(ok && page["total"] == 5 && page["count"] == 2 && page["next_offset"] == 3);

    const nlohmann::json saved = scene.Serialize(AgentDetailLevel::Full);
    Scene restored;
    std::string loadErr;
    GA_CHECK(restored.Deserialize(saved, loadErr));
    const auto* restoredNode = restored.FindFirstByName("Grove");
    GA_CHECK(restoredNode != nullptr);
    const auto* restoredInst = restoredNode ? restoredNode->GetComponent<InstanceComponent>() : nullptr;
    GA_CHECK(restoredInst != nullptr && restoredInst->InstanceCount() == 5u);

    // 6. SceneRenderExtractor picks up enabled InstanceComponent and falls back when disabled
    const auto extracted1 = ExtractRenderScene(scene, 16.0f / 9.0f);
    GA_CHECK(extracted1.dynamicModels.size() == 1 && extracted1.dynamicModels[0].instances == &inst);
    inst.SetEnabled(false);
    const auto extracted2 = ExtractRenderScene(scene, 16.0f / 9.0f);
    GA_CHECK(extracted2.dynamicModels.size() == 1 && extracted2.dynamicModels[0].instances == nullptr);
}

void TestAuroraMeshAndAssetCatalog()
{
    // 1. Multi-LOD .mesh roundtrip (memory + file) with 2 material slots and separate vertex offsets
    auto makeVertex = [](float x, float y, float z, float u, float v) {
        GltfStaticVertex out{};
        out.position = {x, y, z};
        out.normal = {0.0f, 0.0f, 1.0f};
        out.tangent = {1.0f, 0.0f, 0.0f, 1.0f};
        out.uv0 = {u, v};
        return out;
    };

    AuroraMeshData mesh;
    mesh.materialSlotCount = 2u;
    // LOD0: 4 verts, 2 tris across 2 submeshes
    mesh.vertices.push_back(makeVertex(-1.0f, -1.0f, 0.0f, 0.0f, 0.0f));
    mesh.vertices.push_back(makeVertex( 1.0f, -1.0f, 0.0f, 1.0f, 0.0f));
    mesh.vertices.push_back(makeVertex( 1.0f,  1.0f, 0.5f, 1.0f, 1.0f));
    mesh.vertices.push_back(makeVertex(-1.0f,  1.0f, 0.5f, 0.0f, 1.0f));
    mesh.indices.insert(mesh.indices.end(), {0u, 1u, 2u, 0u, 2u, 3u});
    // LOD1: 3 verts, 1 tri (vertexOffset=4, indexOffset=6)
    mesh.vertices.push_back(makeVertex(-1.0f, -1.0f, 0.0f, 0.0f, 0.0f));
    mesh.vertices.push_back(makeVertex( 1.0f, -1.0f, 0.0f, 1.0f, 0.0f));
    mesh.vertices.push_back(makeVertex( 0.0f,  1.0f, 0.5f, 0.5f, 1.0f));
    mesh.indices.insert(mesh.indices.end(), {0u, 1u, 2u});
    // LOD2: 3 verts, 1 tri (vertexOffset=7, indexOffset=9)
    mesh.vertices.push_back(makeVertex(-0.8f, -0.8f, 0.0f, 0.0f, 0.0f));
    mesh.vertices.push_back(makeVertex( 0.8f, -0.8f, 0.0f, 1.0f, 0.0f));
    mesh.vertices.push_back(makeVertex( 0.0f,  0.8f, 0.4f, 0.5f, 1.0f));
    mesh.indices.insert(mesh.indices.end(), {0u, 1u, 2u});

    AuroraMeshSubMeshRecord s0{}; s0.firstIndex = 0; s0.indexCount = 3; s0.materialSlot = 0;
    AuroraMeshSubMeshRecord s1{}; s1.firstIndex = 3; s1.indexCount = 3; s1.materialSlot = 1;
    AuroraMeshSubMeshRecord s2{}; s2.firstIndex = 0; s2.indexCount = 3; s2.materialSlot = 0;
    AuroraMeshSubMeshRecord s3{}; s3.firstIndex = 0; s3.indexCount = 3; s3.materialSlot = 0;
    mesh.subMeshes = {s0, s1, s2, s3};
    mesh.lods = {
        AuroraMeshLodRecord{0u, 2u, 0u, 4u, 0u, 6u, 1.0f, 0.0f},
        AuroraMeshLodRecord{2u, 1u, 4u, 3u, 6u, 3u, 0.25f, 0.02f},
        AuroraMeshLodRecord{3u, 1u, 7u, 3u, 9u, 3u, 0.10f, 0.05f},
    };
    mesh.boundingSphere = ComputeAuroraMeshBoundingSphere(mesh.vertices);
    GA_CHECK(mesh.boundingSphere.w > 1.0f);

    std::vector<std::uint8_t> bytes;
    std::string err;
    GA_CHECK(WriteAuroraMeshMemory(mesh, bytes, err) && err.empty());
    AuroraMeshData parsed;
    GA_CHECK(ReadAuroraMeshMemory(bytes.data(), bytes.size(), parsed, err) && err.empty());
    GA_CHECK(parsed.lods.size() == 3u);
    GA_CHECK(parsed.subMeshes.size() == 4u);
    GA_CHECK(parsed.vertices.size() == 10u);
    GA_CHECK(parsed.indices.size() == 12u);
    GA_CHECK(parsed.lods[1].vertexOffset == 4u && parsed.lods[2].indexOffset == 9u);
    GA_CHECK(Near(parsed.lods[2].screenSizeThreshold, 0.10f));
    GA_CHECK(Near(parsed.boundingSphere.w, mesh.boundingSphere.w));

    // Malformed / truncated / out-of-range / overflow rejection
    {
        auto badMagic = bytes;
        badMagic[0] = 'X';
        AuroraMeshData dummy;
        GA_CHECK(!ReadAuroraMeshMemory(badMagic.data(), badMagic.size(), dummy, err));

        auto badVer = bytes;
        std::uint32_t ver99 = 99u;
        std::memcpy(badVer.data() + 8, &ver99, sizeof(ver99));
        GA_CHECK(!ReadAuroraMeshMemory(badVer.data(), badVer.size(), dummy, err));

        GA_CHECK(!ReadAuroraMeshMemory(bytes.data(), bytes.size() - 4, dummy, err));

        auto overflowVerts = bytes;
        std::uint32_t hugeVerts = 0xFFFFFFFFu;
        std::memcpy(overflowVerts.data() + 68, &hugeVerts, sizeof(hugeVerts));
        GA_CHECK(!ReadAuroraMeshMemory(overflowVerts.data(), overflowVerts.size(), dummy, err));

        auto badIdxMesh = mesh;
        badIdxMesh.indices[8] = 99u; // exceeds LOD1 vertexCount=3
        GA_CHECK(!ValidateAuroraMeshData(badIdxMesh, err));
    }

    // 2. LOD threshold selection
    const std::vector<float> thresholds{1.0f, 0.25f, 0.10f};
    GA_CHECK(SceneDynamicRenderer::SelectLodForThresholds(0.80f, -1, thresholds) == 0u);
    GA_CHECK(SceneDynamicRenderer::SelectLodForThresholds(0.25f, -1, thresholds) == 1u);
    GA_CHECK(SceneDynamicRenderer::SelectLodForThresholds(0.15f, -1, thresholds) == 1u);
    GA_CHECK(SceneDynamicRenderer::SelectLodForThresholds(0.10f, -1, thresholds) == 2u);
    GA_CHECK(SceneDynamicRenderer::SelectLodForThresholds(0.01f, -1, thresholds) == 2u);
    GA_CHECK(SceneDynamicRenderer::SelectLodForThresholds(0.95f, 2, thresholds) == 2u);
    GA_CHECK(SceneDynamicRenderer::SelectLodForThresholds(0.95f, 9, thresholds) == 2u);
    GA_CHECK(SceneDynamicRenderer::SelectLodForThresholds(0.01f, -1, {1.0f}) == 0u);

    // 3. AssetCatalog mount / resolve / summary / search / CIE Lab / palette / reload
    const auto tempRoot = std::filesystem::temp_directory_path() /
        ("aurora-catalog-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    std::filesystem::create_directories(tempRoot, ec);

    auto makeEntry = [&](const std::string& id, const std::string& cat, const std::string& sub,
        const std::string& biome, const std::vector<std::string>& tags, const std::string& scaleClass,
        std::array<float, 3> dims, std::uint32_t tris, std::array<float, 3> albedo, const std::string& shading = "standard_pbr") {
        AssetCatalogEntry e;
        e.id = id;
        e.displayName = id;
        e.category = cat;
        e.subcategory = sub;
        e.biomeTags = {biome};
        e.tags = tags;
        e.scaleClass = scaleClass;
        e.metrics.dimensionsM = dims;
        e.metrics.footprintRadiusM = dims[0] * 0.5f;
        e.metrics.averageAlbedoLinear = albedo;
        e.metrics.averageRoughness = 0.7f;
        e.meshFile = "model.mesh";
        e.lods = {{0u, tris, 1.0f}, {1u, tris / 4, 0.25f}};
        AssetMaterialSlot slot;
        slot.slot = "default";
        slot.shadingModel = shading;
        slot.albedoTex = "textures/albedo.ktx2";
        e.materials.push_back(slot);
        return e;
    };

    std::vector<AssetCatalogEntry> entries{
        makeEntry("surf_moss_01", "surface_material", "ground", "nordic_forest", {"moss", "wet"}, "surface", {2.0f, 2.0f, 0.05f}, 2, {0.14f, 0.18f, 0.11f}),
        makeEntry("surf_rock_01", "surface_material", "cliff", "nordic_forest", {"granite", "moss"}, "surface", {2.0f, 2.0f, 0.05f}, 2, {0.22f, 0.23f, 0.21f}),
        makeEntry("tree_spruce_01", "tree", "conifer", "nordic_forest", {"conifer", "tall"}, "hero_landmark", {4.5f, 4.5f, 12.0f}, 18000, {0.10f, 0.16f, 0.09f}, "foliage_sss"),
        makeEntry("shrub_fern_01", "shrub", "fern", "nordic_forest", {"fern", "understory"}, "micro_scatter", {0.8f, 0.8f, 0.6f}, 1200, {0.13f, 0.20f, 0.10f}, "foliage_sss"),
        makeEntry("rock_granite_large_01", "rock", "boulder", "nordic_forest", {"granite", "mossy"}, "hero_landmark", {3.2f, 2.6f, 2.1f}, 8500, {0.20f, 0.21f, 0.19f}),
        makeEntry("rock_sandstone_desert_01", "rock", "boulder", "arid_canyon", {"sandstone", "dry"}, "medium_prop", {1.5f, 1.2f, 0.9f}, 4200, {0.55f, 0.34f, 0.20f}),
    };

    for (auto& e : entries)
    {
        const auto dir = tempRoot / "assets" / e.id;
        e.assetDir = dir;
        GA_CHECK(WriteAuroraMeshFile(dir / "model.mesh", mesh, err));
        GA_CHECK(AssetCatalog::SaveAssetManifest(dir / "asset.json", e, err));
    }
    GA_CHECK(AssetCatalog::SaveCatalog(tempRoot / "catalog.json", entries, err));

    AssetCatalog catalog;
    GA_CHECK(catalog.MountLibrary(tempRoot, err) && err.empty());
    GA_CHECK(catalog.AssetCount() == 6u);

    AssetCatalogEntry resolved;
    GA_CHECK(catalog.Resolve("asset://rock_granite_large_01", resolved, err) && resolved.id == "rock_granite_large_01");
    GA_CHECK(catalog.Resolve("tree_spruce_01", resolved, err) && resolved.id == "tree_spruce_01");
    GA_CHECK(catalog.Resolve((tempRoot / "assets" / "shrub_fern_01" / "asset.json").u8string(), resolved, err) &&
        resolved.id == "shrub_fern_01");
    GA_CHECK(catalog.Resolve((tempRoot / "assets" / "surf_moss_01").u8string(), resolved, err) &&
        resolved.id == "surf_moss_01");

    const auto summaryAll = catalog.Summary();
    GA_CHECK(summaryAll["total_assets"] == 6);
    const auto summaryNordic = catalog.Summary("nordic_forest");
    GA_CHECK(summaryNordic["total_assets"] == 5);

    AssetSearchQuery q;
    q.biome = "nordic_forest";
    q.category = "rock";
    q.tags = {"mossy"};
    q.minSizeM = 2.0f;
    q.maxLod0Tris = 10000u;
    const auto sr = catalog.Search(q);
    GA_CHECK(sr.total == 1u && sr.items.size() == 1u && sr.items[0]->id == "rock_granite_large_01");

    AssetSearchQuery qFoliage;
    qFoliage.shadingModel = "foliage_sss";
    qFoliage.limit = 1u;
    qFoliage.offset = 1u;
    const auto srFoliage = catalog.Search(qFoliage);
    GA_CHECK(srFoliage.total == 2u && srFoliage.items.size() == 1u);

    // CIE Lab + DeltaE76 sanity
    const auto labWhite = AssetCatalog::LinearRgbToLab({1.0f, 1.0f, 1.0f});
    const auto labBlack = AssetCatalog::LinearRgbToLab({0.0f, 0.0f, 0.0f});
    GA_CHECK(Near(labWhite[0], 100.0f, 0.2f));
    GA_CHECK(Near(labBlack[0], 0.0f, 0.01f));
    GA_CHECK(Near(AssetCatalog::DeltaE76(labWhite, labWhite), 0.0f));
    GA_CHECK(AssetCatalog::DeltaE76(labWhite, labBlack) > 99.0f);

    AssetPaletteRequest palReq;
    palReq.biome = "nordic_forest";
    palReq.mood = "overcast";
    const auto palette = catalog.RecommendPalette(palReq);
    GA_CHECK(palette["terrain_surfaces"].size() == 2u);
    GA_CHECK(palette["hero_trees"].size() == 1u);
    GA_CHECK(palette["shrubs"].size() == 1u);
    GA_CHECK(palette["large_rocks"].size() == 1u);
    GA_CHECK(palette["large_rocks"][0].contains("palette_delta_e"));

    // Reload picks up newly added asset
    entries.push_back(makeEntry("rock_pebble_01", "rock", "debris", "nordic_forest", {"pebble"}, "micro_scatter",
        {0.25f, 0.20f, 0.15f}, 240, {0.19f, 0.20f, 0.18f}));
    entries.back().assetDir = tempRoot / "assets" / entries.back().id;
    GA_CHECK(AssetCatalog::SaveAssetManifest(entries.back().assetDir / "asset.json", entries.back(), err));
    GA_CHECK(AssetCatalog::SaveCatalog(tempRoot / "catalog.json", entries, err));
    AssetCatalogReloadStats reloadStats;
    GA_CHECK(catalog.Reload(reloadStats, err) && reloadStats.added == 1u && reloadStats.totalAssets == 7u);

    // Fallback scan when catalog.json is absent
    std::filesystem::remove(tempRoot / "catalog.json", ec);
    AssetCatalog fallbackCatalog;
    GA_CHECK(fallbackCatalog.MountLibrary(tempRoot, err) && fallbackCatalog.AssetCount() == 7u);

    // 4. AgentServer asset.* discovery commands & readonly permission check
    GA_CHECK(AssetCatalog::SaveCatalog(tempRoot / "catalog.json", entries, err));
    AssetCatalog::Global().Clear();
    GA_CHECK(AssetCatalog::Global().MountLibrary(tempRoot, err));

    AgentServer server;
    server.SetMode(AgentMode::Dev);
    auto dispatch = [&](const std::string& cmd, const nlohmann::json& params, const std::string& detail = "summary") {
        const nlohmann::json req = {{"id", "t"}, {"command", cmd}, {"params", params}, {"detail", detail}};
        return server.DispatchEnvelope(req);
    };

    const auto sumRes = dispatch("asset.summary", {{"biome", "nordic_forest"}});
    GA_CHECK(sumRes["ok"] == true && sumRes["result"]["total_assets"] == 6);
    GA_CHECK(sumRes["result"].contains("compressed_textures"));

    const auto searchPage1 = dispatch("asset.search", {{"biome", "nordic_forest"}, {"limit", 2}, {"offset", 0}});
    GA_CHECK(searchPage1["ok"] == true && searchPage1["result"]["total"] == 6 &&
        searchPage1["result"]["count"] == 2 && searchPage1["result"]["next_offset"] == 2 &&
        searchPage1["truncated"] == true);

    const auto inspectRes = dispatch("asset.inspect", {{"id", "asset://rock_granite_large_01"}});
    GA_CHECK(inspectRes["ok"] == true && inspectRes["result"]["asset"]["id"] == "rock_granite_large_01");

    const auto inspectBatch = dispatch("asset.inspect", {{"ids", nlohmann::json::array({"tree_spruce_01", "missing_id"})}});
    GA_CHECK(inspectBatch["ok"] == true && inspectBatch["result"]["assets"].size() == 1 &&
        inspectBatch["result"]["missing"].size() == 1);

    const auto palRes = dispatch("asset.recommend_palette", {{"biome", "nordic_forest"}, {"mood", "overcast"}});
    GA_CHECK(palRes["ok"] == true && palRes["result"]["terrain_surfaces"].size() == 2 &&
        palRes["result"]["hero_trees"].size() == 1);

    // Readonly mode must block asset.reload_catalog
    server.SetMode(AgentMode::ReadOnly);
    const auto denied = dispatch("asset.reload_catalog", nlohmann::json::object());
    GA_CHECK(denied["ok"] == false && denied["error"]["code"] == "permission_denied");

    // Dev mode hot-reloads newly added catalog asset
    server.SetMode(AgentMode::Dev);
    entries.push_back(makeEntry("rock_mossy_small_02", "rock", "debris", "nordic_forest", {"moss"}, "micro_scatter",
        {0.35f, 0.30f, 0.25f}, 360, {0.18f, 0.21f, 0.16f}));
    entries.back().assetDir = tempRoot / "assets" / entries.back().id;
    GA_CHECK(AssetCatalog::SaveAssetManifest(entries.back().assetDir / "asset.json", entries.back(), err));
    GA_CHECK(AssetCatalog::SaveCatalog(tempRoot / "catalog.json", entries, err));
    const auto reloadRes = dispatch("asset.reload_catalog", nlohmann::json::object());
    GA_CHECK(reloadRes["ok"] == true && reloadRes["result"]["added"] == 1 &&
        reloadRes["result"]["total_assets"] == 8);

    AssetCatalog::Global().Clear();
    std::filesystem::remove_all(tempRoot, ec);
}

void TestTextureSourceAndAsyncCompressor()
{
    // 1. Surface::FMT_R16_UNORM & Texture2DArray mip chain byte math
    GA_CHECK(Surface::GetStride(Surface::FMT_R16_UNORM) == 2u);
    GA_CHECK(Surface::GetNumElement(Surface::FMT_R16_UNORM) == 1u);
    GA_CHECK(!Surface::IsCompressed(Surface::FMT_R16_UNORM));
    GA_CHECK(Surface::GetBlockExtent(Surface::FMT_R16_UNORM) == 1u);
    GA_CHECK(Surface::GetBlockBytes(Surface::FMT_R16_UNORM) == 2u);
    GA_CHECK(Surface::ComputeMipSize(Surface::FMT_R16_UNORM, 512u, 512u) == 512u * 512u * 2u);
    const size_t bc7ArrayBytes = Surface::ComputeMipChainSize(Surface::FMT_BC7_UNORM, 64u, 64u, 7u, 4u);
    const size_t rgbaArrayBytes = Surface::ComputeMipChainSize(Surface::FMT_R8G8B8A8, 64u, 64u, 7u, 4u);
    GA_CHECK(bc7ArrayBytes > 0 && bc7ArrayBytes < rgbaArrayBytes / 3u);

    // 2. TextureSourceSpec JSON roundtrip & shorthand parsing
    {
        TextureSourceSpec s1;
        s1.kind = TextureSourceKind::File;
        s1.path = "textures/soil_normal.png";
        s1.flipNormalY = true;
        const auto j1 = SerializeTextureSourceSpec(s1);
        TextureSourceSpec p1;
        std::string err;
        GA_CHECK(ParseTextureSourceSpec(j1, p1, err) && err.empty());
        GA_CHECK(p1.kind == TextureSourceKind::File && p1.path == s1.path && p1.flipNormalY);

        TextureSourceSpec p2;
        GA_CHECK(ParseTextureSourceSpec(nlohmann::json("asset://surface_grass_01"), p2, err));
        GA_CHECK(p2.kind == TextureSourceKind::CatalogAsset && p2.assetId == "asset://surface_grass_01");

        TextureSourceSpec p3;
        GA_CHECK(ParseTextureSourceSpec(nlohmann::json("procedural"), p3, err));
        GA_CHECK(p3.kind == TextureSourceKind::Procedural);
    }

    // Helper: write minimal valid 16-bit grayscale PNG or 8-bit RGBA PNG for FileTextureSource testing
    auto crc32Bytes = [](const std::uint8_t* data, size_t len) -> std::uint32_t {
        return static_cast<std::uint32_t>(crc32(crc32(0L, Z_NULL, 0), data, static_cast<uInt>(len)));
    };
    auto appendBE32 = [](std::vector<std::uint8_t>& out, std::uint32_t v) {
        out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
        out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
        out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
        out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    };
    auto writePngFile = [&](const std::filesystem::path& path, uint32 w, uint32 h, uint8_t bitDepth,
        uint8_t colorType, const std::vector<std::uint8_t>& rawScanlines) {
        uLongf compBound = compressBound(static_cast<uLong>(rawScanlines.size()));
        std::vector<std::uint8_t> comp(compBound);
        GA_CHECK(compress2(comp.data(), &compBound, rawScanlines.data(),
            static_cast<uLong>(rawScanlines.size()), Z_BEST_SPEED) == Z_OK);
        comp.resize(compBound);

        std::vector<std::uint8_t> png = {137, 80, 78, 71, 13, 10, 26, 10};
        auto addChunk = [&](const char type[4], const std::vector<std::uint8_t>& body) {
            appendBE32(png, static_cast<std::uint32_t>(body.size()));
            const size_t typePos = png.size();
            png.insert(png.end(), type, type + 4);
            png.insert(png.end(), body.begin(), body.end());
            const std::uint32_t c = crc32Bytes(png.data() + typePos, 4 + body.size());
            appendBE32(png, c);
        };

        std::vector<std::uint8_t> ihdr;
        appendBE32(ihdr, w);
        appendBE32(ihdr, h);
        ihdr.push_back(bitDepth);
        ihdr.push_back(colorType);
        ihdr.push_back(0);
        ihdr.push_back(0);
        ihdr.push_back(0);
        addChunk("IHDR", ihdr);
        addChunk("IDAT", comp);
        addChunk("IEND", {});

        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        GA_CHECK(static_cast<bool>(out));
        out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    };

    // Helper: write minimal uncompressed-supercompression KTX2 file from TextureMipPayload
    auto writeKtx2File = [&](const std::filesystem::path& path, const TextureMipPayload& payload, std::uint32_t vkFormat) {
        std::vector<std::uint8_t> out(80u + payload.mipLevels * 24u, 0u);
        static constexpr std::uint8_t kId[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
        std::memcpy(out.data(), kId, 12u);
        auto writeU32 = [&](size_t off, std::uint32_t v) { std::memcpy(out.data() + off, &v, 4u); };
        auto writeU64 = [&](size_t off, std::uint64_t v) { std::memcpy(out.data() + off, &v, 8u); };
        writeU32(12, vkFormat);
        writeU32(16, 1u);
        writeU32(20, payload.width);
        writeU32(24, payload.height);
        writeU32(28, 0u);
        writeU32(32, 0u);
        writeU32(36, 1u);
        writeU32(40, payload.mipLevels);
        writeU32(44, 0u);

        // Append mip bytes from smallest to largest (KTX2 convention)
        std::vector<std::uint64_t> offsets(payload.mipLevels, 0u);
        for (int mip = static_cast<int>(payload.mipLevels) - 1; mip >= 0; --mip)
        {
            while ((out.size() & 15u) != 0u)
                out.push_back(0u);
            offsets[static_cast<size_t>(mip)] = static_cast<std::uint64_t>(out.size());
            const auto& m = payload.mips[static_cast<size_t>(mip)];
            out.insert(out.end(), m.begin(), m.end());
        }
        for (uint32 mip = 0; mip < payload.mipLevels; ++mip)
        {
            const size_t idxOff = 80u + static_cast<size_t>(mip) * 24u;
            const std::uint64_t sz = static_cast<std::uint64_t>(payload.mips[mip].size());
            writeU64(idxOff + 0, offsets[mip]);
            writeU64(idxOff + 8, sz);
            writeU64(idxOff + 16, sz);
        }
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        GA_CHECK(static_cast<bool>(f));
        f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    };

    const auto tempRoot = std::filesystem::temp_directory_path() /
        ("aurora-texsrc-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    std::filesystem::create_directories(tempRoot, ec);

    // 3. External 16-bit PNG & raw .r16 heightmaps preserve full 16-bit precision
    {
        const uint32 hw = 8u, hh = 8u;
        std::vector<std::uint8_t> scanlines;
        scanlines.reserve(hh * (1u + hw * 2u));
        std::vector<std::uint16_t> expected(hw * hh);
        for (uint32 y = 0; y < hh; ++y)
        {
            scanlines.push_back(0u); // filter None
            for (uint32 x = 0; x < hw; ++x)
            {
                const std::uint16_t val = static_cast<std::uint16_t>(0x1234u + y * 513u + x * 77u);
                expected[y * hw + x] = val;
                scanlines.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFF));
                scanlines.push_back(static_cast<std::uint8_t>(val & 0xFF));
            }
        }
        const auto png16Path = tempRoot / "height16.png";
        writePngFile(png16Path, hw, hh, 16u, 0u, scanlines);

        FileTextureSource src16(png16Path);
        TextureTargetSpec t16;
        t16.width = hw;
        t16.height = hh;
        t16.targetFormat = Surface::FMT_R16_UNORM;
        t16.generateMips = false;
        TextureMipPayload out16;
        std::atomic<bool> cancel{false};
        std::string err;
        GA_CHECK(src16.ProducePayload(out16, t16, cancel, err) && err.empty());
        GA_CHECK(out16.format == Surface::FMT_R16_UNORM && out16.width == hw && out16.height == hh);
        const auto* got = reinterpret_cast<const std::uint16_t*>(out16.mips[0].data());
        for (size_t i = 0; i < expected.size(); ++i)
            GA_CHECK(got[i] == expected[i]);

        // Raw .r16 file with bilinear resize to 16x16
        const auto r16Path = tempRoot / "height.r16";
        {
            std::ofstream f(r16Path, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(expected.data()), static_cast<std::streamsize>(expected.size() * 2u));
        }
        FileTextureSource srcRaw(r16Path);
        t16.width = 16u;
        t16.height = 16u;
        TextureMipPayload outRaw;
        GA_CHECK(srcRaw.ProducePayload(outRaw, t16, cancel, err) && err.empty());
        GA_CHECK(outRaw.width == 16u && outRaw.height == 16u && outRaw.format == Surface::FMT_R16_UNORM);
        const auto* gotRaw = reinterpret_cast<const std::uint16_t*>(outRaw.mips[0].data());
        GA_CHECK(gotRaw[0] == expected[0] && gotRaw[16u * 16u - 1u] == expected.back());
    }

    // 4. External 8-bit PNG splat & normal handling (weight sum == 255 across all mips; flipNormalY)
    const auto splatPngPath = tempRoot / "splat.png";
    {
        const uint32 sw = 16u, sh = 16u;
        std::vector<std::uint8_t> scanlines;
        for (uint32 y = 0; y < sh; ++y)
        {
            scanlines.push_back(0u);
            for (uint32 x = 0; x < sw; ++x)
            {
                scanlines.push_back(static_cast<std::uint8_t>(200 - x * 10));
                scanlines.push_back(static_cast<std::uint8_t>(30 + y * 5));
                scanlines.push_back(static_cast<std::uint8_t>(10 + x * 4));
                scanlines.push_back(static_cast<std::uint8_t>(25));
            }
        }
        writePngFile(splatPngPath, sw, sh, 8u, 6u, scanlines);

        FileTextureSource splatSrc(splatPngPath);
        TextureTargetSpec splatTarget;
        splatTarget.width = 16u;
        splatTarget.height = 16u;
        splatTarget.targetFormat = Surface::FMT_BC7_UNORM;
        splatTarget.isSplatWeights = true;
        splatTarget.generateMips = true;
        TextureMipPayload splatPayload;
        std::atomic<bool> cancel{false};
        std::string err;
        GA_CHECK(splatSrc.ProducePayload(splatPayload, splatTarget, cancel, err) && err.empty());
        GA_CHECK(splatPayload.mipLevels == 5u);
        for (uint32 mip = 0; mip < splatPayload.mipLevels; ++mip)
        {
            const auto& m = splatPayload.mips[mip];
            for (size_t i = 0; i < m.size(); i += 4u)
            {
                const int sum = m[i] + m[i + 1] + m[i + 2] + m[i + 3];
                GA_CHECK(sum == 255);
            }
        }
    }

    // 5. Multi-threaded AsyncBlockCompressor matches single-threaded sync compression bit-for-bit
    //    across BC1_SRGB, BC4_UNORM, BC5_UNORM, BC7_UNORM, BC7_SRGB (with 128x128 exercising multi-band parallelism)
    auto makeProceduralPattern = [](const TextureSourceSpec&, const TextureTargetSpec& target,
        TextureMipPayload& out, std::atomic<bool>& cancelled, std::string&) -> bool {
        if (cancelled.load(std::memory_order_relaxed))
            return false;
        const uint32 w = target.width > 0 ? target.width : 128u;
        const uint32 h = target.height > 0 ? target.height : 128u;
        std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
        for (uint32 y = 0; y < h; ++y)
        {
            for (uint32 x = 0; x < w; ++x)
            {
                const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
                rgba[idx + 0] = static_cast<uint8_t>((x * 2 + y) & 0xFF);
                rgba[idx + 1] = static_cast<uint8_t>((y * 3 + (x ^ y)) & 0xFF);
                rgba[idx + 2] = static_cast<uint8_t>(((x * 5 + y * 7) >> 1) & 0xFF);
                rgba[idx + 3] = static_cast<uint8_t>(255u - ((x + y) & 0x7F));
            }
        }
        out.width = w;
        out.height = h;
        out.format = target.isSrgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
        if (target.generateMips)
        {
            BuildRgba8MipChain(std::move(rgba), w, h, target.isSrgb, target.isNormalMap, target.isSplatWeights, out.mips);
            out.mipLevels = static_cast<uint32>(out.mips.size());
        }
        else
        {
            out.mipLevels = 1u;
            out.mips = {std::move(rgba)};
        }
        return true;
    };

    AsyncBlockCompressor pool1(1, 32);
    AsyncBlockCompressor pool4(4, 32);
    const std::array<Surface::Format, 5> testFormats = {
        Surface::FMT_BC1_SRGB,
        Surface::FMT_BC4_UNORM,
        Surface::FMT_BC5_UNORM,
        Surface::FMT_BC7_UNORM,
        Surface::FMT_BC7_SRGB,
    };

    TextureMipPayload sampleBc7ForKtx2;
    for (Surface::Format fmt : testFormats)
    {
        TextureSourceSpec spec;
        spec.kind = TextureSourceKind::Procedural;
        spec.proceduralRecipe = "pattern_128_" + std::to_string(static_cast<int>(fmt));
        auto src = CreateTextureSourceFromSpec(spec, makeProceduralPattern, false);

        TextureTargetSpec target;
        target.width = 128u;
        target.height = 128u;
        target.targetFormat = fmt;
        target.generateMips = true;
        target.isSrgb = (fmt == Surface::FMT_BC1_SRGB || fmt == Surface::FMT_BC7_SRGB);
        target.isNormalMap = (fmt == Surface::FMT_BC5_UNORM);

        // Reference sync compression
        TextureMipPayload raw;
        TextureMipPayload syncRef;
        std::atomic<bool> cancel{false};
        std::string err;
        GA_CHECK(src->ProducePayload(raw, target, cancel, err));
        GA_CHECK(AsyncBlockCompressor::CompressPayloadSync(raw, fmt, syncRef, &cancel, err));

        // 1-worker and 4-worker async compression must match reference bit-for-bit
        auto t1 = pool1.SubmitTexture(src, target, 1u, nullptr);
        auto t4 = pool4.SubmitTexture(src, target, 1u, nullptr);
        pool1.Wait(t1);
        pool4.Wait(t4);
        GA_CHECK(t1->status.load() == AsyncTaskStatus::Ready);
        GA_CHECK(t4->status.load() == AsyncTaskStatus::Ready);
        GA_CHECK(t1->payload.mipLevels == syncRef.mipLevels);
        GA_CHECK(t4->payload.mipLevels == syncRef.mipLevels);
        for (uint32 mip = 0; mip < syncRef.mipLevels; ++mip)
        {
            GA_CHECK(t1->payload.mips[mip] == syncRef.mips[mip]);
            GA_CHECK(t4->payload.mips[mip] == syncRef.mips[mip]);
        }
        if (fmt == Surface::FMT_BC7_SRGB)
            sampleBc7ForKtx2 = syncRef;
    }

    // Verify LRU cache hit on repeated submission
    {
        const auto statsBefore = pool4.Stats();
        TextureSourceSpec spec;
        spec.kind = TextureSourceKind::Procedural;
        spec.proceduralRecipe = "pattern_128_" + std::to_string(static_cast<int>(Surface::FMT_BC4_UNORM));
        auto src = CreateTextureSourceFromSpec(spec, makeProceduralPattern, false);
        TextureTargetSpec target;
        target.width = 128u;
        target.height = 128u;
        target.targetFormat = Surface::FMT_BC4_UNORM;
        target.generateMips = true;
        auto cachedTask = pool4.SubmitTexture(src, target, 2u, nullptr);
        pool4.Wait(cachedTask);
        GA_CHECK(cachedTask->status.load() == AsyncTaskStatus::Ready);
        GA_CHECK(pool4.Stats().cacheHits == statsBefore.cacheHits + 1u);
    }

    // 6. Pre-compressed KTX2 zero-recompression mip slicing (128x128 BC7_SRGB -> 64x64 BC7_SRGB)
    const auto ktx2Path = tempRoot / "albedo_128.ktx2";
    writeKtx2File(ktx2Path, sampleBc7ForKtx2, 146u /* VK_FORMAT_BC7_SRGB_BLOCK */);
    {
        FileTextureSource ktxSrc(ktx2Path);
        TextureTargetSpec sliceTarget;
        sliceTarget.width = 64u;
        sliceTarget.height = 64u;
        sliceTarget.targetFormat = Surface::FMT_BC7_SRGB;
        sliceTarget.generateMips = true;
        sliceTarget.isSrgb = true;
        TextureMipPayload sliced;
        std::atomic<bool> cancel{false};
        std::string err;
        GA_CHECK(ktxSrc.ProducePayload(sliced, sliceTarget, cancel, err) && err.empty());
        GA_CHECK(sliced.width == 64u && sliced.height == 64u && sliced.format == Surface::FMT_BC7_SRGB);
        GA_CHECK(sliced.mipLevels == 7u);
        GA_CHECK(sliced.mips[0] == sampleBc7ForKtx2.mips[1]); // exact zero-recompression slice from mip 1
    }

    // 7. Heterogeneous ManagedTextureArray (File KTX2 + File PNG + Procedural + Constant) on 1-thread & 4-thread pools
    {
        TextureSourceSpec procSpec;
        procSpec.kind = TextureSourceKind::Procedural;
        procSpec.proceduralRecipe = "hetero_slice_proc";
        std::vector<std::shared_ptr<ITextureSource>> slices = {
            std::make_shared<FileTextureSource>(ktx2Path),
            std::make_shared<FileTextureSource>(splatPngPath),
            CreateTextureSourceFromSpec(procSpec, makeProceduralPattern, false),
            std::make_shared<ConstantTextureSource>(std::array<float, 4>{0.25f, 0.55f, 0.20f, 1.0f}),
        };
        TextureTargetSpec arrTarget;
        arrTarget.width = 64u;
        arrTarget.height = 64u;
        arrTarget.targetFormat = Surface::FMT_BC7_SRGB;
        arrTarget.generateMips = true;
        arrTarget.isSrgb = true;

        // Also exercises 1-worker cooperative wait (must never deadlock on nested slice jobs!)
        ManagedTextureArray arrSingle;
        arrSingle.Request(slices, arrTarget, &pool1);
        std::string err;
        GA_CHECK(arrSingle.WaitReady(err) && err.empty());
        GA_CHECK(arrSingle.State() == ManagedTextureState::Ready);
        GA_CHECK(arrSingle.LayerCount() == 4u);
        GA_CHECK(arrSingle.EstimatedVramBytes() > 0 &&
            arrSingle.EstimatedVramBytes() * 10u <= arrSingle.UncompressedEquivalentBytes() * 3u);

        ManagedTextureArray arrMulti;
        arrMulti.Request(slices, arrTarget, &pool4);
        GA_CHECK(arrMulti.WaitReady(err) && err.empty());
        GA_CHECK(arrMulti.EstimatedVramBytes() == arrSingle.EstimatedVramBytes());
    }

    // 8. Cancellation safety on rapid re-requests
    {
        ManagedTexture tex;
        tex.SetRetainCpuPayload(true);
        TextureTargetSpec target;
        target.width = 128u;
        target.height = 128u;
        target.targetFormat = Surface::FMT_BC7_UNORM;
        target.generateMips = true;
        for (int iter = 0; iter < 6; ++iter)
        {
            TextureSourceSpec spec;
            spec.kind = TextureSourceKind::Procedural;
            spec.proceduralRecipe = "cancel_stress_" + std::to_string(iter);
            tex.Request(CreateTextureSourceFromSpec(spec, makeProceduralPattern, false), target, &pool4);
        }
        std::string err;
        GA_CHECK(tex.WaitReady(err) && err.empty());
        GA_CHECK(tex.State() == ManagedTextureState::Ready);
        GA_CHECK(tex.RetainedCpuPayload() != nullptr && tex.RetainedCpuPayload()->format == Surface::FMT_BC7_UNORM);
    }

    // Do not Wait first: accepted arrays and their bands must drain during shutdown.
    for (auto* pool : {&pool1, &pool4})
    {
        TextureTargetSpec target;
        target.width = target.height = 128;
        target.generateMips = false;
        target.targetFormat = Surface::FMT_BC7_UNORM;
        const auto src = std::make_shared<ConstantTextureSource>();
        const auto queued = pool->SubmitTextureArray({src, src}, target, 1, nullptr);
        pool->Shutdown();
        GA_CHECK(queued->status.load() == AsyncTaskStatus::Ready);
        GA_CHECK(pool->SubmitTexture(src, target, 2, nullptr)->status.load() == AsyncTaskStatus::Cancelled);
        GA_CHECK(pool->SubmitTextureArray({src}, target, 3, nullptr)->status.load() == AsyncTaskStatus::Cancelled);
    }
    std::filesystem::remove_all(tempRoot, ec);
}

void TestTerrainGeneratorAndQuadtree()
{
    using nlohmann::json;

    // 1. Visualization mode enum roundtrip for M1.2 terrain views
    {
        RenderVisualizationMode mode{};
        GA_CHECK(ParseRenderVisualizationMode("slope", mode) && mode == RenderVisualizationMode::WalkableSlope);
        GA_CHECK(ParseRenderVisualizationMode("terrain-lod", mode) && mode == RenderVisualizationMode::TerrainLod);
        GA_CHECK(std::string(RenderVisualizationModeName(RenderVisualizationMode::WalkableSlope)) == "slope");
        GA_CHECK(std::string(RenderVisualizationModeName(RenderVisualizationMode::TerrainLod)) == "terrain-lod");
    }

    // 2. TerrainComponent reflection, Serialize/Deserialize roundtrip & ParseTerrainRecipe
    Scene scene;
    SceneNode& terrNode = scene.CreateNode("TestTerrain");
    terrNode.SetLocalPosition(Vector3f(10.0f, -20.0f, 2.0f));
    auto& tc = terrNode.AddComponent<TerrainComponent>();
    tc.worldSizeXY_ = Vector2f(128.0f, 128.0f);
    tc.minHeight_ = -10.0f;
    tc.maxHeight_ = 70.0f;
    tc.heightmapResolution_ = 128u;
    tc.splatmapResolution_ = 128u;
    tc.layerTextureResolution_ = 128u;
    tc.patchGridSize_ = 16u;
    tc.seed_ = 7777ull;
    tc.preset_ = "nordic_hills";
    tc.heightOps_ = json::array({
        json{{"op", "fbm"}, {"amplitude", 24.0}, {"frequency", 0.012}, {"octaves", 4}},
        json{{"op", "flatten_disk"}, {"center_xy", json::array({10.0, -20.0})}, {"radius", 10.0}, {"falloff", 8.0}, {"target_height", 5.0}},
    });
    tc.splatOps_ = json::array({
        json{{"op", "paint_disk"}, {"layer", 2}, {"center_xy", json::array({10.0, -20.0})}, {"radius", 8.0}, {"falloff", 4.0}, {"strength", 1.0}},
    });
    tc.MarkTerrainDirty();

    const json serialized = tc.Serialize(AgentDetailLevel::Full);
    TerrainComponent restored;
    std::string err;
    GA_CHECK(restored.Deserialize(serialized, err) && err.empty());
    GA_CHECK(restored.preset_ == "nordic_hills" && restored.seed_ == 7777ull);
    GA_CHECK(restored.heightmapResolution_ == 128u && restored.splatmapResolution_ == 128u);
    GA_CHECK(std::fabs(restored.worldSizeXY_.x - 128.0f) < 1e-4f);
    GA_CHECK(restored.heightOps_.is_array() && restored.heightOps_.size() == 2u);
    GA_CHECK(restored.splatOps_.is_array() && restored.splatOps_.size() == 1u);

    const AABB localB = terrNode.LocalBounds();
    GA_CHECK(std::fabs(localB.vMin.x - (-64.0f)) < 1e-3f && std::fabs(localB.vMax.x - 64.0f) < 1e-3f);
    GA_CHECK(std::fabs(localB.vMin.z - (-10.0f)) < 1e-3f && std::fabs(localB.vMax.z - 70.0f) < 1e-3f);

    TerrainRecipe recipe;
    GA_CHECK(ParseTerrainRecipe(tc, terrNode.WorldPosition(), recipe, err) && err.empty());
    GA_CHECK(recipe.heightOps.size() == 2u && recipe.splatOps.size() == 1u);

    // 3. Deterministic procedural heightfield generation, flatten_disk accuracy & UNORM16 exactness
    TerrainCpuField fieldA, fieldB;
    GA_CHECK(GenerateTerrainHeightField(recipe, nullptr, fieldA, nullptr, err) && err.empty());
    GA_CHECK(GenerateTerrainHeightField(recipe, nullptr, fieldB, nullptr, err) && err.empty());
    GA_CHECK(fieldA.IsValid() && fieldA.heightUnorm16 == fieldB.heightUnorm16);
    const float span = recipe.maxHeight - recipe.minHeight;
    for (size_t i = 0; i < fieldA.heightUnorm16.size(); ++i)
    {
        const float expectedZ = fieldA.worldOriginZ + recipe.minHeight +
            (static_cast<float>(fieldA.heightUnorm16[i]) / 65535.0f) * span;
        GA_CHECK(std::fabs(fieldA.heightMeters[i] - expectedZ) < 1e-5f);
    }
    // World center (10, -20) has flatten_disk(target_height=5.0) + worldOriginZ(2.0) -> world Z == 7.0
    const TerrainSampleResult centerSample = fieldA.SampleAll(10.0f, -20.0f);
    GA_CHECK(centerSample.inside);
    GA_CHECK(std::fabs(centerSample.height - 7.0f) < 0.08f);
    GA_CHECK(centerSample.slopeDeg < 2.5f && centerSample.normal.z > 0.99f);

    // 4. External 16-bit base heightmap + procedural stamp_hill overlay
    {
        TerrainRecipe extRecipe = recipe;
        extRecipe.worldOriginXY = Vector2f::ZERO;
        extRecipe.worldOriginZ = 0.0f;
        extRecipe.worldSizeXY = Vector2f(64.0f, 64.0f);
        extRecipe.minHeight = 0.0f;
        extRecipe.maxHeight = 40.0f;
        extRecipe.heightmapResolution = 64u;
        extRecipe.heightOps.clear();
        TerrainHeightOp hill;
        hill.op = "stamp_hill";
        hill.centerXY = Vector2f(0.0f, 0.0f);
        hill.radius = 12.0f;
        hill.deltaHeight = 15.0f;
        extRecipe.heightOps.push_back(hill);

        TextureMipPayload basePayload;
        basePayload.width = 64u;
        basePayload.height = 64u;
        basePayload.format = Surface::FMT_R16_UNORM;
        basePayload.mipLevels = 1u;
        std::vector<uint16_t> ramp(64u * 64u, 0u);
        for (uint32 y = 0; y < 64u; ++y)
            for (uint32 x = 0; x < 64u; ++x)
                ramp[y * 64u + x] = static_cast<uint16_t>((x * 32767u) / 63u); // linear 0..20m along X
        std::vector<uint8_t> rawBytes(ramp.size() * 2u);
        std::memcpy(rawBytes.data(), ramp.data(), rawBytes.size());
        basePayload.mips = {std::move(rawBytes)};

        TerrainCpuField extField;
        GA_CHECK(GenerateTerrainHeightField(extRecipe, &basePayload, extField, nullptr, err) && err.empty());
        const float hLeft = extField.SampleHeight(-28.0f, 0.0f);
        const float hRight = extField.SampleHeight(28.0f, 0.0f);
        const float hCenter = extField.SampleHeight(0.0f, 0.0f);
        GA_CHECK(hRight > hLeft + 12.0f);      // external ramp preserved
        GA_CHECK(hCenter > 22.0f);             // base (~10m) + stamp_hill (+15m)
    }

    // 5. 4-layer splatmap generation: weight conservation (sum==255), steep cliff -> layer 3, paint_disk -> layer 2
    {
        std::vector<uint8_t> splat;
        GA_CHECK(GenerateTerrainSplatRgba8(recipe, fieldA, nullptr, splat, nullptr, err) && err.empty());
        GA_CHECK(splat.size() == static_cast<size_t>(recipe.splatmapResolution) * recipe.splatmapResolution * 4u);
        for (size_t i = 0; i < splat.size(); i += 4u)
        {
            const int sum = splat[i + 0] + splat[i + 1] + splat[i + 2] + splat[i + 3];
            GA_CHECK(sum == 255);
        }
        fieldA.splatResolution = recipe.splatmapResolution;
        fieldA.splatRgba8 = splat;
        const auto paintedW = fieldA.SampleSplatWeights(10.0f, -20.0f);
        GA_CHECK(paintedW[2] > 0.75f);

        // Synthetic steep cliff check (> 55 deg slope must select cliff rock layer 3)
        TerrainCpuField cliffField;
        cliffField.resolution = 64u;
        cliffField.worldOriginXY = Vector2f::ZERO;
        cliffField.worldOriginZ = 0.0f;
        cliffField.worldSizeXY = Vector2f(64.0f, 64.0f);
        cliffField.minHeight = 0.0f;
        cliffField.maxHeight = 60.0f;
        cliffField.heightUnorm16.resize(64u * 64u);
        cliffField.heightMeters.resize(64u * 64u);
        for (uint32 y = 0; y < 64u; ++y)
        {
            for (uint32 x = 0; x < 64u; ++x)
            {
                // Sharp ramp between x=24..36 (~5m per 1m cell -> >78 deg slope)
                const float t = std::clamp((static_cast<float>(x) - 24.0f) / 12.0f, 0.0f, 1.0f);
                const float h = t * 55.0f;
                const uint16_t u = static_cast<uint16_t>(std::lround((h / 60.0f) * 65535.0f));
                cliffField.heightUnorm16[y * 64u + x] = u;
                cliffField.heightMeters[y * 64u + x] = (static_cast<float>(u) / 65535.0f) * 60.0f;
            }
        }
        TerrainRecipe cliffRecipe;
        cliffRecipe.splatmapResolution = 64u;
        cliffRecipe.worldSizeXY = Vector2f(64.0f, 64.0f);
        TerrainComponent defaultComp;
        GA_CHECK(ParseTerrainRecipe(defaultComp, Vector3f::ZERO, cliffRecipe, err));
        cliffRecipe.splatmapResolution = 64u;
        cliffRecipe.splatOps.clear();
        std::vector<uint8_t> cliffSplat;
        GA_CHECK(GenerateTerrainSplatRgba8(cliffRecipe, cliffField, nullptr, cliffSplat, nullptr, err));
        const size_t cliffIdx = (32u * 64u + 30u) * 4u;
        GA_CHECK(cliffSplat[cliffIdx + 3] > 160u); // Layer 3 (rock) dominates steep cliff
    }

    // 6. TerrainQuadtree frustum culling + adjacent leaf LOD delta <= 1 invariant
    {
        TerrainComponent qtComp;
        qtComp.worldSizeXY_ = Vector2f(256.0f, 256.0f);
        qtComp.heightmapResolution_ = 256u;
        qtComp.patchGridSize_ = 16u;
        qtComp.preset_ = "alpine_ridge";
        TerrainRecipe qtRecipe;
        GA_CHECK(ParseTerrainRecipe(qtComp, Vector3f::ZERO, qtRecipe, err));
        TerrainCpuField qtField;
        GA_CHECK(GenerateTerrainHeightField(qtRecipe, nullptr, qtField, nullptr, err));

        TerrainQuadtree qt;
        qt.Build(qtField, 16u);
        GA_CHECK(qt.IsBuilt() && qt.LeafGridDim() == 16u && qt.MaxLodLevel() == 4u);

        const auto makeViewProj = [](const Vector3f& eye, const Vector3f& target) {
            Matrix4f view, proj;
            MatrixLookAtRH(view, eye, target, Vector3f::UNIT_Z);
            MatrixPerspectiveFovRH(proj, Mathf::PI / 3.0f, 16.0f / 9.0f, 0.5f, 1200.0f);
            return view * proj;
        };

        // Looking completely away from terrain must cull all patches
        {
            const Vector3f awayEye(0.0f, -260.0f, 40.0f);
            const Matrix4f awayVP = makeViewProj(awayEye, Vector3f(0.0f, -400.0f, 40.0f));
            std::vector<GpuTerrainPatchInstance> culled;
            qt.SelectPatches(awayVP, awayEye, 2.0f, 0.65f, 0u, culled);
            GA_CHECK(culled.empty());
        }

        // Multiple viewpoints: verify non-empty selection and strict adjacent LOD delta <= 1
        const std::array<std::pair<Vector3f, Vector3f>, 3> views{{
            {Vector3f(0.0f, -110.0f, 35.0f), Vector3f(0.0f, 20.0f, 12.0f)},
            {Vector3f(-115.0f, -115.0f, 18.0f), Vector3f(40.0f, 40.0f, 10.0f)},
            {Vector3f(5.0f, -5.0f, 140.0f), Vector3f(0.0f, 0.0f, 0.0f)},
        }};
        for (const auto& [eye, target] : views)
        {
            const Matrix4f vp = makeViewProj(eye, target);
            std::vector<GpuTerrainPatchInstance> patches;
            std::vector<uint32> hist;
            qt.SelectPatches(vp, eye, 1.5f, 0.65f, 0u, patches, &hist);
            GA_CHECK(!patches.empty());

            // Check every pair of edge-sharing patches has |lodA - lodB| <= 1
            for (size_t i = 0; i < patches.size(); ++i)
            {
                const float ax0 = patches[i].originAndSize[0];
                const float ay0 = patches[i].originAndSize[1];
                const float as = patches[i].originAndSize[2];
                const float ax1 = ax0 + as;
                const float ay1 = ay0 + as;
                const int lodA = static_cast<int>(std::lround(patches[i].originAndSize[3]));
                for (size_t j = i + 1; j < patches.size(); ++j)
                {
                    const float bx0 = patches[j].originAndSize[0];
                    const float by0 = patches[j].originAndSize[1];
                    const float bs = patches[j].originAndSize[2];
                    const float bx1 = bx0 + bs;
                    const float by1 = by0 + bs;
                    const float eps = 1e-3f;
                    const bool shareVerticalEdge =
                        (std::fabs(ax1 - bx0) < eps || std::fabs(bx1 - ax0) < eps) &&
                        ((std::min)(ay1, by1) - (std::max)(ay0, by0) > eps);
                    const bool shareHorizontalEdge =
                        (std::fabs(ay1 - by0) < eps || std::fabs(by1 - ay0) < eps) &&
                        ((std::min)(ax1, bx1) - (std::max)(ax0, bx0) > eps);
                    if (shareVerticalEdge || shareHorizontalEdge)
                    {
                        const int lodB = static_cast<int>(std::lround(patches[j].originAndSize[3]));
                        GA_CHECK(std::abs(lodA - lodB) <= 1);
                    }
                }
            }
        }

        // Shadow frustum selection check
        Matrix4f lightView, lightProj;
        MatrixLookAtRH(lightView, Vector3f(120.0f, -120.0f, 180.0f), Vector3f::ZERO, Vector3f::UNIT_Z);
        MatrixOrthoRH(lightProj, 160.0f, 160.0f, 1.0f, 500.0f);
        std::vector<GpuTerrainPatchInstance> shadowPatches;
        qt.SelectShadowPatches(lightView * lightProj, 1u, shadowPatches);
        GA_CHECK(!shadowPatches.empty());
        for (const auto& sp : shadowPatches)
            GA_CHECK(sp.originAndSize[3] >= 1.0f - 1e-4f);

        // A rectangular terrain must cover its footprint exactly once in both passes.
        qtField.worldSizeXY = Vector2f(128.0f, 64.0f);
        qt.Build(qtField, 16u);
        const Vector3f eye(0.0f, 0.0f, 160.0f);
        MatrixLookAtRH(lightView, eye, Vector3f::ZERO, Vector3f::UNIT_Y);
        MatrixOrthoRH(lightProj, 160.0f, 160.0f, 1.0f, 500.0f);
        std::vector<GpuTerrainPatchInstance> visible;
        qt.SelectPatches(lightView * lightProj, eye, 2.0f, 0.65f, 0u, visible);
        qt.SelectShadowPatches(lightView * lightProj, 1u, shadowPatches);
        for (const auto* selection : {&visible, &shadowPatches})
        {
            float area = 0.0f;
            for (const auto& patch : *selection)
            {
                const float dx = patch.originAndSize[2], dy = patch.morphParams[2];
                GA_CHECK(dx == 2.0f * dy);
                GA_CHECK(patch.originAndSize[0] + dx <= 64.0f);
                GA_CHECK(patch.originAndSize[1] + dy <= 32.0f);
                area += dx * dy;
            }
            GA_CHECK(area == 128.0f * 64.0f);
        }
    }
}

void TestJoltPhysicsAndCollision()
{
    using nlohmann::json;

    EnsureAuroraPhysicsInitialized();
    GA_CHECK(IsAuroraPhysicsInitialized());

    // 1. Right-handed coordinate mapping (Aurora Z-up <-> Jolt Y-up) roundtrip & rotation parity
    {
        const JPH::Vec3 jx = ToJoltVec3(Vector3f::UNIT_X);
        const JPH::Vec3 jy = ToJoltVec3(Vector3f::UNIT_Y);
        const JPH::Vec3 jz = ToJoltVec3(Vector3f::UNIT_Z);
        GA_CHECK((jx.Cross(jy) - jz).Length() < 1e-6f); // strictly right-handed (det = +1)

        const std::array<Vector3f, 4> testVecs{{
            Vector3f(1.25f, -3.5f, 7.75f),
            Vector3f(-10.0f, 0.5f, -2.25f),
            Vector3f(0.0f, 1.0f, 0.0f),
            Vector3f(0.0f, 0.0f, 1.0f),
        }};
        for (const auto& v : testVecs)
        {
            const Vector3f rt = FromJoltVec3(ToJoltVec3(v));
            GA_CHECK((rt - v).Length() < 1e-6f);
        }

        const std::array<std::pair<Vector3f, float>, 4> axisAngles{{
            {Vector3f::UNIT_Z, 0.7f},
            {Vector3f::UNIT_X, -1.1f},
            {Vector3f::UNIT_Y, 2.0f},
            {Vector3f(0.3f, -0.7f, 0.65f), 1.35f},
        }};
        for (auto [axis, angle] : axisAngles)
        {
            axis.Normalize();
            Quaternionf qA(axis, angle);
            qA.Normalize();
            const JPH::Quat qJ = ToJoltQuat(qA);
            const Quaternionf qBack = FromJoltQuat(qJ);
            for (const auto& v : testVecs)
            {
                const Vector3f rotAurora = qA.Transform(v);
                const Vector3f rotBack = qBack.Transform(v);
                const Vector3f rotJoltMapped = FromJoltVec3(qJ * ToJoltVec3(v));
                GA_CHECK((rotBack - rotAurora).Length() < 1e-5f);
                GA_CHECK((rotJoltMapped - rotAurora).Length() < 1e-5f);
            }
        }
    }

    // 2. ColliderComponent reflection & Serialize/Deserialize roundtrip
    {
        ColliderComponent col;
        col.mode_ = ColliderMode::Capsule;
        col.capsuleRadius_ = 0.42f;
        col.capsuleHeight_ = 2.6f;
        col.localOffset_ = Vector3f(0.0f, 0.0f, 1.3f);
        col.includeInstances_ = false;
        const json doc = col.Serialize(AgentDetailLevel::Full);
        ColliderComponent restored;
        std::string err;
        GA_CHECK(restored.Deserialize(doc, err) && err.empty());
        GA_CHECK(restored.mode_ == ColliderMode::Capsule);
        GA_CHECK(std::fabs(restored.capsuleRadius_ - 0.42f) < 1e-4f);
        GA_CHECK(std::fabs(restored.capsuleHeight_ - 2.6f) < 1e-4f);
        GA_CHECK(std::fabs(restored.localOffset_.z - 1.3f) < 1e-4f);
        GA_CHECK(!restored.includeInstances_);
    }

    // 3. Terrain HeightFieldShape precision (< 1 mm on heightfield vertices vs TerrainCpuField)
    PhysicsWorld world;
    PhysicsWorldConfig cfg;
    cfg.deterministicSingleThread = true;
    GA_CHECK(world.Initialize(cfg));

    Scene scene;
    SceneNode& terrNode = scene.CreateNode("HillTerrain");
    auto& terr = terrNode.AddComponent<TerrainComponent>();
    terr.worldSizeXY_ = Vector2f(128.0f, 128.0f);
    terr.minHeight_ = -15.0f;
    terr.maxHeight_ = 65.0f;
    terr.heightmapResolution_ = 128u;
    terr.preset_ = "nordic_hills";
    terr.seed_ = 31415ull;
    terr.MarkTerrainDirty();

    TerrainRecipe recipe;
    std::string err;
    GA_CHECK(ParseTerrainRecipe(terr, Vector3f::ZERO, recipe, err) && err.empty());
    auto cpuField = std::make_shared<TerrainCpuField>();
    GA_CHECK(GenerateTerrainHeightField(recipe, nullptr, *cpuField, nullptr, err) && err.empty());

    auto terrainProvider = [&](NodeId id) -> std::shared_ptr<const TerrainCpuField> {
        return id == terrNode.Id() ? cpuField : nullptr;
    };
    GA_CHECK(world.SyncFromScene(scene, terrainProvider, &err) && err.empty());
    GA_CHECK(world.Stats().terrainBodyCount == 1u && world.Stats().terrainSampleResolution == 128u);
    GA_CHECK(!world.Stats().hasDefaultGroundPlane);

    const Vector2f minXY = cpuField->WorldMinXY();
    const float dx = cpuField->CellSizeX();
    const float dy = cpuField->CellSizeY();
    float maxGridErrorMm = 0.0f;
    float worstWx = 0.0f, worstWy = 0.0f, worstExp = 0.0f, worstGot = 0.0f;
    for (uint32 iy = 4u; iy < cpuField->resolution - 4u; iy += 15u)
    {
        for (uint32 ix = 4u; ix < cpuField->resolution - 4u; ix += 15u)
        {
            const float wx = minXY.x + static_cast<float>(ix) * dx;
            const float wy = minXY.y + static_cast<float>(iy) * dy;
            const float expectedZ = cpuField->SampleHeight(wx, wy);
            PhysicsHit hit;
            GA_CHECK(world.Raycast(Vector3f(wx, wy, 250.0f), Vector3f(0.0f, 0.0f, -1.0f),
                500.0f, kPhysicsMaskTerrain, hit));
            GA_CHECK(hit.hit && hit.nodeId == terrNode.Id() && hit.layer == PhysicsLayer::Terrain);
            const float errMm = std::fabs(hit.point.z - expectedZ) * 1000.0f;
            if (errMm > maxGridErrorMm)
            {
                maxGridErrorMm = errMm;
                worstWx = wx; worstWy = wy; worstExp = expectedZ; worstGot = hit.point.z;
            }
            GA_CHECK(errMm < 1.0f);
        }
    }
    GA_CHECK(maxGridErrorMm < 1.0f);
    // Include both halves of non-planar cells, not just grid vertices.
    for (uint32 y = 2; y + 1 < cpuField->resolution; y += 13)
    {
        for (uint32 x = 2; x + 1 < cpuField->resolution; x += 11)
        {
            for (float fraction : {0.25f, 0.75f})
            {
                const float wx = minXY.x + (static_cast<float>(x) + fraction) * dx;
                const float wy = minXY.y + (static_cast<float>(y) + fraction) * dy;
                PhysicsHit hit;
                GA_CHECK(world.Raycast({wx, wy, 250.0f}, {0, 0, -1}, 500, kPhysicsMaskTerrain, hit));
                GA_CHECK(std::fabs(hit.point.z - cpuField->SampleHeight(wx, wy)) < 0.001f);
            }
        }
    }
    // Flat spawn area around origin must remain sub-millimeter (< 1 mm)
    {
        PhysicsHit flatHit;
        const float expectedFlatZ = cpuField->SampleHeight(0.0f, 0.0f);
        GA_CHECK(world.Raycast(Vector3f(0.0f, 0.0f, 250.0f), Vector3f(0.0f, 0.0f, -1.0f),
            500.0f, kPhysicsMaskTerrain, flatHit));
        GA_CHECK(std::fabs(flatHit.point.z - expectedFlatZ) * 1000.0f < 1.0f);
    }

    // 4. M0 collider.json loading (convex_hull, capsule, box) + micro_scatter exclusion + shared cache
    const auto tempLib = std::filesystem::temp_directory_path() /
        ("aurora-jolt-catalog-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    std::filesystem::create_directories(tempLib / "boulder", ec);
    std::filesystem::create_directories(tempLib / "pine", ec);
    std::filesystem::create_directories(tempLib / "pebble", ec);

    const auto writeJsonFile = [](const std::filesystem::path& p, const json& j) {
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        GA_CHECK(static_cast<bool>(f));
        f << j.dump(2);
    };

    // Boulder convex_hull (2m x 2m x 2m cube vertices centered at z = 1m)
    writeJsonFile(tempLib / "boulder" / "collider.json", json{
        {"schema_version", 1},
        {"kind", "convex_hull"},
        {"bounds_min", {-1.0, -1.0, 0.0}},
        {"bounds_max", { 1.0,  1.0, 2.0}},
        {"hull_vertices", {
            {-1.0, -1.0, 0.0}, { 1.0, -1.0, 0.0}, { 1.0,  1.0, 0.0}, {-1.0,  1.0, 0.0},
            {-1.0, -1.0, 2.0}, { 1.0, -1.0, 2.0}, { 1.0,  1.0, 2.0}, {-1.0,  1.0, 2.0},
        }},
    });
    AssetCatalogEntry boulderEntry;
    boulderEntry.id = "test_boulder_m13";
    boulderEntry.displayName = "Test Boulder";
    boulderEntry.category = "rock";
    boulderEntry.scaleClass = "medium_prop";
    boulderEntry.metrics.dimensionsM = {2.0f, 2.0f, 2.0f};
    boulderEntry.metrics.footprintRadiusM = 1.0f;
    boulderEntry.collider = {"collider.json", "convex_hull", 8u};
    boulderEntry.assetDir = tempLib / "boulder";
    GA_CHECK(AssetCatalog::SaveAssetManifest(tempLib / "boulder" / "asset.json", boulderEntry, err));

    // Pine tree trunk capsule (radius=0.5m, total height=6.0m, base=(0,0,0))
    writeJsonFile(tempLib / "pine" / "collider.json", json{
        {"schema_version", 1},
        {"kind", "capsule"},
        {"bounds_min", {-0.5, -0.5, 0.0}},
        {"bounds_max", { 0.5,  0.5, 6.0}},
        {"radius", 0.5},
        {"height", 6.0},
        {"base", {0.0, 0.0, 0.0}},
    });
    AssetCatalogEntry pineEntry;
    pineEntry.id = "test_pine_m13";
    pineEntry.displayName = "Test Pine";
    pineEntry.category = "tree";
    pineEntry.scaleClass = "hero_landmark";
    pineEntry.metrics.dimensionsM = {3.0f, 3.0f, 6.0f};
    pineEntry.metrics.footprintRadiusM = 0.5f;
    pineEntry.collider = {"collider.json", "capsule", 0u};
    pineEntry.assetDir = tempLib / "pine";
    GA_CHECK(AssetCatalog::SaveAssetManifest(tempLib / "pine" / "asset.json", pineEntry, err));

    // Micro scatter pebble (must NOT generate collider by default without explicit ColliderComponent)
    writeJsonFile(tempLib / "pebble" / "collider.json", json{
        {"schema_version", 1},
        {"kind", "box"},
        {"bounds_min", {-0.5, -0.5, 0.0}},
        {"bounds_max", { 0.5,  0.5, 0.5}},
    });
    AssetCatalogEntry pebbleEntry;
    pebbleEntry.id = "test_pebble_m13";
    pebbleEntry.displayName = "Test Pebble";
    pebbleEntry.category = "debris";
    pebbleEntry.scaleClass = "micro_scatter";
    pebbleEntry.metrics.dimensionsM = {0.3f, 0.3f, 0.2f};
    pebbleEntry.collider = {"collider.json", "box", 0u};
    pebbleEntry.assetDir = tempLib / "pebble";
    GA_CHECK(AssetCatalog::SaveAssetManifest(tempLib / "pebble" / "asset.json", pebbleEntry, err));

    GA_CHECK(AssetCatalog::SaveCatalog(tempLib / "catalog.json", {boulderEntry, pineEntry, pebbleEntry}, err));
    GA_CHECK(AssetCatalog::Global().MountLibrary(tempLib, err) && err.empty());

    const float boulderGroundZ = cpuField->SampleHeight(12.0f, 8.0f);
    SceneNode& boulderNode = scene.CreateNode("Boulder01");
    boulderNode.SetLocalPosition(Vector3f(12.0f, 8.0f, boulderGroundZ));
    auto& boulderModel = boulderNode.AddComponent<ModelComponent>();
    boulderModel.source_ = ModelSource::CatalogAsset;
    boulderModel.assetPath_ = "test_boulder_m13";

    const float pineGroundZ = cpuField->SampleHeight(-10.0f, 6.0f);
    SceneNode& pineNode = scene.CreateNode("Pine01");
    pineNode.SetLocalPosition(Vector3f(-10.0f, 6.0f, pineGroundZ));
    auto& pineModel = pineNode.AddComponent<ModelComponent>();
    pineModel.source_ = ModelSource::CatalogAsset;
    pineModel.assetPath_ = "test_pine_m13";

    const float pebbleGroundZ = cpuField->SampleHeight(0.0f, -12.0f);
    SceneNode& pebbleNode = scene.CreateNode("Pebble01");
    pebbleNode.SetLocalPosition(Vector3f(0.0f, -12.0f, pebbleGroundZ + 5.0f));
    auto& pebbleModel = pebbleNode.AddComponent<ModelComponent>();
    pebbleModel.source_ = ModelSource::CatalogAsset;
    pebbleModel.assetPath_ = "test_pebble_m13";

    // 5. Instanced static rocks (64 instances via StaticCompoundShape)
    SceneNode& rockField = scene.CreateNode("RockField");
    rockField.SetLocalPosition(Vector3f(0.0f, 25.0f, 30.0f));
    auto& rockModel = rockField.AddComponent<ModelComponent>();
    rockModel.source_ = ModelSource::Primitive;
    rockModel.primitiveKind_ = PrimitiveKind::Box;
    rockModel.primitiveSize_ = Vector3f(1.2f, 1.2f, 1.2f);
    auto& rockInst = rockField.AddComponent<InstanceComponent>();
    rockInst.mode_ = InstanceDistributionMode::Grid;
    rockInst.gridX_ = 8u;
    rockInst.gridY_ = 8u;
    rockInst.gridZ_ = 1u;
    rockInst.gridSpacing_ = Vector3f(2.5f, 2.5f, 1.0f);
    rockInst.centered_ = true;
    rockInst.MarkDirty();

    GA_CHECK(world.SyncFromScene(scene, terrainProvider, &err) && err.empty());
    GA_CHECK(world.Stats().sharedAssetShapeCount >= 2u);
    GA_CHECK(world.Stats().instanceColliderCount == 64u);

    // Hit boulder convex hull top
    {
        PhysicsHit hit;
        GA_CHECK(world.Raycast(Vector3f(12.0f, 8.0f, boulderGroundZ + 10.0f), Vector3f(0.0f, 0.0f, -1.0f),
            30.0f, kPhysicsMaskStatic, hit));
        GA_CHECK(hit.hit && hit.nodeId == boulderNode.Id());
        GA_CHECK(std::fabs(hit.point.z - (boulderGroundZ + 2.0f)) < 0.03f);
        GA_CHECK(hit.normal.z > 0.95f);
    }

    // Hit pine capsule side horizontally; miss outside radius
    {
        PhysicsHit hit;
        GA_CHECK(world.Raycast(Vector3f(-15.0f, 6.0f, pineGroundZ + 2.0f), Vector3f(1.0f, 0.0f, 0.0f),
            10.0f, kPhysicsMaskStatic, hit));
        GA_CHECK(hit.hit && hit.nodeId == pineNode.Id());
        GA_CHECK(std::fabs(hit.point.x - (-10.5f)) < 0.03f);
        GA_CHECK(hit.normal.x < -0.95f);

        PhysicsHit miss;
        GA_CHECK(!world.Raycast(Vector3f(-15.0f, 7.2f, pineGroundZ + 2.0f), Vector3f(1.0f, 0.0f, 0.0f),
            10.0f, kPhysicsMaskStatic, miss));
    }

    // micro_scatter pebble must NOT block raycast
    {
        PhysicsHit pebbleCheck;
        GA_CHECK(!world.Raycast(Vector3f(0.0f, -12.0f, pebbleGroundZ + 8.0f), Vector3f(0.0f, 0.0f, -1.0f),
            4.5f, kPhysicsMaskStatic, pebbleCheck));
    }

    // Hit instanced rock grid
    {
        const auto& firstInst = rockInst.Instances().front();
        const Vector3f targetWorld = rockField.WorldPosition() + firstInst.position;
        PhysicsHit instHit;
        GA_CHECK(world.Raycast(targetWorld + Vector3f(0.0f, 0.0f, 5.0f), Vector3f(0.0f, 0.0f, -1.0f),
            10.0f, kPhysicsMaskStatic, instHit));
        GA_CHECK(instHit.hit && instHit.nodeId == rockField.Id());
        GA_CHECK(std::fabs(instHit.point.z - (targetWorld.z + 0.6f)) < 0.04f);
    }

    // 6. SweepSphere (camera spring-arm obstruction) & DropToGround
    {
        PhysicsHit sweepHit;
        GA_CHECK(world.SweepSphere(
            Vector3f(12.0f, 3.0f, boulderGroundZ + 1.0f),
            Vector3f(12.0f, 11.0f, boulderGroundZ + 1.0f),
            0.25f, kPhysicsMaskStatic, sweepHit));
        GA_CHECK(sweepHit.hit && sweepHit.nodeId == boulderNode.Id() && sweepHit.fraction < 0.7f);

        // ignoreNodeId skips boulderNode cleanly
        PhysicsHit ignored;
        GA_CHECK(!world.SweepSphere(
            Vector3f(12.0f, 3.0f, boulderGroundZ + 1.0f),
            Vector3f(12.0f, 11.0f, boulderGroundZ + 1.0f),
            0.25f, kPhysicsMaskStatic, ignored, boulderNode.Id()));

        Vector3f dropPos;
        Quaternionf dropRot;
        float dropSlope = 0.0f;
        GA_CHECK(world.DropToGround(Vector3f(0.0f, 0.0f, 0.0f), 100.0f, 200.0f, 0.5f, 0.05f, 45.0f,
            dropPos, dropRot, dropSlope));
        GA_CHECK(std::fabs(dropPos.z - (cpuField->SampleHeight(0.0f, 0.0f) - 0.05f)) < 0.1f);
        GA_CHECK(dropSlope < 5.0f);
    }

    // Deleting a node removes its bodies on next SyncFromScene
    const NodeId rockId = rockField.Id();
    GA_CHECK(scene.DeleteNode(rockId, true, err) && err.empty());
    GA_CHECK(world.SyncFromScene(scene, terrainProvider, &err) && err.empty());
    GA_CHECK(world.Stats().instanceColliderCount == 0u);

    world.Shutdown();
    std::filesystem::remove_all(tempLib, ec);
}

void TestCharacterVirtualAndCameraCollision()
{
    constexpr float kDt = 1.0f / 60.0f;

    // 1. Flat ground walk / run / jump parity with Jolt CharacterVirtual attached
    {
        PhysicsWorld world;
        PhysicsWorldConfig cfg;
        cfg.deterministicSingleThread = true;
        GA_CHECK(world.Initialize(cfg));
        Scene flatScene;
        GA_CHECK(world.SyncFromScene(flatScene));
        GA_CHECK(world.Stats().hasDefaultGroundPlane);

        CharacterController ctrl;
        ctrl.AttachPhysics(&world);
        ctrl.Reset(Vector3f::ZERO, -Mathf::HALF_PI);
        GA_CHECK(ctrl.HasPhysics() && ctrl.IsGrounded());

        CharacterMoveInput move{};
        move.cameraForwardXY = Vector3f(0.0f, 1.0f, 0.0f);
        move.cameraRightXY = Vector3f(1.0f, 0.0f, 0.0f);
        move.moveForward = 1.0f;
        for (int i = 0; i < 40; ++i)
            ctrl.Update(move, kDt);
        GA_CHECK(ctrl.Position().y > 1.0f && ctrl.IsGrounded() && std::fabs(ctrl.Position().z) <= 0.002f);

        move.jumpPressed = true;
        float peakZ = 0.0f;
        bool sawAir = false;
        for (int i = 0; i < 65; ++i)
        {
            ctrl.Update(move, kDt);
            move.jumpPressed = false;
            peakZ = (std::max)(peakZ, ctrl.Position().z);
            if (!ctrl.IsGrounded())
                sawAir = true;
        }
        GA_CHECK(sawAir && peakZ > 0.65f && ctrl.IsGrounded() && ctrl.Position().z <= 0.002f);
        ctrl.DetachPhysics();
    }

    // 2. Step-up (0.28m step < 0.40m maxStepHeight) & obstacle collide-and-slide
    {
        PhysicsWorld world;
        PhysicsWorldConfig cfg;
        cfg.deterministicSingleThread = true;
        GA_CHECK(world.Initialize(cfg));
        Scene scene;
        // 0.28m tall step platform spanning y in [1.5, 5.5]
        SceneNode& stepNode = scene.CreateNode("StepPlatform");
        stepNode.SetLocalPosition(Vector3f(0.0f, 3.5f, 0.14f));
        auto& stepModel = stepNode.AddComponent<ModelComponent>();
        stepModel.source_ = ModelSource::Primitive;
        stepModel.primitiveKind_ = PrimitiveKind::Box;
        stepModel.primitiveSize_ = Vector3f(4.0f, 4.0f, 0.28f);

        // Tall boulder wall at x = 4.0, y in [1.5, 5.5]
        SceneNode& wallNode = scene.CreateNode("TallWall");
        wallNode.SetLocalPosition(Vector3f(6.0f, 3.5f, 1.25f));
        auto& wallModel = wallNode.AddComponent<ModelComponent>();
        wallModel.source_ = ModelSource::Primitive;
        wallModel.primitiveKind_ = PrimitiveKind::Box;
        wallModel.primitiveSize_ = Vector3f(1.5f, 4.0f, 2.5f);

        GA_CHECK(world.SyncFromScene(scene));

        CharacterController ctrl;
        ctrl.AttachPhysics(&world);
        ctrl.Reset(Vector3f(0.0f, 0.5f, 0.0f), Mathf::HALF_PI);

        CharacterMoveInput walkUp{};
        walkUp.cameraForwardXY = Vector3f(0.0f, 1.0f, 0.0f);
        walkUp.cameraRightXY = Vector3f(1.0f, 0.0f, 0.0f);
        walkUp.moveForward = 1.0f;
        for (int i = 0; i < 90; ++i)
            ctrl.Update(walkUp, kDt);
        GA_CHECK(ctrl.Position().y > 2.2f && ctrl.Position().z > 0.24f && ctrl.Position().z < 0.34f && ctrl.IsGrounded());

        // Slide diagonally along tall wall without penetrating x >= 5.25 - radius
        ctrl.Reset(Vector3f(4.3f, 2.0f, 0.0f), 0.0f);
        CharacterMoveInput diag{};
        diag.cameraForwardXY = Vector3f(0.0f, 1.0f, 0.0f);
        diag.cameraRightXY = Vector3f(1.0f, 0.0f, 0.0f);
        diag.moveForward = 0.7f;
        diag.moveRight = 0.7f;
        for (int i = 0; i < 90; ++i)
            ctrl.Update(diag, kDt);
        GA_CHECK(ctrl.Position().x < 5.25f); // Blocked by wall front face at x = 5.25
        GA_CHECK(ctrl.Position().y > 3.2f);  // Slid smoothly along +Y face
        ctrl.DetachPhysics();
    }

    // 3. Steep slope (> 45 deg) downhill sliding
    {
        auto steepField = std::make_shared<TerrainCpuField>();
        steepField->resolution = 64u;
        steepField->worldOriginXY = Vector2f::ZERO;
        steepField->worldOriginZ = 0.0f;
        steepField->worldSizeXY = Vector2f(64.0f, 64.0f);
        steepField->minHeight = 0.0f;
        steepField->maxHeight = 80.0f;
        steepField->heightUnorm16.resize(64u * 64u);
        steepField->heightMeters.resize(64u * 64u);
        // Constant ~58 deg ramp rising along +Y (tan(58 deg) ~= 1.60)
        for (uint32 iy = 0; iy < 64u; ++iy)
        {
            const float h = std::clamp(static_cast<float>(iy) * 1.60f, 0.0f, 80.0f);
            const uint16_t u = static_cast<uint16_t>(std::lround((h / 80.0f) * 65535.0f));
            const float quantizedH = (static_cast<float>(u) / 65535.0f) * 80.0f;
            for (uint32 ix = 0; ix < 64u; ++ix)
            {
                steepField->heightUnorm16[iy * 64u + ix] = u;
                steepField->heightMeters[iy * 64u + ix] = quantizedH;
            }
        }

        PhysicsWorld world;
        PhysicsWorldConfig cfg;
        cfg.deterministicSingleThread = true;
        cfg.enableDefaultGroundPlane = false;
        GA_CHECK(world.Initialize(cfg));
        GA_CHECK(world.UpsertTerrainHeightField(101u, steepField, 1u));

        const float startY = 0.0f;
        const float startZ = steepField->SampleHeight(0.0f, startY) + 0.05f;
        CharacterController ctrl;
        ctrl.config.maxSlopeDeg = 45.0f;
        ctrl.AttachPhysics(&world);
        ctrl.Reset(Vector3f(0.0f, startY, startZ), Mathf::HALF_PI);

        // Attempt to walk straight UPHILL (+Y) on a 58-deg cliff; must slide downhill (-Y, -Z)
        CharacterMoveInput pushUphill{};
        pushUphill.cameraForwardXY = Vector3f(0.0f, 1.0f, 0.0f);
        pushUphill.cameraRightXY = Vector3f(1.0f, 0.0f, 0.0f);
        pushUphill.moveForward = 1.0f;
        bool everSlid = false;
        for (int i = 0; i < 60; ++i)
        {
            ctrl.Update(pushUphill, kDt);
            if (ctrl.IsSliding())
                everSlid = true;
        }
        GA_CHECK(everSlid);
        GA_CHECK(ctrl.Position().y < startY - 1.0f);
        GA_CHECK(ctrl.Position().z < startZ - 1.5f);
        ctrl.DetachPhysics();
    }

    // 4. Rolling terrain traversal + jump landing + 120-step deterministic checkpoint restoration + CameraCollision
    {
        Scene scene;
        SceneNode& terrNode = scene.CreateNode("RollingTerrain");
        auto& terr = terrNode.AddComponent<TerrainComponent>();
        terr.worldSizeXY_ = Vector2f(128.0f, 128.0f);
        terr.minHeight_ = -15.0f;
        terr.maxHeight_ = 65.0f;
        terr.heightmapResolution_ = 128u;
        terr.preset_ = "nordic_hills";
        terr.seed_ = 4242ull;
        terr.MarkTerrainDirty();

        TerrainRecipe recipe;
        std::string err;
        GA_CHECK(ParseTerrainRecipe(terr, Vector3f::ZERO, recipe, err));
        auto field = std::make_shared<TerrainCpuField>();
        GA_CHECK(GenerateTerrainHeightField(recipe, nullptr, *field, nullptr, err));

        // Add a rock boulder along the character's path
        const float rockZ = field->SampleHeight(2.5f, 8.0f);
        SceneNode& rock = scene.CreateNode("ObstacleRock");
        rock.SetLocalPosition(Vector3f(2.5f, 8.0f, rockZ + 0.8f));
        auto& rockModel = rock.AddComponent<ModelComponent>();
        rockModel.source_ = ModelSource::Primitive;
        rockModel.primitiveKind_ = PrimitiveKind::Box;
        rockModel.primitiveSize_ = Vector3f(2.0f, 2.0f, 1.6f);

        PhysicsWorld world;
        PhysicsWorldConfig cfg;
        cfg.deterministicSingleThread = true;
        GA_CHECK(world.Initialize(cfg));
        auto provider = [&](NodeId id) -> std::shared_ptr<const TerrainCpuField> {
            return id == terrNode.Id() ? field : nullptr;
        };
        GA_CHECK(world.SyncFromScene(scene, provider));

        CharacterController ctrl;
        ctrl.AttachPhysics(&world);
        const Vector3f startPos(0.0f, 0.0f, field->SampleHeight(0.0f, 0.0f));
        ctrl.Reset(startPos, Mathf::HALF_PI);

        // Save deterministic checkpoint state before 120-step compound run
        const CharacterControllerState checkpoint = ctrl.CaptureState();

        auto run120Steps = [&](CharacterController& c) {
            for (int step = 0; step < 120; ++step)
            {
                CharacterMoveInput m{};
                m.cameraForwardXY = Vector3f(0.0f, 1.0f, 0.0f);
                m.cameraRightXY = Vector3f(1.0f, 0.0f, 0.0f);
                m.moveForward = 1.0f;
                m.moveRight = (step < 50) ? 0.25f : -0.15f;
                m.sprint = (step >= 20 && step < 90);
                m.jumpPressed = (step == 35);
                c.Update(m, kDt);
            }
        };

        run120Steps(ctrl);
        const Vector3f posRun1 = ctrl.Position();
        const Vector3f velRun1 = ctrl.Velocity();
        const float expectedTerrZ = field->SampleHeight(posRun1.x, posRun1.y);
        GA_CHECK(posRun1.y > 4.0f);
        GA_CHECK(std::fabs(posRun1.z - expectedTerrZ) < 0.25f);

        // Perturb character far away, restore checkpoint, and replay identical 120 steps
        ctrl.Reset(Vector3f(-25.0f, -20.0f, field->SampleHeight(-25.0f, -20.0f) + 5.0f), 0.0f);
        ctrl.RestoreState(checkpoint);
        run120Steps(ctrl);
        const Vector3f posRun2 = ctrl.Position();
        const Vector3f velRun2 = ctrl.Velocity();
        GA_CHECK((posRun2 - posRun1).Length() < 1e-4f);
        GA_CHECK((velRun2 - velRun1).Length() < 1e-4f);

        // CameraCollision spring-arm test: obstacle wall pull-in + terrain clearance floor
        SceneNode& camNode = scene.CreateNode("TestCam");
        auto& cam = camNode.AddComponent<CameraComponent>();
        cam.rigMode_ = CameraRigMode::Follow;
        cam.orbitTarget_ = cam.orbitGoalTarget_ = Vector3f(2.5f, 5.5f, rockZ + 1.0f);
        cam.orbitDistance_ = cam.orbitTargetDistance_ = 6.0f;
        cam.orbitYaw_ = cam.orbitGoalYaw_ = -Mathf::HALF_PI; // camera sits at +Y behind rock!
        cam.orbitPitch_ = cam.orbitGoalPitch_ = 0.0f;
        cam.collisionEnabled_ = true;
        cam.collisionProbeRadius_ = 0.22f;
        cam.collisionMinDistance_ = 0.65f;
        cam.terrainClearance_ = 0.25f;
        cam.SyncNodeFromRig();

        const auto resOccluded = ApplyCameraCollisionToComponent(world, cam, kDt, false);
        GA_CHECK(resOccluded.occluded);
        GA_CHECK(cam.resolvedOrbitDistance_ < 3.5f); // pulled in front of rock at y = 8.0 +/- 1.0
        const float savedDistance = cam.resolvedOrbitDistance_;
        cam.orbitTarget_.z += 50.0f;
        ApplyCameraCollisionToComponent(world, cam, 0.0f, false);
        GA_CHECK(cam.resolvedOrbitDistance_ == savedDistance);
        ApplyCameraCollisionToComponent(world, cam, kDt, false);
        GA_CHECK(cam.resolvedOrbitDistance_ > savedDistance);

        // Grazing pitch trying to push camera underground must stay >= terrainZ + terrainClearance
        cam.orbitTarget_ = cam.orbitGoalTarget_ = Vector3f(0.0f, 0.0f, field->SampleHeight(0.0f, 0.0f) + 0.5f);
        cam.orbitYaw_ = cam.orbitGoalYaw_ = -Mathf::HALF_PI;
        cam.orbitPitch_ = cam.orbitGoalPitch_ = -0.35f; // pitch up -> eye drops below target into ground
        cam.orbitDistance_ = cam.orbitTargetDistance_ = 4.5f;
        const auto resClamped = ApplyCameraCollisionToComponent(world, cam, kDt, true);
        const float eyeTerrainZ = field->SampleHeight(resClamped.resolvedEye.x, resClamped.resolvedEye.y);
        GA_CHECK(resClamped.resolvedEye.z >= eyeTerrainZ + cam.terrainClearance_ - 0.01f);

        ctrl.DetachPhysics();
    }
}

void TestTerrainAndPhysicsAgentCommands()
{
    using nlohmann::json;

    // Temporary scanned asset library to verify asset:// prefix resolution + recommended_sink_m in drop_to_ground
    const auto tempLib = std::filesystem::temp_directory_path() /
        ("aurora-m15-agent-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    std::filesystem::create_directories(tempLib / "rock", ec);
    {
        std::ofstream f(tempLib / "rock" / "collider.json", std::ios::binary | std::ios::trunc);
        GA_CHECK(static_cast<bool>(f));
        f << json{
            {"schema_version", 1},
            {"kind", "box"},
            {"bounds_min", {-0.8, -0.8, 0.0}},
            {"bounds_max", { 0.8,  0.8, 1.4}},
        }.dump(2);
    }
    AssetCatalogEntry rockEntry;
    rockEntry.id = "test_rock_m15";
    rockEntry.displayName = "Test Rock M15";
    rockEntry.category = "rock";
    rockEntry.scaleClass = "medium_prop";
    rockEntry.metrics.dimensionsM = {1.6f, 1.6f, 1.4f};
    rockEntry.metrics.footprintRadiusM = 0.7f;
    rockEntry.metrics.recommendedSinkM = {0.08f, 0.16f}; // midpoint = 0.12m
    rockEntry.metrics.maxSlopeDeg = 42.0f;
    rockEntry.metrics.alignToNormal = true;
    rockEntry.collider = {"collider.json", "box", 0u};
    rockEntry.assetDir = tempLib / "rock";
    std::string err;
    GA_CHECK(AssetCatalog::SaveAssetManifest(tempLib / "rock" / "asset.json", rockEntry, err));
    GA_CHECK(AssetCatalog::SaveCatalog(tempLib / "catalog.json", {rockEntry}, err));
    GA_CHECK(AssetCatalog::Global().MountLibrary(tempLib, err));

    Scene scene;
    AgentServer server;
    server.SetMode(AgentMode::Dev);
    SceneAgentBridge bridge(scene);
    bridge.Attach(server);

    auto call = [&](const std::string& cmd, json params = json::object(),
                    std::optional<std::uint64_t> expectedRev = std::nullopt,
                    const std::string& detail = "summary") -> json {
        json env{{"command", cmd}, {"params", std::move(params)}, {"detail", detail}};
        if (expectedRev.has_value())
            env["expected_revision"] = *expectedRev;
        return server.DispatchEnvelope(env);
    };

    // 1. terrain.set_recipe with create_if_missing=true
    const json setRes = call("terrain.set_recipe", json{
        {"node", "/Terrain"},
        {"create_if_missing", true},
        {"preset", "nordic_hills"},
        {"seed", 2026},
        {"world_size_xy", {128.0, 128.0}},
        {"min_height", -15.0},
        {"max_height", 65.0},
        {"heightmap_resolution", 128},
        {"splatmap_resolution", 128},
        {"sync", true},
    });
    GA_CHECK(setRes.value("ok", false));
    GA_CHECK(setRes["result"]["node_path"] == "/Terrain");
    GA_CHECK(setRes["result"]["preset"] == "nordic_hills");
    const std::uint64_t revAfterSet = setRes["revision"].get<std::uint64_t>();

    // 2. terrain.summary (summary & full)
    const json sumShort = call("terrain.summary", json::object(), std::nullopt, "summary");
    GA_CHECK(sumShort.value("ok", false));
    GA_CHECK(sumShort["result"]["count"] == 1);
    GA_CHECK(sumShort["truncated"] == true);
    GA_CHECK(!sumShort["result"]["terrains"][0].contains("height_ops"));

    const json sumFull = call("terrain.summary", json{{"node", "/Terrain"}}, std::nullopt, "full");
    GA_CHECK(sumFull.value("ok", false));
    GA_CHECK(sumFull["result"]["terrains"][0].contains("height_ops"));
    GA_CHECK(sumFull["result"]["terrains"][0]["sources"]["height"] == "procedural");

    // 3. terrain.sample baseline at (0,0) and (20,15)
    const json sampleBefore = call("terrain.sample", json{
        {"points", {{0.0, 0.0}, {20.0, 15.0}}},
    });
    GA_CHECK(sampleBefore.value("ok", false));
    GA_CHECK(sampleBefore["result"]["count"] == 2);
    const float hOriginBefore = sampleBefore["result"]["samples"][0]["height"].get<float>();
    const float hHillBefore = sampleBefore["result"]["samples"][1]["height"].get<float>();
    GA_CHECK(std::fabs(hOriginBefore) < 0.25f);

    // 4. Stale expected_revision must fail cleanly
    const json staleResp = call("terrain.sculpt", json{
        {"op", "stamp_hill"},
        {"center_xy", {20.0, 15.0}},
        {"radius", 10.0},
        {"delta_height", 12.0},
    }, revAfterSet - 1);
    GA_CHECK(!staleResp.value("ok", true));
    GA_CHECK(staleResp["error"]["code"] == "stale_revision");

    // 5. terrain.sculpt (stamp_hill preserves nordic_hills base + raises (20,15) by ~12m) & paint_disk
    const json sculptHill = call("terrain.sculpt", json{
        {"op", "stamp_hill"},
        {"center_xy", {20.0, 15.0}},
        {"radius", 10.0},
        {"falloff", 6.0},
        {"delta_height", 12.0},
        {"sync", true},
    }, revAfterSet);
    GA_CHECK(sculptHill.value("ok", false));
    GA_CHECK(sculptHill["result"]["height_op_count"].get<int>() >= 2); // preset ops materialized + stamp_hill

    const json sampleAfterSculpt = call("terrain.sample", json{{"points", {{0.0, 0.0}, {20.0, 15.0}}}});
    GA_CHECK(sampleAfterSculpt.value("ok", false));
    const float hOriginAfter = sampleAfterSculpt["result"]["samples"][0]["height"].get<float>();
    const float hHillAfter = sampleAfterSculpt["result"]["samples"][1]["height"].get<float>();
    GA_CHECK(std::fabs(hOriginAfter - hOriginBefore) < 0.2f);
    GA_CHECK(hHillAfter > hHillBefore + 10.0f);

    const json paintResp = call("terrain.sculpt", json{
        {"op", "paint_disk"},
        {"layer", 2},
        {"center_xy", {0.0, 0.0}},
        {"radius", 8.0},
        {"falloff", 3.0},
        {"strength", 1.0},
        {"sync", true},
    });
    GA_CHECK(paintResp.value("ok", false));
    const json samplePainted = call("terrain.sample", json{{"points", {{0.0, 0.0}}}});
    GA_CHECK(samplePainted["result"]["samples"][0]["dominant_layer"] == 2);

    // 6. scene.undo reverts paint_disk, second undo reverts stamp_hill back to exact hHillBefore; redo restores!
    GA_CHECK(call("scene.undo").value("ok", false));
    GA_CHECK(call("scene.undo").value("ok", false));
    const json sampleUndone = call("terrain.sample", json{{"points", {{20.0, 15.0}}}});
    GA_CHECK(std::fabs(sampleUndone["result"]["samples"][0]["height"].get<float>() - hHillBefore) < 0.05f);

    GA_CHECK(call("scene.redo").value("ok", false));
    const json sampleRedone = call("terrain.sample", json{{"points", {{20.0, 15.0}}}});
    GA_CHECK(std::fabs(sampleRedone["result"]["samples"][0]["height"].get<float>() - hHillAfter) < 0.05f);

    // 7. terrain.flush
    const json flushRes = call("terrain.flush");
    GA_CHECK(flushRes.value("ok", false));
    GA_CHECK(flushRes["result"]["count"] == 1);

    // 8. Spawn a catalog rock with asset:// prefix hovering in air, drop_to_ground + raycast + sweep
    SceneNode& rockNode = scene.CreateNode("BoulderM15");
    rockNode.SetLocalPosition(Vector3f(4.0f, -3.0f, 35.0f));
    auto& rockModel = rockNode.AddComponent<ModelComponent>();
    rockModel.source_ = ModelSource::CatalogAsset;
    rockModel.assetPath_ = "asset://test_rock_m15"; // verify asset:// URI resolution in PhysicsWorld & drop_to_ground!

    const json physStatus = call("physics.status");
    GA_CHECK(physStatus.value("ok", false));
    GA_CHECK(physStatus["result"]["terrain_body_count"] == 1);
    GA_CHECK(physStatus["result"]["static_body_count"].get<int>() >= 1);
    GA_CHECK(physStatus["result"]["shared_asset_shape_count"].get<int>() >= 1);

    // Preview drop_to_ground (apply=false) reads asset recommended_sink_m midpoint (0.12m) & align_to_normal=true
    const json dropPreview = call("physics.drop_to_ground", json{
        {"node", "/BoulderM15"},
        {"apply", false},
    });
    GA_CHECK(dropPreview.value("ok", false));
    GA_CHECK(dropPreview["result"]["valid"] == true);
    GA_CHECK(dropPreview["result"]["applied"] == false);
    GA_CHECK(dropPreview["result"]["asset_id"] == "test_rock_m15");
    GA_CHECK(std::fabs(dropPreview["result"]["sink_m"].get<float>() - 0.12f) < 1e-3f);
    GA_CHECK(std::fabs(rockNode.WorldPosition().z - 35.0f) < 1e-4f);

    // Apply drop_to_ground -> moves rockNode down onto terrain
    const json dropApply = call("physics.drop_to_ground", json{
        {"node", "/BoulderM15"},
        {"apply", true},
    });
    GA_CHECK(dropApply.value("ok", false));
    GA_CHECK(dropApply["result"]["applied"] == true);
    const float droppedZ = dropApply["result"]["position"][2].get<float>();
    GA_CHECK(std::fabs(rockNode.WorldPosition().z - droppedZ) < 1e-3f);
    GA_CHECK(droppedZ < 10.0f);

    // Batch points drop_to_ground
    const json dropPts = call("physics.drop_to_ground", json{
        {"points", {{0.0, 0.0}, {20.0, 15.0}}},
        {"footprint_radius_m", 0.5},
        {"sink_m", 0.05},
    });
    GA_CHECK(dropPts.value("ok", false));
    GA_CHECK(dropPts["result"]["count"] == 2);
    GA_CHECK(dropPts["result"]["valid_count"] == 2);

    // physics.raycast (single & batch) hits terrain and grounded boulder
    const json raySingle = call("physics.raycast", json{
        {"origin", {20.0, 15.0, 150.0}},
        {"direction", {0.0, 0.0, -1.0}},
        {"max_distance", 300.0},
        {"layers", {"terrain"}},
    });
    GA_CHECK(raySingle.value("ok", false));
    GA_CHECK(raySingle["result"]["hit"] == true);
    GA_CHECK(raySingle["result"]["node_path"] == "/Terrain");
    GA_CHECK(std::fabs(raySingle["result"]["point"][2].get<float>() - hHillAfter) < 0.02f);

    const json rayBatch = call("physics.raycast", json{
        {"rays", {
            {{"origin", {4.0, -3.0, 50.0}}, {"direction", {0.0, 0.0, -1.0}}, {"layers", {"static"}}},
            {{"origin", {0.0, 0.0, 50.0}}, {"direction", {0.0, 0.0, -1.0}}, {"layers", {"terrain"}}},
        }},
    });
    GA_CHECK(rayBatch.value("ok", false));
    GA_CHECK(rayBatch["result"]["hit_count"] == 2);
    GA_CHECK(rayBatch["result"]["results"][0]["node_path"] == "/BoulderM15");
    GA_CHECK(rayBatch["result"]["results"][1]["node_path"] == "/Terrain");

    // physics.sweep hits grounded boulder horizontally; ignore_node passes through
    const float sweepZ = droppedZ + 0.7f;
    const json sweepHit = call("physics.sweep", json{
        {"shape", "sphere"},
        {"radius", 0.25},
        {"from", {4.0, -8.0, sweepZ}},
        {"to", {4.0, 2.0, sweepZ}},
        {"layers", {"static"}},
    });
    GA_CHECK(sweepHit.value("ok", false));
    GA_CHECK(sweepHit["result"]["hit"] == true);
    GA_CHECK(sweepHit["result"]["node_path"] == "/BoulderM15");

    const json sweepIgnored = call("physics.sweep", json{
        {"shape", "capsule"},
        {"radius", 0.25},
        {"height", 1.2},
        {"from", {4.0, -8.0, sweepZ}},
        {"to", {4.0, 2.0, sweepZ}},
        {"layers", {"static"}},
        {"ignore_node", "/BoulderM15"},
    });
    GA_CHECK(sweepIgnored.value("ok", false));
    GA_CHECK(sweepIgnored["result"]["hit"] == false);

    // 9. ReadOnly mode enforcement: read queries & drop_to_ground(apply=false) allowed;
    //    set_recipe, sculpt, flush, and drop_to_ground(apply=true) denied with permission_denied!
    server.SetMode(AgentMode::ReadOnly);
    GA_CHECK(call("terrain.summary").value("ok", false));
    GA_CHECK(call("terrain.sample", json{{"points", {{0.0, 0.0}}}}).value("ok", false));
    GA_CHECK(call("physics.status").value("ok", false));
    GA_CHECK(call("physics.drop_to_ground", json{{"node", "/BoulderM15"}, {"apply", false}}).value("ok", false));

    const json roRecipe = call("terrain.set_recipe", json{{"preset", "flat"}});
    GA_CHECK(!roRecipe.value("ok", true) && roRecipe["error"]["code"] == "permission_denied");

    const json roSculpt = call("terrain.sculpt", json{{"op", "flatten_disk"}, {"center_xy", {0.0, 0.0}}});
    GA_CHECK(!roSculpt.value("ok", true) && roSculpt["error"]["code"] == "permission_denied");

    const json roFlush = call("terrain.flush");
    GA_CHECK(!roFlush.value("ok", true) && roFlush["error"]["code"] == "permission_denied");

    const json roDropApply = call("physics.drop_to_ground", json{{"node", "/BoulderM15"}, {"apply", true}});
    GA_CHECK(!roDropApply.value("ok", true) && roDropApply["error"]["code"] == "permission_denied");

    bridge.Detach();
    std::filesystem::remove_all(tempLib, ec);
}

void TestSpatialIndexAndLodGroup()
{
    using nlohmann::json;

    // 1. Dynamic BVH stress & exact equivalence vs brute-force (10,000 nodes)
    SceneSpatialIndex index;
    DeterministicRng rng(0x20260418ull, 1u);
    constexpr int kCount = 10000;
    struct Entry
    {
        NodeId id = InvalidNodeId;
        AABB bounds;
        std::uint32_t mask = SPATIAL_MODEL;
        bool alive = true;
    };
    std::vector<Entry> entries;
    entries.reserve(kCount);

    AABB bruteGlobal;
    for (int i = 0; i < kCount; ++i)
    {
        const Vector3f c(
            rng.RangeFloat(-500.0f, 500.0f),
            rng.RangeFloat(-500.0f, 500.0f),
            rng.RangeFloat(-200.0f, 200.0f));
        const Vector3f half(
            rng.RangeFloat(0.5f, 4.0f),
            rng.RangeFloat(0.5f, 4.0f),
            rng.RangeFloat(0.5f, 4.0f));
        Entry e;
        e.id = static_cast<NodeId>(i + 1);
        e.bounds = AABB(c - half, c + half);
        e.mask = (i % 5 == 0) ? SPATIAL_INSTANCED : SPATIAL_MODEL;
        entries.push_back(e);
        bruteGlobal.Merge(e.bounds);
        GA_CHECK(index.UpsertLeaf(e.id, e.bounds, e.mask));
    }

    auto stats = index.Stats();
    GA_CHECK(stats.indexedNodes == static_cast<std::uint32_t>(kCount));
    GA_CHECK(stats.treeHeight > 0 && stats.treeHeight <= 42);
    const AABB gb = index.GlobalBounds();
    GA_CHECK(NearVec3(gb.vMin, bruteGlobal.vMin, 1e-3f));
    GA_CHECK(NearVec3(gb.vMax, bruteGlobal.vMax, 1e-3f));

    // Tiny moves (inside 15% fat AABB) should NOT trigger tree reinsertion
    int tinyReinserts = 0;
    for (int i = 0; i < 500; ++i)
    {
        auto& e = entries[i];
        const Vector3f delta(0.01f, -0.01f, 0.005f);
        e.bounds.vMin += delta;
        e.bounds.vMax += delta;
        if (index.UpsertLeaf(e.id, e.bounds, e.mask))
            ++tinyReinserts;
    }
    GA_CHECK(tinyReinserts == 0);

    // Large moves MUST trigger reinsertion
    int largeReinserts = 0;
    for (int i = 500; i < 1000; ++i)
    {
        auto& e = entries[i];
        const Vector3f delta(220.0f, -180.0f, 45.0f);
        e.bounds.vMin += delta;
        e.bounds.vMax += delta;
        if (index.UpsertLeaf(e.id, e.bounds, e.mask))
            ++largeReinserts;
    }
    GA_CHECK(largeReinserts == 500);

    // Delete 1,000 nodes
    for (int i = 1000; i < 2000; ++i)
    {
        entries[i].alive = false;
        GA_CHECK(index.RemoveLeaf(entries[i].id));
    }
    GA_CHECK(index.Stats().indexedNodes == static_cast<std::uint32_t>(kCount - 1000));

    // AABB query vs brute-force
    const AABB qBox(Vector3f(-120.0f, -80.0f, -60.0f), Vector3f(140.0f, 95.0f, 70.0f));
    std::vector<NodeId> bvhAabb, bruteAabb;
    index.QueryAabb(qBox, SPATIAL_ALL, [&](NodeId id, const AABB&) { bvhAabb.push_back(id); });
    for (const auto& e : entries)
    {
        if (!e.alive)
            continue;
        if (e.bounds.vMin.x <= qBox.vMax.x && e.bounds.vMax.x >= qBox.vMin.x &&
            e.bounds.vMin.y <= qBox.vMax.y && e.bounds.vMax.y >= qBox.vMin.y &&
            e.bounds.vMin.z <= qBox.vMax.z && e.bounds.vMax.z >= qBox.vMin.z)
            bruteAabb.push_back(e.id);
    }
    std::sort(bvhAabb.begin(), bvhAabb.end());
    std::sort(bruteAabb.begin(), bruteAabb.end());
    GA_CHECK(!bruteAabb.empty() && bvhAabb == bruteAabb);

    // Sphere query (filtered to SPATIAL_INSTANCED) vs brute-force
    const Vector3f spCenter(50.0f, -40.0f, 10.0f);
    const float spRadius = 110.0f;
    std::vector<NodeId> bvhSphere, bruteSphere;
    index.QuerySphere(spCenter, spRadius, SPATIAL_INSTANCED, [&](NodeId id, const AABB&) { bvhSphere.push_back(id); });
    for (const auto& e : entries)
    {
        if (!e.alive || (e.mask & SPATIAL_INSTANCED) == 0)
            continue;
        const Vector3f clamped(
            std::max(e.bounds.vMin.x, std::min(spCenter.x, e.bounds.vMax.x)),
            std::max(e.bounds.vMin.y, std::min(spCenter.y, e.bounds.vMax.y)),
            std::max(e.bounds.vMin.z, std::min(spCenter.z, e.bounds.vMax.z)));
        const Vector3f d = clamped - spCenter;
        if (d.x * d.x + d.y * d.y + d.z * d.z <= spRadius * spRadius)
            bruteSphere.push_back(e.id);
    }
    std::sort(bvhSphere.begin(), bvhSphere.end());
    std::sort(bruteSphere.begin(), bruteSphere.end());
    GA_CHECK(!bruteSphere.empty() && bvhSphere == bruteSphere);

    // Ray query vs brute-force
    const Vector3f rayOrigin(-600.0f, -400.0f, 0.0f);
    Vector3f rayDir(1.0f, 0.65f, 0.08f);
    rayDir.Normalize();
    const float rayMaxDist = 1500.0f;
    std::vector<NodeId> bvhRay, bruteRay;
    index.QueryRay(rayOrigin, rayDir, rayMaxDist, SPATIAL_ALL, [&](NodeId id, float) { bvhRay.push_back(id); });
    for (const auto& e : entries)
    {
        if (!e.alive)
            continue;
        float tMin = 0.0f;
        float tMax = rayMaxDist;
        bool hit = true;
        for (int axis = 0; axis < 3; ++axis)
        {
            const float o = (axis == 0) ? rayOrigin.x : (axis == 1 ? rayOrigin.y : rayOrigin.z);
            const float d = (axis == 0) ? rayDir.x : (axis == 1 ? rayDir.y : rayDir.z);
            const float bMin = (axis == 0) ? e.bounds.vMin.x : (axis == 1 ? e.bounds.vMin.y : e.bounds.vMin.z);
            const float bMax = (axis == 0) ? e.bounds.vMax.x : (axis == 1 ? e.bounds.vMax.y : e.bounds.vMax.z);
            if (std::fabs(d) < 1e-8f)
            {
                if (o < bMin || o > bMax)
                {
                    hit = false;
                    break;
                }
            }
            else
            {
                float t0 = (bMin - o) / d;
                float t1 = (bMax - o) / d;
                if (t0 > t1)
                    std::swap(t0, t1);
                tMin = std::max(tMin, t0);
                tMax = std::min(tMax, t1);
                if (tMin > tMax)
                {
                    hit = false;
                    break;
                }
            }
        }
        if (hit && tMax >= 0.0f && tMin <= rayMaxDist)
            bruteRay.push_back(e.id);
    }
    std::sort(bvhRay.begin(), bvhRay.end());
    std::sort(bruteRay.begin(), bruteRay.end());
    GA_CHECK(!bruteRay.empty() && bvhRay == bruteRay);

    // Frustum query vs brute-force using real Aurora camera ViewProj
    const Matrix4f view = Matrix4f::LookAtRH(Vector3f(0.0f, -320.0f, 80.0f), Vector3f(0.0f, 0.0f, 0.0f), Vector3f::UNIT_Z);
    const Matrix4f proj = Matrix4f::PerspectiveFovRH(Mathf::PI / 3.0f, 16.0f / 9.0f, 0.5f, 800.0f);
    Matrix4f vp;
    MatrixMultiply(vp, view, proj);
    const SpatialFrustumPlanes frustum = SpatialFrustumPlanes::FromViewProj(vp);

    std::vector<NodeId> bvhFrustum, bruteFrustum;
    index.QueryFrustum(frustum, SPATIAL_ALL, [&](NodeId id, const AABB&) { bvhFrustum.push_back(id); });
    for (const auto& e : entries)
    {
        if (!e.alive)
            continue;
        bool inside = true;
        for (int p = 0; p < 6; ++p)
        {
            const Vector4f& pl = frustum.planes[p];
            const Vector3f pos(
                pl.x >= 0.0f ? e.bounds.vMax.x : e.bounds.vMin.x,
                pl.y >= 0.0f ? e.bounds.vMax.y : e.bounds.vMin.y,
                pl.z >= 0.0f ? e.bounds.vMax.z : e.bounds.vMin.z);
            if (pl.x * pos.x + pl.y * pos.y + pl.z * pos.z + pl.w < 0.0f)
            {
                inside = false;
                break;
            }
        }
        if (inside)
            bruteFrustum.push_back(e.id);
    }
    std::sort(bvhFrustum.begin(), bvhFrustum.end());
    std::sort(bruteFrustum.begin(), bruteFrustum.end());
    GA_CHECK(!bruteFrustum.empty() && bruteFrustum.size() < static_cast<size_t>(kCount - 1000));
    GA_CHECK(bvhFrustum == bruteFrustum);

    // 2. Overlap query on 2,000 nodes vs O(N^2) brute-force
    SceneSpatialIndex overlapIndex;
    std::vector<std::pair<NodeId, AABB>> overlapBoxes;
    overlapBoxes.reserve(2000);
    for (int i = 0; i < 2000; ++i)
    {
        const Vector3f c(
            rng.RangeFloat(-60.0f, 60.0f),
            rng.RangeFloat(-60.0f, 60.0f),
            rng.RangeFloat(-20.0f, 20.0f));
        const Vector3f half(
            rng.RangeFloat(0.6f, 2.0f),
            rng.RangeFloat(0.6f, 2.0f),
            rng.RangeFloat(0.6f, 2.0f));
        const NodeId id = static_cast<NodeId>(i + 1);
        const AABB box(c - half, c + half);
        overlapBoxes.emplace_back(id, box);
        overlapIndex.UpsertLeaf(id, box, SPATIAL_MODEL);
    }

    const float minPen = 0.05f;
    std::vector<std::pair<NodeId, NodeId>> bvhPairs, brutePairs;
    overlapIndex.QueryAllOverlaps(minPen, [&](NodeId a, NodeId b, const AABB&, float pen) {
        GA_CHECK(pen >= minPen);
        bvhPairs.emplace_back(std::min(a, b), std::max(a, b));
    });
    for (size_t i = 0; i < overlapBoxes.size(); ++i)
    {
        for (size_t j = i + 1; j < overlapBoxes.size(); ++j)
        {
            const AABB& a = overlapBoxes[i].second;
            const AABB& b = overlapBoxes[j].second;
            const float ox = std::min(a.vMax.x, b.vMax.x) - std::max(a.vMin.x, b.vMin.x);
            const float oy = std::min(a.vMax.y, b.vMax.y) - std::max(a.vMin.y, b.vMin.y);
            const float oz = std::min(a.vMax.z, b.vMax.z) - std::max(a.vMin.z, b.vMin.z);
            const float pen = std::min({ox, oy, oz});
            if (pen >= minPen)
                brutePairs.emplace_back(overlapBoxes[i].first, overlapBoxes[j].first);
        }
    }
    std::sort(bvhPairs.begin(), bvhPairs.end());
    std::sort(brutePairs.begin(), brutePairs.end());
    GA_CHECK(!brutePairs.empty() && bvhPairs == brutePairs);

    // 3. LODGroupComponent reflection, serialization, patch, clone, and threshold resolution
    LODGroupComponent lodComp;
    lodComp.lodBias_ = 1.25f;
    lodComp.cullDistanceM_ = 350.0f;
    lodComp.minScreenSize_ = 0.01f;
    lodComp.forcedLod_ = 2;
    lodComp.thresholdOverrides_ = Vector4f(0.0f, 0.28f, 0.0f, 0.03f);
    lodComp.occluderRole_ = OccluderRole::ForceOccluder;
    lodComp.fadeMode_ = LodFadeMode::CrossFadeDither;
    lodComp.entries_.push_back(LodGroupEntry{0, "rock_lod0.mesh", 0.5f});
    lodComp.entries_.push_back(LodGroupEntry{1, "rock_lod1.mesh", 0.2f});

    const json lodFull = lodComp.Serialize(AgentDetailLevel::Full);
    GA_CHECK(lodFull["entries"].size() == 2);
    GA_CHECK(lodFull["occluder_role"] == "ForceOccluder");
    GA_CHECK(lodFull["fade_mode"] == "CrossFadeDither");

    LODGroupComponent lodCopy;
    std::string err;
    GA_CHECK(lodCopy.Deserialize(lodFull, err));
    GA_CHECK(Near(lodCopy.lodBias_, 1.25f) && Near(lodCopy.cullDistanceM_, 350.0f));
    GA_CHECK(lodCopy.forcedLod_ == 2 && lodCopy.occluderRole_ == OccluderRole::ForceOccluder);
    GA_CHECK(lodCopy.entries_.size() == 2 && lodCopy.entries_[1].assetPath == "rock_lod1.mesh");

    GA_CHECK(lodCopy.ApplyPatch(json{{"lod_bias", 0.75f}, {"forced_lod", -1}}, true, err));
    GA_CHECK(lodCopy.forcedLod_ == 2); // dryRun must not mutate
    GA_CHECK(lodCopy.ApplyPatch(json{{"lod_bias", 0.75f}, {"forced_lod", -1}}, false, err));
    GA_CHECK(Near(lodCopy.lodBias_, 0.75f) && lodCopy.forcedLod_ == -1);

    float resolved[4]{};
    lodComp.ResolveThresholds({1.0f, 0.35f, 0.12f, 0.04f}, resolved);
    GA_CHECK(Near(resolved[0], 0.5f) && Near(resolved[1], 0.2f) && Near(resolved[2], 0.12f) && Near(resolved[3], 0.03f));
    lodComp.entries_.clear();
    lodComp.ResolveThresholds({1.0f, 0.35f, 0.12f, 0.04f}, resolved);
    GA_CHECK(Near(resolved[0], 1.0f) && Near(resolved[1], 0.28f) && Near(resolved[2], 0.12f) && Near(resolved[3], 0.03f));

    // 4. Scene integration + ExtractRenderScene frustum culling + ExtractShadowOnlyModels + scene.query_spatial
    Scene scene;
    SceneNode& camNode = scene.CreateNode("MainCamera");
    camNode.SetLocalPosition(Vector3f(0.0f, -15.0f, 2.0f));
    camNode.LookAt(Vector3f(0.0f, 0.0f, 0.0f), Vector3f::UNIT_Z);
    auto& cam = camNode.AddComponent<CameraComponent>();
    cam.isPrimary_ = true;
    cam.rigMode_ = CameraRigMode::Free;
    cam.fovDeg_ = 60.0f;
    cam.nearPlane_ = 0.1f;
    cam.farPlane_ = 200.0f;

    SceneNode& visNode = scene.CreateNode("VisibleBox");
    visNode.SetLocalPosition(Vector3f(0.0f, 0.0f, 0.0f));
    auto& visModel = visNode.AddComponent<ModelComponent>();
    visModel.source_ = ModelSource::Primitive;
    visModel.primitiveKind_ = PrimitiveKind::Box;
    auto& visLod = visNode.AddComponent<LODGroupComponent>();
    visLod.lodBias_ = 1.5f;

    SceneNode& behindNode = scene.CreateNode("BehindShadowCaster");
    behindNode.SetLocalPosition(Vector3f(0.0f, -25.0f, 0.0f));
    auto& behindModel = behindNode.AddComponent<ModelComponent>();
    behindModel.source_ = ModelSource::Primitive;
    behindModel.primitiveKind_ = PrimitiveKind::Box;

    SceneNode& overlapNode = scene.CreateNode("OverlapBox");
    overlapNode.SetLocalPosition(Vector3f(0.3f, 0.0f, 0.0f));
    auto& overlapModel = overlapNode.AddComponent<ModelComponent>();
    overlapModel.source_ = ModelSource::Primitive;
    overlapModel.primitiveKind_ = PrimitiveKind::Box;

    // Before geometry is built (pending bounds), extractor conservatively includes all 3 so nothing is dropped.
    const ExtractedRenderScene pendingExtracted = ExtractRenderScene(scene, 16.0f / 9.0f);
    GA_CHECK(pendingExtracted.spatialStats.pendingBoundsNodes == 3);
    GA_CHECK(pendingExtracted.dynamicModels.size() == 3);

    // Populate local bounds (as SceneDynamicRenderer does upon building geometry) -> BVH indexes all 3!
    const AABB unitBox(Vector3f(-0.5f, -0.5f, -0.5f), Vector3f(0.5f, 0.5f, 0.5f));
    visModel.SetStats(unitBox, 24, 12);
    behindModel.SetStats(unitBox, 24, 12);
    overlapModel.SetStats(unitBox, 24, 12);

    const ExtractedRenderScene extracted = ExtractRenderScene(scene, 16.0f / 9.0f);
    GA_CHECK(extracted.hasCamera);
    GA_CHECK(extracted.dynamicModels.size() == 2); // VisibleBox + OverlapBox; BehindShadowCaster culled!
    GA_CHECK(extracted.spatialStats.indexedNodes == 3);
    GA_CHECK(extracted.spatialStats.pendingBoundsNodes == 0);
    bool foundVisWithLod = false;
    for (const auto& m : extracted.dynamicModels)
    {
        GA_CHECK(m.nodeId != behindNode.Id());
        if (m.nodeId == visNode.Id() && m.lodGroup != nullptr && Near(m.lodGroup->lodBias_, 1.5f))
            foundVisWithLod = true;
    }
    GA_CHECK(foundVisWithLod);

    // Shadow-only extraction catches BehindShadowCaster without duplicating visible nodes
    const AABB shadowRegion(Vector3f(-40.0f, -40.0f, -20.0f), Vector3f(40.0f, 40.0f, 20.0f));
    const auto shadowOnly = ExtractShadowOnlyModels(scene, shadowRegion, extracted);
    GA_CHECK(shadowOnly.size() == 1 && shadowOnly[0].nodeId == behindNode.Id());

    // Moving BehindShadowCaster in front of camera lazily updates BVH
    behindNode.SetLocalPosition(Vector3f(2.5f, 0.0f, 0.0f));
    const ExtractedRenderScene extractedAfterMove = ExtractRenderScene(scene, 16.0f / 9.0f);
    GA_CHECK(extractedAfterMove.dynamicModels.size() == 3);

    // AgentServer scene.query_spatial & scene.overlaps
    AgentServer server;
    server.SetMode(AgentMode::ReadOnly);
    SceneAgentBridge bridge(scene);
    bridge.Attach(server);

    auto call = [&](const std::string& cmd, const json& params = json::object()) {
        return server.DispatchEnvelope(json{{"command", cmd}, {"params", params}});
    };

    const json qAabbResp = call("scene.query_spatial", json{
        {"shape", "aabb"},
        {"min", {-1.0, -1.0, -1.0}},
        {"max", {1.0, 1.0, 1.0}},
    });
    GA_CHECK(qAabbResp.value("ok", false));
    GA_CHECK(qAabbResp["result"]["count"] == 2);

    const json qRayResp = call("scene.query_spatial", json{
        {"shape", "ray"},
        {"origin", {-5.0, 0.0, 0.0}},
        {"direction", {1.0, 0.0, 0.0}},
        {"max_distance", 20.0},
    });
    GA_CHECK(qRayResp.value("ok", false));
    GA_CHECK(qRayResp["result"]["count"] == 3);

    const json qFrustumCount = call("scene.query_spatial", json{
        {"shape", "frustum"},
        {"count_only", true},
    });
    GA_CHECK(qFrustumCount.value("ok", false));
    GA_CHECK(qFrustumCount["result"]["count"] == 3);

    const json overlapsResp = call("scene.overlaps", json{{"min_penetration", 0.05}});
    GA_CHECK(overlapsResp.value("ok", false));
    GA_CHECK(overlapsResp["result"]["total"] == 1);

    // Review regression: Point light with huge range must NOT pollute scene.overlaps or ComputeSceneBounds(true).
    auto& hugeLightNode = scene.CreateNode("HugePointLight");
    hugeLightNode.SetLocalPosition(Vector3f(0.0f, 0.0f, 0.0f));
    auto& hugeLight = hugeLightNode.AddComponent<LightComponent>();
    hugeLight.lightType_ = LightType::Point;
    hugeLight.range_ = 500.0f;
    scene.MarkSpatialDirty(hugeLightNode.Id());
    const AABB geoBounds = scene.ComputeSceneBounds(true);
    GA_CHECK(geoBounds.vMax.x < 100.0f && geoBounds.vMin.x > -100.0f);
    const json overlapsAfterLight = call("scene.overlaps", json{{"min_penetration", 0.05}});
    GA_CHECK(overlapsAfterLight.value("ok", false));
    GA_CHECK(overlapsAfterLight["result"]["total"] == 1);

    // Review regression: scene.create_node with LODGroup.entries must succeed cleanly.
    server.SetMode(AgentMode::Dev);
    const json createLodResp = call("scene.create_node", json{
        {"name", "LodEntryNode"},
        {"components", {
            {"LODGroup", {
                {"lod_bias", 1.25},
                {"entries", json::array({
                    json{{"level", 0}, {"screen_size", 1.0}},
                    json{{"level", 1}, {"screen_size", 0.30}},
                    json{{"level", 2}, {"screen_size", 0.45}}, // Non-monotonic input must be clamped monotonically
                })},
            }},
        }},
    });
    GA_CHECK(createLodResp.value("ok", false));
    const SceneNode* lodEntryNode = scene.FindByPath("/LodEntryNode");
    GA_CHECK(lodEntryNode != nullptr);
    const auto* lodEntryComp = lodEntryNode ? lodEntryNode->GetComponent<LODGroupComponent>() : nullptr;
    GA_CHECK(lodEntryComp != nullptr && lodEntryComp->entries_.size() == 3u);
    if (lodEntryComp)
    {
        float th[4]{};
        lodEntryComp->ResolveThresholds({}, th);
        GA_CHECK(Near(th[0], 1.0f, 1e-4f));
        GA_CHECK(Near(th[1], 0.30f, 1e-4f));
        GA_CHECK(th[2] <= th[1] + 1e-5f);
        GA_CHECK(th[3] <= th[2] + 1e-5f);
    }

    // Review regression: QueryRay rejects NaN origin & query_spatial rejects zero direction / non-numeric max_distance.
    int nanHits = 0;
    const float qNan = std::numeric_limits<float>::quiet_NaN();
    scene.SpatialIndex().QueryRay(Vector3f(qNan, 0.0f, 0.0f), Vector3f(1.0f, 0.0f, 0.0f), 100.0f, SPATIAL_ALL,
        [&](NodeId, float) { ++nanHits; });
    GA_CHECK(nanHits == 0);
    const json zeroDirResp = call("scene.query_spatial", json{
        {"shape", "ray"},
        {"origin", {0.0, 0.0, 0.0}},
        {"direction", {0.0, 0.0, 0.0}},
    });
    GA_CHECK(!zeroDirResp.value("ok", true));

    bridge.Detach();
}

void TestGpuDrivenMortonAndClustering()
{
    // 1. RenderVisualizationMode::LodHeatmap parsing & display mode
    RenderVisualizationMode parsed{};
    GA_CHECK(ParseRenderVisualizationMode("lod-heatmap", parsed) && parsed == RenderVisualizationMode::LodHeatmap);
    GA_CHECK(ParseRenderVisualizationMode("lod_heatmap", parsed) && parsed == RenderVisualizationMode::LodHeatmap);
    GA_CHECK(std::string(RenderVisualizationModeName(RenderVisualizationMode::LodHeatmap)) == "lod-heatmap");
    GA_CHECK(GetHdrDisplayMode(RenderVisualizationMode::LodHeatmap) == HdrDisplayMode::SrgbEncodeOnly);

    // 2. Morton 30-bit code edge & monotonicity checks
    GA_CHECK(GpuDrivenScene::ComputeMortonCode30(0.0f, 0.0f, 0.0f) == 0u);
    GA_CHECK(GpuDrivenScene::ComputeMortonCode30(1.0f, 1.0f, 1.0f) == 0x3FFFFFFFu);
    GA_CHECK(GpuDrivenScene::ComputeMortonCode30(0.1f, 0.1f, 0.1f) < GpuDrivenScene::ComputeMortonCode30(0.9f, 0.9f, 0.9f));

    // 3. TransformInstanceToWorld exact matrix & conservative bounding sphere check
    InstanceRecord rec;
    rec.position = Vector3f(10.0f, -5.0f, 2.0f);
    rec.scale = Vector3f(2.0f, 3.0f, 1.5f);
    const GpuInstanceData localGpu = PackGpuInstanceData(rec);
    const Matrix4f nodeWorld = Matrix4f::Translate(Vector3f(100.0f, 200.0f, -50.0f));
    const GpuSceneInstance worldInst = GpuDrivenScene::TransformInstanceToWorld(
        localGpu, nodeWorld, Vector4f(0.0f, 0.0f, 1.0f, 2.0f));
    // localCenter (0,0,1) * S(2,3,1.5) + (10,-5,2) + (100,200,-50) = (110, 195, -46.5)
    GA_CHECK(Near(worldInst.worldSphere[0], 110.0f, 1e-3f));
    GA_CHECK(Near(worldInst.worldSphere[1], 195.0f, 1e-3f));
    GA_CHECK(Near(worldInst.worldSphere[2], -46.5f, 1e-3f));
    // maxScale = 3.0 -> worldRadius = 2.0 * 3.0 = 6.0
    GA_CHECK(Near(worldInst.worldSphere[3], 6.0f, 1e-3f));

    // 4. 20,000 random instances: Morton clustering tight containment + dramatic spatial coherence gain
    DeterministicRng rng(0x20260419ull, 7u);
    constexpr std::size_t kInstCount = 20000u;
    std::vector<GpuSceneInstance> instances(kInstCount);
    for (std::size_t i = 0; i < kInstCount; ++i)
    {
        instances[i].worldSphere[0] = rng.RangeFloat(-400.0f, 400.0f);
        instances[i].worldSphere[1] = rng.RangeFloat(-400.0f, 400.0f);
        instances[i].worldSphere[2] = rng.RangeFloat(-50.0f, 50.0f);
        instances[i].worldSphere[3] = rng.RangeFloat(0.5f, 2.5f);
    }

    // Measure average naive (unsorted) 64-instance cluster radius as baseline
    double naiveRadiusSum = 0.0;
    std::size_t naiveClusters = 0u;
    for (std::size_t base = 0; base < kInstCount; base += GpuDrivenScene::kClusterSize)
    {
        const std::size_t n = (std::min<std::size_t>)(GpuDrivenScene::kClusterSize, kInstCount - base);
        Vector3f cMin(instances[base].worldSphere[0], instances[base].worldSphere[1], instances[base].worldSphere[2]);
        Vector3f cMax = cMin;
        for (std::size_t i = 1; i < n; ++i)
        {
            const float* s = instances[base + i].worldSphere;
            cMin.x = (std::min)(cMin.x, s[0]); cMin.y = (std::min)(cMin.y, s[1]); cMin.z = (std::min)(cMin.z, s[2]);
            cMax.x = (std::max)(cMax.x, s[0]); cMax.y = (std::max)(cMax.y, s[1]); cMax.z = (std::max)(cMax.z, s[2]);
        }
        const Vector3f center = (cMin + cMax) * 0.5f;
        float r = 0.0f;
        for (std::size_t i = 0; i < n; ++i)
        {
            const float* s = instances[base + i].worldSphere;
            r = (std::max)(r, Vector3f(s[0] - center.x, s[1] - center.y, s[2] - center.z).Length() + s[3]);
        }
        naiveRadiusSum += r;
        ++naiveClusters;
    }

    std::vector<GpuInstanceCluster> clusters;
    GpuDrivenScene::SortAndClusterInstances(instances, 100u, 3u, GpuDrivenScene::kClusterFlagCastShadow, clusters);
    const std::size_t expectedClusters = (kInstCount + GpuDrivenScene::kClusterSize - 1u) / GpuDrivenScene::kClusterSize;
    GA_CHECK(clusters.size() == expectedClusters);

    double mortonRadiusSum = 0.0;
    std::size_t coveredInstances = 0u;
    for (const auto& c : clusters)
    {
        GA_CHECK(c.batchIndex == 3u && c.flags == GpuDrivenScene::kClusterFlagCastShadow);
        GA_CHECK(c.instanceCount >= 1u && c.instanceCount <= GpuDrivenScene::kClusterSize);
        mortonRadiusSum += c.boundSphere[3];
        coveredInstances += c.instanceCount;

        // Every member sphere must be strictly contained inside the cluster bounding sphere.
        const Vector3f cc(c.boundSphere[0], c.boundSphere[1], c.boundSphere[2]);
        for (std::uint32_t k = 0; k < c.instanceCount; ++k)
        {
            const auto& inst = instances[(c.firstInstance - 100u) + k];
            const Vector3f ic(inst.worldSphere[0], inst.worldSphere[1], inst.worldSphere[2]);
            const float dist = (ic - cc).Length() + inst.worldSphere[3];
            GA_CHECK(dist <= c.boundSphere[3] + 1e-3f);
        }
    }
    GA_CHECK(coveredInstances == kInstCount);
    const double avgNaive = naiveRadiusSum / static_cast<double>(naiveClusters);
    const double avgMorton = mortonRadiusSum / static_cast<double>(clusters.size());
    // Morton spatial sorting must shrink cluster radius by well over 4x on a 800x800m field.
    GA_CHECK(avgMorton < avgNaive * 0.25);
}

} // namespace

int TestCameraProjection();

int main()
{
    TestMathAndAabb();
    gFailures += TestCameraProjection();
    TestSkeletalAnimation();
    TestAnimationBlending();
    TestMixamoRetargeting();
    TestGltfAndFbxCharacterAssets();
    TestCameraComponentAndCharacter();
    TestReflectionAndSerialization();
    TestDeterministicRandom();
    TestInstanceComponentProcedural();
    TestSceneRecipe();
    TestSceneGraphAndComponents();
    TestSceneAgentBridge();
    TestProceduralAgentBridge();
    TestSceneAgentQueriesAndBatch();
    TestSceneAgentDuplicate();
    TestSceneAgentPropertyHistory();
    TestHardeningAndP0P1Features();
    TestTangentSpace();
    TestCVarConfig();
    TestConsoleCommands();
    TestLogRingBuffer();
    TestSimulationControl();
    TestAgentServerCore();
    TestAgentCommandSchemas();
    TestInputInjectorAndReplay();
    TestTouchInputInjectorAndAgentCommands();
    TestInspectHubAndWaitUntil();
    TestCheckpointRegistry();
    TestRhiDebugModelAndPixelDecode();
    TestAssetValidationAndPatchRollback();
    TestProfiler();
    TestStartupProfiler();
    TestRhiDescriptorsAndShadowMath();
    TestTimer();
    TestPlatformThreadAndLock();
    TestUtilProcessPathName();
    TestFileSystemCommon();
    TestBloomSettingsAndMipChain();
    TestRenderVisualizationAndRtaoSettings();
    TestSurfaceFormatsAndKtx2();
    TestAuroraMeshAndAssetCatalog();
    TestTextureSourceAndAsyncCompressor();
    TestTerrainGeneratorAndQuadtree();
    gFailures += TestTerrainHydrology();
    gFailures += TestTerrainFeatures();
    TestJoltPhysicsAndCollision();
    TestCharacterVirtualAndCameraCollision();
    TestTerrainAndPhysicsAgentCommands();
    TestSpatialIndexAndLodGroup();
    TestGpuDrivenMortonAndClustering();
    TestGltfStaticScene();
    TestSkinSssAndBrdfLut();
    gFailures += RunMeshGenUnitTests();
    gFailures += RunSceneFrameUnitTests();
    gFailures += RunParticleEffectUnitTests();
    gFailures += RunPhysicsUnitTests();

    if (gFailures != 0)
    {
        std::fprintf(stderr, "GaUnitTests: %d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("GaUnitTests: ok\n");
    return 0;
}
