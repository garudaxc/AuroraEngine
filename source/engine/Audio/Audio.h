#pragma once
#include "Core/CheckpointRegistry.h"
#include "Math/Vector.h"
#include <filesystem>
#include <memory>
#include <vector>

namespace Aurora::Audio
{
using Json = nlohmann::json;
using Handle = uint64_t;
constexpr uint32_t SampleRate = 48000;
constexpr uint32_t FramesPerTick = 800;
constexpr uint32_t MaxVoices = 64;
constexpr uint32_t MaxStreams = 8;

struct Spatial
{
    Vector3f position = Vector3f::ZERO, velocity = Vector3f::ZERO, forward = Vector3f::UNIT_Y;
    uint64_t node = 0;
};
struct Listener : Spatial
{
    Vector3f right = Vector3f::UNIT_X;
};

struct Request
{
    std::string cue, tag, surface;
    Spatial emitter;
    uint64_t seed = 1;
    float gain = 1, pitch = 1;
    // Overrides the authored loop flag when set to 0 or 1.
    int loop = -1;
    uint32_t delayFrames = 0;
};

struct Stereo
{
    float left = 0, right = 0;
};

// Probe uses the same format and seek policy as playback. deep=true scans
// the complete decoded signal in bounded chunks (intended for offline import).
bool Probe(const std::filesystem::path& path, bool deep, Json& out, std::string& error);
Json Schema();
bool ValidateRecipe(const Json& recipe, std::string& error);
bool WriteWav(const std::filesystem::path& path, const Stereo* samples, size_t count, std::string& error);

// Single simulation/mix owner. I/O workers and the optional device never
// dereference scene objects. Mix is also the offline and headless path.
class Mixer
{
public:
    Mixer();
    ~Mixer();
    Mixer(const Mixer&) = delete;
    Mixer& operator=(const Mixer&) = delete;

    // A local catalog.json, a published audio/catalog.json or a ZIP with STORE audio entries.
    bool Mount(const std::filesystem::path& manifest, std::string& error);
    bool Load(const Json& catalog, const std::filesystem::path& root, std::string& error);
    bool Reload(std::string& error);
    bool OpenDevice(std::string& error);
    void CloseDevice();
    // Keep simulation and offline PCM on the logical timeline. Only the device
    // consumes PCM at the host time scale; set it even on frames with no ticks.
    void PauseOutput(bool pause);
    void SetOutputRate(float timeScale);
    void SetListener(const Listener& listener);
    // Returns blocking node ID or zero. Optional, never runs on the device thread.
    std::function<uint64_t(const Listener&, const Spatial&)> occlusion;

    bool Audition(const Request& request, std::string& error);
    Handle Play(const Request& request, std::string& error);
    Handle Find(const std::string& tag) const;
    bool Change(Handle id, const Spatial& emitter, float gain, float pitch, bool resumeFade = false);
    bool Pause(Handle id, bool paused);
    bool Stop(Handle id, uint32_t fadeFrames = 0);
    bool Seek(Handle id, uint64_t sourceFrame, std::string& error);
    Handle Crossfade(Handle from, const Request& next, uint32_t frames, std::string& error);
    bool SetBus(const std::string& name, float gain, bool mute);
    // Optional destination contains exactly 'frames' stereo pairs. Strict rendering
    // waits for reads outside the audio callback, real time skips missing data.
    bool Mix(uint32_t frames, Stereo* destination, bool strict, bool submit, std::string& error);
    bool Tick(bool offline, std::string& error) { return Mix(FramesPerTick, nullptr, offline, !offline, error); }
    bool Render(const Request& request, uint32_t frames, std::vector<Stereo>& out, std::string& error) const;

    Json Status() const;
    Json Assets(const std::string& filter = {}, bool full = false) const;
    Json Voices(bool streamsOnly = false, bool full = false) const;
    Json Capture() const;
    bool Restore(const Json& state, std::string& error);
    CheckpointProvider Checkpoint();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace Aurora::Audio
