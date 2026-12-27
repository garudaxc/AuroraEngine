#include "Audio/AudioMixerInternal.h"
#include "Resource/FileSystem.h"
#include <fstream>
#include <cctype>
#include <tuple>

namespace Aurora::Audio
{
namespace
{
float Smooth(float x) { return x * x * (3 - 2 * x); }
float Random(uint64_t seed) { return float(SplitMix64(seed) >> 40) * (1.f / 16777216.f); }

const Choice& Select(const Cue& c, const Request& request)
{
    auto surface = std::any_of(c.choices.begin(), c.choices.end(),
                               [&](const Choice& option) { return option.surface == request.surface; })
                       ? request.surface
                       : "default";
    float total = 0;
    for (auto& o : c.choices)
        if (o.surface == surface)
            total += o.weight;
    float t = Random(request.seed) * total;
    const Choice* last = nullptr;
    for (auto& o : c.choices)
        if (o.surface == surface)
        {
            last = &o;
            if (t < o.weight)
                break;
            t -= o.weight;
        }
    return *last;
}

bool ValidControls(float gain, float pitch) { return gain >= 0 && gain <= 4 && pitch >= .125f && pitch <= 4; }
} // namespace

void Voice::Fade(float to, uint32_t duration)
{
    fadeFrom = fade;
    fadeTo = to;
    fadeElapsed = 0;
    fadeTotal = duration;
    ending = !to;
    if (!duration)
        fade = to;
}

void Voice::Spatialize(const Listener& listener, uint32_t frames)
{
    if (!cue->spatial)
        return;
    const auto delta = emitter.position - listener.position;
    const auto direction = Unit(delta);
    const float smooth = 1 - std::exp(-float(frames) / 960.f);
    pan = std::clamp(direction.Dot(listener.right), -1.f, 1.f);
    float t = std::clamp((delta.Length() - cue->nearM) / (cue->farM - cue->nearM), 0.f, 1.f);
    attenuation = 1 - Smooth(t);
    if (direction.LengthSQ() > .1f && cue->inner < 180)
    {
        float angle = std::acos(std::clamp(-direction.Dot(Unit(emitter.forward)), -1.f, 1.f)) * 57.29578f;
        float a = std::clamp((angle - cue->inner) / std::max(.0001f, cue->outer - cue->inner), 0.f, 1.f);
        attenuation *= 1 - (1 - cue->outerGain) * Smooth(a);
    }
    if (cue->doppler)
    {
        auto radial = [&](const Vector3f& v) { return std::clamp(direction.Dot(v), -100.f, 100.f); };
        float ratio = (343 + radial(listener.velocity)) / (343 + radial(emitter.velocity));
        doppler += smooth * (std::clamp(ratio, .66f, 1.5f) - doppler);
    }
    occluded += smooth * (float(blocker != 0) - occluded);
    attenuation *= 1 - .72f * occluded;
}

Mixer::Mixer() : impl_(std::make_unique<Impl>()) {}
Mixer::~Mixer() = default;

bool Mixer::Load(const Json& doc, const fs::path& root, std::string& error)
try
{
    auto candidate = std::make_shared<Catalog>(Compile(doc, root));
    impl_->library = std::move(candidate);
    impl_->manifest.clear();
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

bool Mixer::Mount(const fs::path& manifest, std::string& error)
try
{
    auto absolute = fs::canonical(manifest);
    auto ext = absolute.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (ext == ".zip")
    {
        auto candidate = std::make_shared<Catalog>(OpenPackage(absolute));
        impl_->library = std::move(candidate);
        impl_->manifest = absolute;
        return true;
    }
    Require(fs::file_size(absolute) <= 4 * 1024 * 1024, "audio catalog exceeds 4 MiB");
    std::ifstream file(absolute, std::ios::binary);
    auto doc = Json::parse(file);
    if (!Load(doc, absolute.parent_path(), error))
        return false;
    impl_->manifest = absolute;
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

bool Mixer::Reload(std::string& error)
{
    if (impl_->manifest.empty())
    {
        error = "no audio catalog mounted";
        return false;
    }
    return Mount(impl_->manifest, error);
}
bool Mixer::OpenDevice(std::string& error) { return impl_->output.Start(error); }
void Mixer::CloseDevice()
{
    impl_->audition.reset();
    impl_->output.Stop();
}
bool Mixer::Audition(const Request& request, std::string& error)
{
    std::vector<Stereo> samples;
    if (!Render(request, SampleRate, samples, error))
        return false;
    if (!impl_->audition)
    {
        auto preview = std::make_unique<Output>(65536);
        if (!preview->Start(error))
            return false;
        impl_->audition = std::move(preview);
    }
    impl_->audition->Flush();
    impl_->audition->Push(samples.data(), samples.size());
    return true;
}
void Mixer::PauseOutput(bool paused)
{
    if (impl_->silenced == paused)
        return;
    impl_->silenced = paused;
    impl_->output.SetRate(paused ? 0 : impl_->outputRate);
    if (paused)
        impl_->output.Flush();
}
void Mixer::SetOutputRate(float timeScale)
{
    if (!std::isfinite(timeScale))
        return;
    float rate = std::clamp(timeScale, 0.f, 16.f);
    if (rate == impl_->outputRate)
        return;
    impl_->outputRate = rate;
    impl_->output.SetRate(impl_->silenced ? 0 : rate);
    if (!rate)
        impl_->output.Flush();
}
void Mixer::SetListener(const Listener& l)
{
    if (!Valid(l) || !Valid(l.right))
        return;
    impl_->listener = l;
    impl_->listener.right = Unit(l.right);
}

Handle Mixer::Impl::Start(const Request& request, Handle protect)
{
    Require(Valid(request.emitter) && ValidControls(request.gain, request.pitch) && request.tag.size() <= 256 &&
                request.loop >= -1 && request.loop <= 1,
            "invalid voice settings");
    Require(library->cues.count(request.cue) != 0, "unknown cue: " + request.cue);
    auto cue = library->cues.at(request.cue);
    const auto& clip = Select(*cue, request).clip;
    auto cool = cooldown.find(cue->name);
    Require(cool == cooldown.end() || cool->second <= frame, "cue cooling down");
    size_t streams = 0;
    for (auto& [id, voice] : voices)
    {
        if (voice.stream)
            ++streams;
        Require(request.tag.empty() || request.tag != voice.tag, "duplicate active voice tag");
    }
    bool needsStream = clip->Stream() && streams >= MaxStreams;
    Handle victim = 0;
    if (voices.size() >= MaxVoices || needsStream)
    {
        auto score = [](const Voice& v) { return std::make_tuple(v.cue->priority, v.level, v.handle); };
        for (auto& [id, candidate] : voices)
        {
            if (id == protect || (needsStream && !candidate.stream) || candidate.cue->priority > cue->priority)
                continue;
            if (!victim || score(candidate) < score(voices.at(victim)))
                victim = id;
        }
        Require(victim != 0, "voice or stream budget exhausted");
    }
    Voice v;
    v.handle = (uint64_t(epoch) << 32) | next++;
    v.cue = cue;
    v.clip = clip;
    v.loop = request.loop < 0 ? cue->loop : request.loop != 0;
    v.emitter = request.emitter;
    v.gain = request.gain;
    v.pitch = request.pitch;
    v.tag = request.tag;
    v.delay = request.delayFrames;
    v.variation = 1 + cue->variation * (Random(request.seed + 1) * 2 - 1);
    if (clip->Stream())
        v.stream = std::make_unique<Stream>(clip, v.loop, 0);
    if (cue->cooldown)
        cooldown[cue->name] = frame + cue->cooldown;
    auto handle = v.handle;
    if (victim)
    {
        voices.erase(victim);
        ++stolen;
    }
    voices.emplace(handle, std::move(v));
    return handle;
}

Handle Mixer::Play(const Request& request, std::string& error)
try
{
    return impl_->Start(request);
}
catch (const std::exception& e)
{
    error = e.what();
    return 0;
}

Handle Mixer::Find(const std::string& tag) const
{
    if (!tag.empty())
        for (auto& [id, v] : impl_->voices)
            if (v.tag == tag)
                return id;
    return 0;
}

bool Mixer::Change(Handle id, const Spatial& emitter, float gain, float pitch, bool resumeFade)
{
    auto* voice = impl_->Lookup(id);
    if (!voice || !Valid(emitter) || !ValidControls(gain, pitch))
        return false;
    if (resumeFade && voice->ending)
        voice->Fade(1, 240);
    voice->emitter = emitter;
    voice->gain = gain;
    voice->pitch = pitch;
    return true;
}
bool Mixer::Pause(Handle id, bool paused)
{
    auto* voice = impl_->Lookup(id);
    if (!voice)
        return false;
    voice->paused = paused;
    return true;
}
bool Mixer::Stop(Handle id, uint32_t frames)
{
    auto* voice = impl_->Lookup(id);
    if (!voice)
        return false;
    if (frames && voice->ending)
        return true;
    if (frames && !voice->paused && !voice->delay)
        voice->Fade(0, frames);
    else
        impl_->voices.erase(id);
    return true;
}

bool Mixer::Seek(Handle id, uint64_t frame, std::string& error)
{
    auto* voice = impl_->Lookup(id);
    if (!voice || frame >= (voice->loop ? voice->clip->end : voice->clip->format.frames))
    {
        error = "stale voice or seek outside clip";
        return false;
    }
    if (voice->stream)
        voice->stream->Seek(frame);
    voice->cursor = double(frame);
    voice->lowPass = voice->level = 0;
    impl_->output.Flush();
    return true;
}

Handle Mixer::Crossfade(Handle from, const Request& to, uint32_t frames, std::string& error)
try
{
    auto* previous = impl_->Lookup(from);
    Require(previous && !previous->paused && !previous->delay && !to.delayFrames && frames > 0,
            "crossfade requires a running source and positive fade length");
    auto next = impl_->Start(to, from);
    auto& v = impl_->voices.at(next);
    v.fade = 0;
    v.Fade(1, frames);
    previous->Fade(0, frames);
    return next;
}
catch (const std::exception& e)
{
    error = e.what();
    return 0;
}

bool Mixer::SetBus(const std::string& name, float gain, bool mute)
{
    auto it = impl_->gains.find(name);
    if (it == impl_->gains.end() || !(gain >= 0 && gain <= 4))
        return false;
    it->second.target = gain;
    it->second.mute = mute;
    return true;
}

bool Mixer::Impl::RenderVoice(Voice& v, Stereo* dst, uint32_t count, bool strict, std::string& error)
{
    if (v.paused)
        return true;
    const auto skip = std::min(v.delay, count);
    v.delay -= skip;
    if (skip == count)
        return true;
    const auto& clip = *v.clip;
    const auto& cue = *v.cue;
    v.Spatialize(listener, count - skip);
    const double speed =
        double(clip.format.rate) / SampleRate * std::clamp(v.pitch * cue.pitch * v.variation * v.doppler, .125f, 4.f);
    auto first = uint64_t(v.cursor);
    if (!v.loop && first >= clip.format.frames)
        return false;
    uint64_t last = uint64_t(v.cursor + (count - skip - 1) * speed) + 1;
    if (!v.loop)
        last = std::min(last, clip.format.frames - 1);
    auto needed = size_t(last - first + 1);
    size_t ready = needed;
    if (v.stream)
    {
        ready = v.stream->Copy(first, needed, scratch.data(), strict, error);
        if (!error.empty())
            return false;
    }
    auto sample = [&](size_t index)
    { return v.stream ? scratch[index] : clip.pcm[size_t(clip.Frame(first + index, v.loop))]; };
    const float left = std::sqrt(.5f * (1 - v.pan)), right = std::sqrt(.5f * (1 + v.pan));
    const float filter = 1 - std::exp(-6.2831853f * std::max(850.f, 20000.f * (1 - v.occluded)) / SampleRate);
    for (uint32_t k = skip; k < count; ++k)
    {
        auto cursor = uint64_t(v.cursor);
        if (!v.loop && cursor >= clip.format.frames)
            return false;
        const auto index = size_t(cursor - first);
        const float fraction = float(v.cursor - double(cursor));
        v.cursor += speed;
        if (v.fadeElapsed < v.fadeTotal)
        {
            const float t = float(++v.fadeElapsed) / float(v.fadeTotal);
            v.fade = v.ending ? v.fadeFrom * std::cos(t * 1.570796327f)
                              : v.fadeFrom + (1 - v.fadeFrom) * std::sin(t * 1.570796327f);
            if (v.fadeElapsed == v.fadeTotal)
                v.fade = v.fadeTo;
        }
        if (v.ending && v.fadeElapsed == v.fadeTotal)
            return false;
        v.level += .04f * (v.gain * cue.gain * v.attenuation - v.level);
        if (index >= ready || (fraction > 0 && index + 1 < needed && index + 1 >= ready))
        {
            ++missing;
            v.recovery = 0;
            continue;
        }
        v.recovery = std::min(1.f, v.recovery + 1.f / 96);
        const float gain = v.level * v.fade * v.recovery;
        auto a = sample(index), b = sample(std::min(index + 1, ready - 1));
        auto l = a.left + (b.left - a.left) * fraction, r = a.right + (b.right - a.right) * fraction;
        if (cue.spatial)
        {
            float mono = (l + r) * .5f;
            v.lowPass += filter * (mono - v.lowPass);
            mono += (v.lowPass - mono) * v.occluded;
            l = mono * left;
            r = mono * right;
        }
        dst[k].left += gain * l;
        dst[k].right += gain * r;
    }
    return v.loop || v.cursor < clip.format.frames;
}

bool Mixer::Mix(uint32_t frames, Stereo* dst, bool strict, bool submit, std::string& error)
try
{
    auto& m = *impl_;
    Require(frames <= 60 * SampleRate, "mix request exceeds 60 seconds");
    for (auto& [name, b] : m.gains)
        b.peak = 0;
    while (frames)
    {
        uint32_t count = std::min<uint32_t>(frames, Impl::Block);
        constexpr auto period = 6 * FramesPerTick;
        count = std::min(count, uint32_t(period - m.frame % period));
        if (occlusion && m.frame % period == 0)
        {
            std::vector<Voice*> probes;
            for (auto& [id, v] : m.voices)
                if (v.cue->spatial && v.cue->occlude && !v.paused)
                    probes.push_back(&v);
            std::stable_sort(probes.begin(), probes.end(),
                             [](Voice* a, Voice* b)
                             {
                                 if (a->checked != b->checked)
                                     return a->checked < b->checked;
                                 return a->cue->priority > b->cue->priority;
                             });
            for (size_t n = 0; n < std::min<size_t>(4, probes.size()); ++n)
            {
                auto* v = probes[n];
                v->blocker = occlusion(m.listener, v->emitter);
                v->checked = m.frame + 1;
                ++m.checks;
            }
        }
        std::array<std::array<Stereo, Impl::Block>, Buses.size()> buses{};
        for (auto it = m.voices.begin(); it != m.voices.end();)
        {
            auto& v = it->second;
            auto index = std::find(Buses.begin(), Buses.end(), v.cue->bus) - Buses.begin();
            std::string failure;
            if (!occlusion)
                v.blocker = 0;
            if (!m.RenderVoice(v, buses[index].data(), count, strict, failure))
            {
                if (!failure.empty())
                {
                    m.lastError = failure;
                    ++m.failed;
                    if (strict)
                    {
                        error = failure;
                        return false;
                    }
                }
                else
                    ++m.completed;
                it = m.voices.erase(it);
            }
            else
                ++it;
        }
        for (size_t n = 1; n < Buses.size(); ++n)
        {
            auto& gain = m.gains.at(Buses[n]);
            for (uint32_t k = 0; k < count; ++k)
            {
                auto sample = buses[n][k];
                const float level = gain.Step();
                gain.peak = std::max(gain.peak, std::max(std::abs(sample.left), std::abs(sample.right)) * level);
                buses[0][k].left += sample.left * level;
                buses[0][k].right += sample.right * level;
            }
        }
        auto& master = m.gains.at("Master");
        for (uint32_t k = 0; k < count; ++k)
        {
            auto& sample = buses[0][k];
            const float level = master.Step();
            auto limit = [&](float x)
            {
                x *= level;
                if (!std::isfinite(x))
                {
                    ++m.clipped;
                    return 0.f;
                }
                if (std::abs(x) > 1)
                    ++m.clipped;
                master.peak = std::max(master.peak, std::abs(x));
                return std::clamp(x, -1.f, 1.f);
            };
            sample = {limit(sample.left), limit(sample.right)};
        }
        if (dst)
        {
            std::copy_n(buses[0].data(), count, dst);
            dst += count;
        }
        if (submit && !m.silenced && m.outputRate > 0)
            m.output.Push(buses[0].data(), count);
        frames -= count;
        m.frame += count;
    }
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

bool Mixer::Render(const Request& request, uint32_t frames, std::vector<Stereo>& out, std::string& error) const
{
    if (!frames || frames > SampleRate * 60)
    {
        error = "expected up to 60 seconds";
        return false;
    }
    Mixer copy;
    copy.impl_->library = impl_->library;
    copy.SetListener(impl_->listener);
    if (!copy.Play(request, error))
        return false;
    out.resize(frames);
    return copy.Mix(frames, out.data(), true, false, error);
}

bool WriteWav(const fs::path& path, const Stereo* data, size_t count, std::string& error)
try
{
    Require(data && count && count <= (UINT32_MAX - 36) / 4 && path.extension() == ".wav",
            "expected PCM and a .wav output");
    FileReplacement replacement(path);
    std::ofstream file(replacement.TemporaryPath(), std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    auto le = [&](uint32_t value, unsigned bytes)
    {
        for (unsigned k = 0; k < bytes; ++k)
            file.put(char(value >> (8 * k)));
    };
    file.write("RIFF", 4);
    le(uint32_t(36 + count * 4), 4);
    file.write("WAVEfmt ", 8);
    le(16, 4);
    le(1, 2);
    le(2, 2);
    le(SampleRate, 4);
    le(SampleRate * 4, 4);
    le(4, 2);
    le(16, 2);
    file.write("data", 4);
    le(uint32_t(count * 4), 4);
    for (size_t k = 0; k < count; ++k)
        for (float sample : {data[k].left, data[k].right})
        {
            Require(std::isfinite(sample), "invalid PCM");
            le(uint16_t(int16_t(std::lrint(std::clamp(sample, -1.f, 1.f) * 32767))), 2);
        }
    file.close();
    replacement.Commit();
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}
} // namespace Aurora::Audio
