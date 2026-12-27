#include "Audio/AudioDetail.h"
#include <atomic>
#include <cctype>
#include <fstream>

#define MA_NO_ENGINE
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_GENERATION
#define MA_NO_ENCODING
#define MA_NO_VORBIS
#define MA_ENABLE_ONLY_SPECIFIC_BACKENDS
#if defined(_WIN32)
#define MA_ENABLE_WASAPI
#else
#define MA_NO_DEVICE_IO
#endif
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio/miniaudio.h>

namespace Aurora::Audio
{
namespace
{
// Each decoder sees a logical file starting at zero. Keep byte positions
// relative to the entry so codec probes cannot seek into an adjacent sound.
struct RangeFile : ma_vfs_callbacks
{
    std::ifstream input;
    ma_int64 start = 0, length = 0, cursor = 0;
    explicit RangeFile(const FileSpan& span) : ma_vfs_callbacks{}, input(span.path, std::ios::binary)
    {
        auto size = fs::file_size(span.path);
        Require(input.good() && size <= INT64_MAX && span.offset <= size && span.bytes <= size - span.offset,
                "audio range outside file");
        start = ma_int64(span.offset);
        length = ma_int64(span.bytes);
        onOpen = [](ma_vfs* vfs, const char*, ma_uint32, ma_vfs_file* out) -> ma_result
        {
            auto* s = static_cast<RangeFile*>(static_cast<ma_vfs_callbacks*>(vfs));
            s->cursor = 0;
            s->input.clear();
            s->input.seekg(s->start);
            if (!s->input)
                return MA_IO_ERROR;
            *out = s;
            return MA_SUCCESS;
        };
        onRead = [](ma_vfs*, ma_vfs_file file, void* dst, size_t requested, size_t* read) -> ma_result
        {
            auto& s = *static_cast<RangeFile*>(file);
            const auto n = std::min<uint64_t>(requested, uint64_t(s.length - s.cursor));
            if (read)
                *read = 0;
            if (!n)
                return requested ? MA_AT_END : MA_SUCCESS;
            if (!s.input.read(static_cast<char*>(dst), std::streamsize(n)))
                return MA_IO_ERROR;
            s.cursor += ma_int64(n);
            if (read)
                *read = size_t(n);
            return MA_SUCCESS;
        };
        onSeek = [](ma_vfs*, ma_vfs_file file, ma_int64 offset, ma_seek_origin origin) -> ma_result
        {
            auto& s = *static_cast<RangeFile*>(file);
            const auto base = origin == ma_seek_origin_start     ? 0
                              : origin == ma_seek_origin_current ? s.cursor
                                                                 : s.length;
            if (offset < -base || offset > s.length - base)
                return MA_OUT_OF_RANGE;
            s.input.clear();
            if (!s.input.seekg(s.start + base + offset))
                return MA_IO_ERROR;
            s.cursor = base + offset;
            return MA_SUCCESS;
        };
        onTell = [](ma_vfs*, ma_vfs_file file, ma_int64* cursor) -> ma_result
        {
            *cursor = static_cast<RangeFile*>(file)->cursor;
            return MA_SUCCESS;
        };
        onInfo = [](ma_vfs*, ma_vfs_file file, ma_file_info* info) -> ma_result
        {
            info->sizeInBytes = ma_uint64(static_cast<RangeFile*>(file)->length);
            return MA_SUCCESS;
        };
        onClose = [](ma_vfs*, ma_vfs_file) -> ma_result { return MA_SUCCESS; };
    }
};
} // namespace

struct Decoder::Impl
{
    std::unique_ptr<RangeFile> range;
    ma_decoder decoder{};
    Format info;
    bool open = false;
    std::array<float, 4096> scratch;
    ~Impl()
    {
        if (open)
            ma_decoder_uninit(&decoder);
    }
};

Decoder::Decoder(const FileSpan& file) : impl_(std::make_unique<Impl>())
{
    auto& info = impl_->info;
    const auto& path = file.path;
    auto ext = file.extension;
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    auto cfg = ma_decoder_config_init(ma_format_f32, 0, 0);
    if (ext == ".wav")
        cfg.encodingFormat = ma_encoding_format_wav;
    else if (ext == ".flac")
        cfg.encodingFormat = ma_encoding_format_flac;
    else if (ext == ".mp3")
    {
        cfg.encodingFormat = ma_encoding_format_mp3;
        cfg.seekPointCount = 512;
    }
    else
        throw std::invalid_argument("audio format must be WAV, FLAC or MP3");
    info.codec = ext.substr(1);
    auto& d = impl_->decoder;
    impl_->range = std::make_unique<RangeFile>(file);
    auto* vfs = static_cast<ma_vfs_callbacks*>(impl_->range.get());
    const auto result = ma_decoder_init_vfs(vfs, ("source" + ext).c_str(), &cfg, &d);
    Require(result == MA_SUCCESS, "cannot open " + path.u8string() + ": " + ma_result_description(result));
    impl_->open = true;
    info.rate = d.outputSampleRate;
    info.channels = d.outputChannels;
    Require((info.channels == 1 || info.channels == 2) && info.rate >= 8000 && info.rate <= 192000,
            "expected mono/stereo PCM at 8..192 kHz");
    ma_uint64 length = 0;
    Require(ma_decoder_get_length_in_pcm_frames(&d, &length) == MA_SUCCESS && length && length < (1ull << 48),
            "empty audio or unknown length");
    info.frames = length;
    Seek(0);
}
Decoder::~Decoder() = default;
const Format& Decoder::Info() const { return impl_->info; }

void Decoder::Seek(uint64_t frame)
{
    Require(frame < impl_->info.frames && ma_decoder_seek_to_pcm_frame(&impl_->decoder, frame) == MA_SUCCESS,
            "failed to seek to PCM frame " + std::to_string(frame));
}

size_t Decoder::Read(Stereo* out, size_t count)
{
    auto ch = impl_->info.channels;
    size_t offset = 0;
    while (offset < count)
    {
        ma_uint64 read = 0;
        auto* p = impl_->scratch.data();
        auto request = std::min(count - offset, impl_->scratch.size() / ch);
        auto result = ma_decoder_read_pcm_frames(&impl_->decoder, p, request, &read);
        Require(result == MA_SUCCESS || result == MA_AT_END, "audio decoding failed");
        for (size_t n = 0; n < read; ++n)
        {
            const auto l = p[n * ch], r = p[n * ch + ch - 1];
            Require(std::isfinite(l) && std::isfinite(r), "non-finite audio");
            out[offset + n] = {l, r};
        }
        offset += size_t(read);
        if (!read || result == MA_AT_END)
            break;
    }
    return offset;
}

bool Probe(const fs::path& path, bool deep, Json& out, std::string& error)
try
{
    Decoder decoder({path, path.extension().u8string(), 0, fs::file_size(path)});
    auto& info = decoder.Info();
    out = {{"codec", info.codec},          {"rate", info.rate},
           {"channels", info.channels},    {"frames", info.frames},
           {"bytes", fs::file_size(path)}, {"seek_points", info.codec == "mp3" ? 512 : 0}};
    if (deep)
    {
        std::array<Stereo, 2048> block;
        uint64_t read = 0;
        float peak = 0;
        size_t n;
        while ((n = decoder.Read(block.data(), block.size())) != 0)
        {
            read += n;
            for (size_t k = 0; k < n; ++k)
                peak = std::max({peak, std::abs(block[k].left), std::abs(block[k].right)});
        }
        Require(read == info.frames, "decoded length disagrees with stream metadata");
        decoder.Seek(info.frames / 2);
        Require(decoder.Read(block.data(), 1) == 1, "stream cannot seek");
        out["peak"] = peak;
    }
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

struct Output::Impl
{
    explicit Impl(size_t capacity) : ring(capacity) {}
    std::vector<Stereo> ring;
    alignas(64) std::atomic<uint64_t> written{0}, discard{0}, overruns{0};
    alignas(64) std::atomic<uint64_t> read{0}, underruns{0}, submitted{0};
    std::atomic<float> rate{1};
    double phase = 0;
    Stereo last{};
    float ramp = 0;
    bool open = false;
    std::string reason = "no device requested";
#if defined(_WIN32)
    ma_device device{};
    static void Callback(ma_device* d, void* data, const void*, ma_uint32 frames)
    {
        auto& s = *static_cast<Impl*>(d->pUserData);
        auto* out = static_cast<float*>(data);
        auto pos = s.read.load(std::memory_order_relaxed);
        const auto discard = s.discard.load(std::memory_order_acquire);
        const auto tail = s.written.load(std::memory_order_acquire);
        const double rate = s.rate.load(std::memory_order_acquire);
        if (pos < discard)
        {
            pos = discard;
            s.phase = 0;
            s.ramp = 0;
        }
        ma_uint32 produced = 0;
        if (rate > 0)
        {
            for (; produced < frames && pos < tail; ++produced)
            {
                const auto a = s.ring[pos % s.ring.size()];
                const auto b = pos + 1 < tail ? s.ring[(pos + 1) % s.ring.size()] : a;
                float t = float(s.phase);
                s.ramp = std::min(1.f, s.ramp + 1.f / 96);
                s.last = {a.left + (b.left - a.left) * t, a.right + (b.right - a.right) * t};
                out[produced * 2] = s.last.left * s.ramp;
                out[produced * 2 + 1] = s.last.right * s.ramp;
                s.phase += rate;
                auto consumed = uint64_t(s.phase);
                pos += std::min(consumed, tail - pos);
                s.phase -= double(consumed);
            }
            if (produced < frames)
                s.underruns.fetch_add(frames - produced, std::memory_order_relaxed);
        }
        // Fade out the last rendered sample on a pause or device starvation.
        for (auto k = produced; k < frames; ++k)
        {
            s.ramp = std::max(0.f, s.ramp - 1.f / 96);
            out[k * 2] = s.last.left * s.ramp;
            out[k * 2 + 1] = s.last.right * s.ramp;
        }
        s.submitted.fetch_add(frames, std::memory_order_relaxed);
        s.read.store(pos, std::memory_order_release);
    }
#endif
};

Output::Output(size_t capacity) : impl_(std::make_unique<Impl>(capacity)) {}
Output::~Output() { Stop(); }

bool Output::Start(std::string& error)
{
    Stop();
    auto& s = *impl_;
#if defined(_WIN32)
    auto config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = SampleRate;
    config.periodSizeInFrames = 480;
    config.dataCallback = Impl::Callback;
    config.pUserData = &s;
    auto result = ma_device_init(nullptr, &config, &s.device);
    if (result == MA_SUCCESS)
    {
        s.open = true;
        result = ma_device_start(&s.device);
        if (result == MA_SUCCESS)
        {
            s.reason.clear();
            return true;
        }
        Stop();
    }
    error = s.reason = ma_result_description(result);
#else
    error = s.reason = "device output is disabled on this platform";
#endif
    return false;
}

void Output::Stop()
{
    auto& s = *impl_;
#if defined(_WIN32)
    if (s.open)
        ma_device_uninit(&s.device);
#endif
    s.open = false;
    s.reason = "device closed";
    s.written = s.read = s.discard = 0;
    s.ramp = 0;
    s.phase = 0;
    s.last = {};
}
void Output::SetRate(float scale) { impl_->rate.store(scale, std::memory_order_release); }

void Output::Push(const Stereo* samples, size_t count)
{
    auto& s = *impl_;
    if (!s.open)
        return;
#if defined(_WIN32)
    if (!ma_device_is_started(&s.device))
    {
        Stop();
        s.reason = "device lost";
        return;
    }
#endif
    auto pos = s.written.load(std::memory_order_relaxed);
    auto n = std::min<size_t>(count, s.ring.size() - size_t(pos - s.read.load(std::memory_order_acquire)));
    for (size_t k = 0; k < n; ++k)
        s.ring[(pos + k) % s.ring.size()] = samples[k];
    s.written.store(pos + n, std::memory_order_release);
    s.overruns += count - n;
}

void Output::Flush() { impl_->discard.store(impl_->written.load(), std::memory_order_release); }

Json Output::Status() const
{
    auto& s = *impl_;
    return {{"device", s.open ? "wasapi" : "null"},
            {"reason", s.reason},
            {"output_rate", s.rate.load()},
            {"submitted_frames", s.submitted.load()},
            {"queued_frames", s.written.load() - s.read.load()},
            {"underrun_frames", s.underruns.load()},
            {"overflow_frames", s.overruns.load()}};
}
} // namespace Aurora::Audio
