#pragma once
#include "Audio/AudioDetail.h"

namespace Aurora::Audio
{
struct Gain
{
    float level = 1, target = 1, peak = 0;
    bool mute = false;
    float Step() { return level += .01f * ((mute ? 0 : target) - level); }
};

struct Voice
{
    Handle handle = 0;
    std::string tag;
    std::shared_ptr<const Cue> cue;
    std::shared_ptr<const Clip> clip;
    std::unique_ptr<Stream> stream;
    Spatial emitter;
    double cursor = 0;
    bool paused = false, loop = false, ending = false;
    uint64_t blocker = 0, checked = 0;
    uint32_t delay = 0, fadeTotal = 0, fadeElapsed = 0;
    float pitch = 1, variation = 1, gain = 1, attenuation = 1, pan = 0, doppler = 1, occluded = 0;
    float fade = 1, fadeFrom = 1, fadeTo = 1, lowPass = 0, level = 0, recovery = 1;
    uint64_t Frame() const { return clip->Frame(uint64_t(cursor), loop); }
    void Fade(float to, uint32_t duration);
    void Spatialize(const Listener& listener, uint32_t frames);
};

struct Mixer::Impl
{
    Output output;
    std::unique_ptr<Output> audition;
    std::shared_ptr<const Catalog> library = std::make_shared<Catalog>();
    fs::path manifest;
    std::map<Handle, Voice> voices;
    std::map<std::string, Gain> gains;
    std::map<std::string, uint64_t> cooldown;
    Listener listener;
    uint64_t frame = 0, checks = 0, clipped = 0, missing = 0, completed = 0, stolen = 0, failed = 0;
    uint32_t epoch = 1, next = 1;
    bool silenced = false;
    float outputRate = 1;
    std::string lastError;
    Impl()
    {
        for (auto name : Buses)
            gains.emplace(name, Gain{});
    }
    Voice* Lookup(Handle id)
    {
        auto it = voices.find(id);
        return it == voices.end() ? nullptr : &it->second;
    }
    Handle Start(const Request& request, Handle protect = 0);
    // At most 256 output frames per block, bounded source-rate conversion.
    static constexpr size_t Block = 256;
    std::array<Stereo, Block * 16 + 2> scratch;
    bool RenderVoice(Voice& v, Stereo* dst, uint32_t count, bool strict, std::string& error);
};
} // namespace Aurora::Audio
