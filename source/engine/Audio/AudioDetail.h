#pragma once
#include "Audio/Audio.h"
#include "Core/DeterministicRandom.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <stdexcept>

namespace Aurora::Audio
{
namespace fs = std::filesystem;
inline void Require(bool ok, const std::string& message)
{
    if (!ok)
        throw std::invalid_argument(message);
}
inline float Value(const Json& j, const char* name, float fallback, float lo, float hi)
{
    if (!j.contains(name))
        return fallback;
    auto& v = j.at(name);
    Require(v.is_number(), std::string(name) + " must be numeric");
    const float f = v.get<float>();
    Require(f >= lo && f <= hi, std::string(name) + " outside bounds");
    return f;
}
inline uint64_t Count(const Json& j, const std::string& field)
{
    Require(j.is_number_unsigned() || (j.is_number_integer() && j.get<int64_t>() >= 0),
            field + " must be a non-negative integer");
    return j.get<uint64_t>();
}
inline Vector3f Unit(Vector3f v) { return v.LengthSQ() > 1.e-10f ? v / v.Length() : Vector3f::ZERO; }
inline bool Valid(Vector3f v) { return std::isfinite(v.LengthSQ()); }
inline bool Valid(const Spatial& s) { return Valid(s.position) && Valid(s.forward) && Valid(s.velocity); }

struct Format
{
    uint32_t rate = SampleRate, channels = 1;
    uint64_t frames = 0;
    std::string codec = "generator";
};
struct FileSpan
{
    fs::path path;
    std::string extension;
    uint64_t offset = 0, bytes = 0;
};
using PackageIndex = std::map<std::string, FileSpan>;
class Decoder
{
public:
    explicit Decoder(const FileSpan& file);
    ~Decoder();
    const Format& Info() const;
    void Seek(uint64_t position);
    size_t Read(Stereo* destination, size_t count);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class Output
{
public:
    explicit Output(size_t capacity = 8192);
    ~Output();
    bool Start(std::string& error);
    void Stop();
    void SetRate(float scale);
    void Push(const Stereo* samples, size_t count);
    void Flush();
    Json Status() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct Clip
{
    std::string key;
    FileSpan file;
    Format format;
    uint64_t version = 0, begin = 0, end = 0;
    std::vector<Stereo> pcm;
    bool Stream() const { return pcm.empty(); }
    uint64_t Frame(uint64_t position, bool loop) const
    {
        return loop && position >= end ? begin + (position - end) % (end - begin) : position;
    }
};

struct Choice
{
    std::shared_ptr<const Clip> clip;
    std::string surface;
    float weight = 1;
};
struct Cue
{
    std::string name, bus;
    std::vector<Choice> choices;
    uint64_t cooldown = 0;
    float gain = 1, pitch = 1, variation = 0, inner = 180, outer = 180, outerGain = 1, nearM = 1, farM = 30;
    int priority = 50;
    bool spatial = false, loop = false, doppler = false, occlude = false;
};
struct Catalog
{
    uint64_t version = 0, residentBytes = 0;
    std::map<std::string, std::shared_ptr<const Clip>> clips;
    std::map<std::string, std::shared_ptr<const Cue>> cues;
};
constexpr std::array<const char*, 6> Buses{{"Master", "SFX", "Music", "Dialogue", "Ambience", "UI"}};
Catalog Compile(const Json& document, const fs::path& root, const PackageIndex* archive = nullptr);
Catalog OpenPackage(const fs::path& path);
std::vector<Stereo> Synthesize(const Json& recipe);

class Stream
{
public:
    Stream(std::shared_ptr<const Clip> clip, bool looping, uint64_t position);
    ~Stream();
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;
    void Seek(uint64_t position);
    // Frame numbers here are monotone virtual positions, before loop folding.
    size_t Copy(uint64_t position, size_t count, Stereo* output, bool wait, std::string& error);
    Json Status() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace Aurora::Audio
