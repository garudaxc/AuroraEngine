#include "Animation/SkeletalAnimation.h"
#include "Math/MathFunction.h"
#include "Math/Matrix.h"
#include "Math/Quaternion.h"
#include "Render/RenderState.h"
#include "Render/Renderer.h"
#include "Render/ShadowRender.h"
#include "Scene/AABB.h"
#include "Scene/TangentSpace.h"
#include "Shader/ShaderAsset.h"

#if defined(GA_HAS_FBXVIEWER_CORE)
#include "FbxPreviewIpc.h"
#include "FbxScene.h"
#endif

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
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

} // namespace

int main()
{
    TestMathAndAabb();
    TestSkeletalAnimation();
    TestTangentSpace();
    TestRhiDescriptorsAndShadowMath();
#if defined(GA_HAS_FBXVIEWER_CORE)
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
