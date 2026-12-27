#include "Motion/Motion.h"
#include "Motion/MotionPose.h"
#include "Animation/BlendCheckpoint.h"
#include "Scene/ColliderComponent.h"
#include "Physics/PhysicsWorld.h"
#if GA_ENABLE_AUDIO
#include "Audio/Audio.h"
#endif
#include <fstream>
#include <iostream>

using namespace Aurora;
using json = nlohmann::json;
namespace
{
std::string error;
#define CHECK(call)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(call))                                                                                                   \
            throw std::runtime_error(std::string(#call) + " failed: " + error);                                        \
    } while (false)

void Assets(Scene& scene, const char* name)
{
    std::ifstream file(std::string(GA_P4_ROOT) + "/tools/agent/examples/" + name);
    auto doc = json::parse(file);
    auto& library = scene.ProceduralAssets();
    for (auto& [key, j] : doc["materials"].items())
        CHECK(library.DefineMaterial(key, j, error));
    for (auto& [key, j] : doc["meshes"].items())
        CHECK(library.DefineMesh(key, j, {}, error));
    for (auto& [key, j] : doc["prefabs"].items())
        CHECK(library.DefinePrefab(key, j, error));
    for (auto& [key, j] : doc["motions"].items())
        CHECK(Motion::Define(scene, key, j, error));
}

SceneNode& Spawn(Scene& scene, const std::string& asset, const std::string& motion, Vector3f position)
{
    auto& node = scene.CreateNode(asset);
    node.SetLocalPosition(position);
    auto& prefab = node.AddComponent<PrefabInstance>();
    prefab.asset = asset;
    CHECK(prefab.Rebuild(error));
    CHECK(Motion::Bind(node, motion, json::object(), error));
    return node;
}

void RecoverFailedRestore()
{
    CheckpointRegistry registry;
    int world = 1, pose = 1;
    registry.RegisterProvider("scene", {[&] { return json(world); },
                                        [&](const json& j, std::string&)
                                        {
                                            world = j;
                                            return true;
                                        }});
    registry.RegisterProvider("pose", {[&] { return json(pose); },
                                       [&](const json& j, std::string&)
                                       {
                                           pose = j;
                                           return pose != 1 && world == pose;
                                       },
                                       CheckpointProvider::Phase::Dependent});
    json report;
    std::string reason;
    CHECK(registry.Save("version", 0, 0, report, reason));
    world = pose = 2;
    CHECK(!registry.Restore("version", report, reason));
    CHECK(world == 2 && pose == 2 && reason.find("rollback failed") == std::string::npos);
}

void Inspection()
{
    Scene scene;
    Assets(scene, "p2_cargo.json");
    Assets(scene, "p4_motion.json");
    auto& cargo = Spawn(scene, "cargo_box", "cargo_motion", Vector3f::ZERO);
    auto& robot = Spawn(scene, "patrol_unit", "patrol_motion", {3, -2, 0});
    auto door = cargo.GetComponent<Motion::Binding>()->identity;
    auto walker = robot.GetComponent<Motion::Binding>()->identity;
    auto& floor = scene.CreateNode("deck");
    floor.SetLocalPosition({0, -1, -.1f});
    auto& box = floor.AddComponent<ColliderComponent>();
    box.mode_ = ColliderMode::Box;
    box.boxHalfExtents_ = {5, 3, .1f};
    box.surfaceId_ = "metal";
    PhysicsWorld physics;
    PhysicsWorldConfig cfg;
    cfg.enableDefaultGroundPlane = false;
    cfg.deterministicSingleThread = true;
    CHECK(physics.Initialize(cfg));
    Motion::Runtime runtime(scene, physics, 37);
    bool obstruct = true;
    runtime.hooks.collectActors = [&](uint64_t, std::vector<Motion::Capsule>& actors)
    {
        if (obstruct)
            actors.push_back({12345, {.15f, -2.6f, 0}, .3f, 1.7f});
    };
    auto step = [&](int n) { CHECK(runtime.Advance(n * Motion::StepSeconds, true, error)); };
    auto drive = [&]() { return json(runtime.Inspect(door).at("drivers").at("swing")); };
    auto set = [&](int value) { CHECK(Motion::SetControls(cargo, {{"open", value}}, error)); };
    step(0);
    CHECK(runtime.Events()["events"].empty());
    auto body = drive()["proxies"][0]["body_id"];
    CHECK(Motion::SetControls(robot, {{"extend", .5}, {"look", 1}}, error));
    set(1);
    step(70);
    const auto scan = runtime.Inspect(walker).at("drivers");
    CHECK(std::abs(scan["mast"].at("position").get<float>() - .042f) < 1e-5f && scan["scan"]["position"] == 78);
    std::cout << "Contact " << drive().dump() << '\n';
    CHECK(drive()["blocked"] && drive()["position"] < -1 && drive()["position"] > -100);
    set(0);
    step(110);
    CHECK(!drive()["blocked"] && drive()["position"] == 0);
    set(1);
    step(50);
    obstruct = false;
    step(110);
    CHECK(drive()["position"] == -105 && drive()["proxies"][0]["body_id"] == body);
    set(0);
    Motion::Input input;
    input.instance = walker;
    input.duration = 510;
    input.forward = 1;
    CHECK(runtime.Submit(input, error));
    const auto revision = scene.Revision();
    step(24);
    auto checkpoint = runtime.Capture();
    step(110);
    const auto state = runtime.Capture();
    CHECK(runtime.Restore(checkpoint, error));
    step(110);
    if (state != runtime.Capture())
        std::cerr << "Replay difference " << json::diff(state, runtime.Capture()).dump().substr(0, 650) << '\n';
    CHECK(runtime.Capture() == state);
    auto events = runtime.Events();
    unsigned steps = 0, latches = 0;
    for (auto& e : events.at("events"))
    {
        if (e.at("event_id") == "latched")
            ++latches;
        if (e.at("event_id") == "foot_down" && e.at("surface_id") == "metal")
            ++steps;
    }
    CHECK(latches == 1 && steps >= 4);
    step(364);
    auto gait = runtime.Inspect(walker, true).at("gait");
    std::cout << "Edge " << gait.dump().substr(0, 400) << " at " << gait.at("position") << " " << gait.at("reason")
              << '\n';
    CHECK(gait.at("position")[1] > 1 && gait.at("position")[1] < 1.73 && gait.at("grounded"));
    CHECK(gait.at("support") == 4 && gait.at("stopped"));
    CHECK(scene.Revision() == revision);
    auto saved = scene.Serialize();
    CHECK(scene.Deserialize(saved, error));
    CHECK(runtime.Restore(checkpoint, error));
    CHECK(runtime.Inspect(door)["tick"] == checkpoint["tick"]);
}

void Pose()
{
    using namespace Animation;
    std::vector<Joint> bones(3);
    for (int k = 0; k < 3; ++k)
    {
        bones[k].name = std::to_string(k);
        bones[k].parent = k - 1;
        if (k)
            bones[k].rest.translation = {0, 0, -50};
        else
            bones[k].rest.scale = {.01f, .01f, .01f};
    }
    auto skeleton = Skeleton::Create(bones, error);
    CHECK(skeleton);
    ClipTable clips;
    for (auto key : {"idle", "walk", "run"})
        clips[key] = AnimationClip::Create(skeleton, 1, std::vector<JointTrack>(3), error);
    AnimationBlender b;
    CHECK(b.Play(clips["idle"], PlaybackMode::Loop));
    CHECK(b.CrossFade(clips["walk"], PlaybackMode::Loop, .2));
    CHECK(b.Update(.1));
    CHECK(b.CrossFade(clips["run"], PlaybackMode::Loop, .3));
    CHECK(b.Update(.05));
    auto saved = BlendCheckpoint::Save(b, clips);
    CHECK(b.Update(.5));
    CHECK(BlendCheckpoint::Restore(b, clips, saved, error));
    CHECK(b.IsTransitioning() && BlendCheckpoint::Save(b, clips) == saved);
    Motion::Limb chain;
    CHECK(chain.Bind(*skeleton, {"0", "1", "2"}, error));
    Motion::SkeletonPose pose;
    CHECK(pose.Begin(*skeleton, Matrix4f::IDENTITY, b.LocalPose()));
    Motion::LimbTarget target;
    target.position = {.35f, .35f, -.5f};
    target.pole = {0, -1, 0};
    CHECK(pose.Solve(chain, target));
    CHECK(chain.relativeError < .005f);
    Motion::AimState aim;
    auto q = Motion::Aim(Quaternionf::IDENTITY, Vector3f::UNIT_X, 90, 60, 1, aim);
    CHECK(q.Transform(Vector3f::UNIT_Y).x > .999f);
}
#if GA_ENABLE_AUDIO
void Sound(const std::filesystem::path& external)
{
    using namespace Audio;
    Mixer mixer;
    CHECK(mixer.Mount(std::string(GA_P4_ROOT) + "/dev/data/audio/catalog.json", error));
    Listener ear;
    mixer.SetListener(ear);
    mixer.occlusion = [](const Listener&, const Spatial&) { return uint64_t(88); };
    Request effect;
    effect.cue = "footstep";
    effect.surface = "metal";
    effect.emitter.position = {2, 1, 1};
    effect.emitter.velocity = {-10, 0, 0};
    CHECK(mixer.Play(effect, error));
    CHECK(mixer.Tick(true, error));
    auto info = mixer.Voices().at("voices").at(0);
    CHECK(info.at("clip") == "paw_steel" && info.at("pan") > 0 && info.at("doppler") > 1 && info.at("occluded") > 0);
    std::vector<Stereo> pcm(1200), again(pcm.size());
    auto checkpoint = mixer.Capture();
    CHECK(mixer.Mix(uint32_t(pcm.size()), pcm.data(), true, false, error));
    CHECK(mixer.Restore(checkpoint, error));
    CHECK(mixer.Mix(uint32_t(again.size()), again.data(), true, false, error));
    CHECK(std::memcmp(pcm.data(), again.data(), pcm.size() * sizeof(Stereo)) == 0);
    CHECK(mixer.Status()["buses"]["Master"]["peak"] > 0);
    if (external.empty())
        return;
    Mixer transport;
    const auto archive = std::filesystem::is_regular_file(external);
    CHECK(transport.Mount(archive ? external : external / "audio/catalog.json", error));
    Request q;
    q.cue = "wav";
    q.tag = "first";
    q.loop = 1;
    auto a = transport.Play(q, error);
    CHECK(a && transport.Seek(a, 860000, error));
    pcm.resize(12000);
    CHECK(transport.Mix(uint32_t(pcm.size()), pcm.data(), true, false, error));
    CHECK(transport.Voices()["voices"][0]["source_frame"] == 8000);
    q.cue = "flac";
    q.tag = "second";
    auto b = transport.Crossfade(a, q, 2400, error);
    CHECK(b && transport.Tick(true, error));
    auto saved = transport.Capture();
    for (int n = 0; n < 3; ++n)
        CHECK(transport.Tick(true, error));
    auto reference = transport.Capture();
    CHECK(transport.Restore(saved, error));
    CHECK(!transport.Stop(b));
    for (int n = 0; n < 3; ++n)
        CHECK(transport.Tick(true, error));
    CHECK(transport.Capture() == reference);
    q.cue = "mp3";
    q.tag = "third";
    auto c = transport.Crossfade(transport.Find("second"), q, 1600, error);
    CHECK(c && transport.Seek(c, 440777, error));
    CHECK(transport.Tick(true, error));
    saved = transport.Capture();
    again.resize(pcm.size());
    CHECK(transport.Mix(uint32_t(pcm.size()), pcm.data(), true, false, error));
    CHECK(transport.Restore(saved, error));
    CHECK(transport.Mix(uint32_t(again.size()), again.data(), true, false, error));
    float delta = 0;
    for (size_t i = 0; i < pcm.size(); ++i)
        delta = std::max(delta, std::abs(pcm[i].left - again[i].left));
    std::cout << "Stream restore PCM delta " << delta << " status " << transport.Status() << '\n';
    CHECK(delta < .0001f && transport.Status()["missing_frames"] == 0);
    if (!archive)
        CHECK(WriteWav(external / "output.wav", pcm.data(), pcm.size(), error));
    CHECK(transport.Status()["buses"]["Master"]["peak"] > 0);
    if (transport.OpenDevice(error))
    {
        CHECK(transport.Tick(false, error));
        std::cout << "Device " << transport.Status()["device"] << '\n';
        transport.CloseDevice();
    }
    else
        std::cout << "Device unavailable: " << error << '\n';
}
#endif
} // namespace

int main(int argc, char** argv)
try
{
    Pose();
    RecoverFailedRestore();
    Inspection();
#if GA_ENABLE_AUDIO
    Sound(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path{});
#endif
    std::cout << "P4 checks passed\n";
    return 0;
}
catch (const std::exception& ex)
{
    std::cerr << ex.what() << '\n';
    return 1;
}
