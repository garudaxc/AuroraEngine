#include "Audio/SceneAudio.h"
#include "Scene/AudioSource.h"
#include "Scene/Procedural/ProceduralPrefab.h"
#include "Physics/PhysicsWorld.h"
#include <algorithm>
#include <set>

namespace Aurora::Audio
{
SceneAudio::SceneAudio(Scene& scene, PhysicsWorld* physics) : scene_(scene)
{
    if (physics)
        mixer.occlusion = [this, physics](const Listener& listener, const Spatial& emitter) -> uint64_t
        {
            auto ray = emitter.position - listener.position;
            float distance = ray.Length();
            if (distance < .03f)
                return 0;
            PhysicsHit hit;
            std::vector<NodeId> ignore;
            if (listener.node)
                ignore.push_back(NodeId(listener.node));
            if (auto* owner = scene_.FindById(NodeId(emitter.node)))
                if (auto* prefab = owner->GetComponent<PrefabInstance>(); prefab && prefab->LastBuild())
                    for (auto& out : prefab->LastBuild()->outputs)
                        if (out.proxy)
                            ignore.push_back(out.node);
            if (!physics->Raycast(listener.position, ray, distance - .02f, kPhysicsMaskWorld, hit, NodeId(emitter.node),
                                  true, &ignore))
                return 0;
            if (auto* blocker = scene_.FindById(hit.nodeId); blocker && blocker->IsPrefabDerived() && blocker->Parent())
                return blocker->Parent()->Id();
            return hit.nodeId ? hit.nodeId : UINT64_MAX;
        };
}

void SceneAudio::Event(const Motion::Event& event)
{
    if (event.cue.empty())
        return;
    Request q;
    q.cue = event.cue;
    q.seed = event.seed;
    q.surface = event.surface;
    q.emitter.position = event.position;
    q.emitter.node = event.node;
    if (event.id == "foot_down")
        q.gain = std::clamp(event.speed * .6f, .12f, 1.f);
    mixer.Play(q, lastError_);
}

void SceneAudio::Servo(const std::string& key, const Vector3f& position, float speed, NodeId node)
{
    const auto tag = "servo/" + key;
    auto id = mixer.Find(tag);
    if (speed < .002f)
    {
        if (id)
            mixer.Stop(id, 960);
        return;
    }
    Request q;
    q.cue = "servo";
    q.tag = tag;
    q.emitter.position = position;
    q.emitter.node = node;
    q.gain = std::sqrt(speed);
    q.pitch = .6f + .65f * speed;
    if (id)
        mixer.Change(id, q.emitter, q.gain, q.pitch, true);
    else
        mixer.Play(q, lastError_);
}

bool SceneAudio::Tick(const Listener& listener, bool offline, std::string& error, const Motion::Runtime* motion)
{
    mixer.SetListener(listener);
    std::set<std::string> active;
    if (auto* ids = scene_.ComponentNodes("AudioSource"))
        for (auto nodeId : *ids)
        {
            auto* node = scene_.FindById(nodeId);
            if (!node || !node->IsActiveInHierarchy())
                continue;
            auto* source = node->GetComponent<AudioSource>();
            if (!source || !source->IsEnabled() || source->cue.empty() || !source->autoStart)
                continue;
            auto transform = node->WorldTransform();
            auto* binding = node->GetComponent<Motion::Binding>();
            if (!source->anchor.empty() || (binding && binding->IsEnabled() && motion))
            {
                if (!binding || !motion || !motion->Anchor(binding->identity, source->anchor, transform))
                {
                    lastError_ = "unknown audio anchor " + source->anchor;
                    continue;
                }
            }
            Request q;
            q.tag = "source/" + std::to_string(node->Id());
            active.insert(q.tag);
            q.cue = source->cue;
            q.loop = source->loop ? 1 : -1;
            q.emitter.position = transform.GetTranslation();
            q.emitter.forward = transform.ForwardDir();
            q.emitter.node = node->Id();
            q.pitch = source->pitch;
            q.gain = source->gain;
            auto id = mixer.Find(q.tag);
            auto& track = tracks_[q.tag];
            if (track.cue != q.cue || track.loop != source->loop)
            {
                if (id)
                    mixer.Stop(id);
                if (mixer.Play(q, lastError_))
                {
                    track.cue = q.cue;
                    track.loop = source->loop;
                }
            }
            else if (id)
            {
                auto delta = q.emitter.position - track.previous;
                if (delta.LengthSQ() < 4)
                    q.emitter.velocity = delta * 60;
                mixer.Change(id, q.emitter, q.gain, q.pitch);
            }
            track.previous = q.emitter.position;
        }
    for (auto it = tracks_.begin(); it != tracks_.end();)
    {
        if (active.count(it->first))
        {
            ++it;
            continue;
        }
        mixer.Stop(mixer.Find(it->first));
        it = tracks_.erase(it);
    }
    return mixer.Tick(offline, error);
}

Json SceneAudio::Capture() const
{
    Json tracks = Json::object();
    for (auto& [key, t] : tracks_)
        tracks[key] = {t.cue, t.previous.x, t.previous.y, t.previous.z, t.loop};
    return {{"audio", mixer.Capture()}, {"tracks", tracks}};
}

bool SceneAudio::Restore(const Json& state, std::string& error)
try
{
    std::map<std::string, Track> next;
    for (auto& [key, j] : state.at("tracks").items())
        next[key] = {j.at(0).get<std::string>(), {j.at(1), j.at(2), j.at(3)}, j.at(4)};
    if (!mixer.Restore(state.at("audio"), error))
        return false;
    tracks_ = std::move(next);
    return true;
}
catch (const std::exception& ex)
{
    error = ex.what();
    return false;
}
} // namespace Aurora::Audio
