#pragma once
#include "Audio/Audio.h"
#include "Motion/Motion.h"
#include <map>

namespace Aurora::Audio
{
// Owns one mix context. Forward hooks.onEvent and hooks.servo; call Tick
// at the end of the committed motion step with the final camera pose.
class SceneAudio
{
public:
    explicit SceneAudio(Scene& scene, PhysicsWorld* physics = nullptr);
    Mixer mixer;
    void Event(const Motion::Event& event);
    void Servo(const std::string& tag, const Vector3f& position, float speed, NodeId node);
    bool Tick(const Listener& listener, bool offline, std::string& error, const Motion::Runtime* motion = nullptr);
    Json Capture() const;
    bool Restore(const Json& state, std::string& error);
    const std::string& LastError() const { return lastError_; }

private:
    struct Track
    {
        std::string cue;
        Vector3f previous = Vector3f::ZERO;
        bool loop = false;
    };
    std::map<std::string, Track> tracks_;
    Scene& scene_;
    std::string lastError_;
};
} // namespace Aurora::Audio
