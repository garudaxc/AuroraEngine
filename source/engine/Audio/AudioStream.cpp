#include "Audio/AudioDetail.h"
#include <condition_variable>
#include <chrono>
#include <mutex>
#include <thread>

namespace Aurora::Audio
{
// One bounded decoder per stream, up to MaxStreams per mixer. The owner
// copies a block under the mutex. Neither disk I/O nor mixing holds it.
struct Stream::Impl
{
    using Lock = std::unique_lock<std::mutex>;
    const std::shared_ptr<const Clip> clip;
    const bool loop;
    std::vector<Stereo> ring;
    uint64_t begin, end, generation = 1, decoded = 0, dropped = 0, misses = 0;
    bool cancelled = false;
    std::string failure;
    mutable std::mutex mutex;
    std::condition_variable wake;
    std::thread worker;

    Impl(std::shared_ptr<const Clip> asset, bool repeat, uint64_t position)
        : clip(std::move(asset)), loop(repeat), ring(std::max(4096u, clip->format.rate / 4)), begin(position),
          end(position), worker([this] { Run(); })
    {
    }
    ~Impl()
    {
        {
            Lock lock(mutex);
            cancelled = true;
        }
        wake.notify_all();
        worker.join();
    }

    void Run()
    try
    {
        Decoder reader(clip->file);
        auto& fmt = reader.Info();
        Require(fmt.frames == clip->format.frames && fmt.rate == clip->format.rate &&
                    fmt.channels == clip->format.channels,
                "audio file changed since mount");
        uint64_t source = 0;
        std::array<Stereo, 2048> block;
        for (;;)
        {
            Lock lock(mutex);
            wake.wait(lock,
                      [&] { return cancelled || ((loop || end < fmt.frames) && end - begin < ring.size() * 4 / 5); });
            if (cancelled)
                break;
            const auto epoch = generation, pos = end;
            auto n = std::min<size_t>(block.size(), ring.size() - size_t(end - begin));
            if (!loop)
                n = size_t(std::min<uint64_t>(n, fmt.frames - end));
            lock.unlock();

            size_t offset = 0;
            while (offset < n)
            {
                auto cursor = clip->Frame(pos + offset, loop);
                if (cursor != source)
                    reader.Seek(cursor);
                size_t take = size_t(std::min<uint64_t>(n - offset, (loop ? clip->end : fmt.frames) - cursor));
                Require(take && reader.Read(block.data() + offset, take) == take, "short stream read");
                source = cursor + take;
                offset += take;
            }
            lock.lock();
            if (cancelled)
                break;
            decoded += n;
            if (epoch != generation || pos + n <= begin)
            {
                dropped += n;
                continue;
            }
            for (size_t k = size_t(end - pos); k < n; ++k)
                ring[(pos + k) % ring.size()] = block[k];
            end = pos + n;
            lock.unlock();
            wake.notify_all();
        }
    }
    catch (const std::exception& e)
    {
        Lock lock(mutex);
        failure = e.what();
        wake.notify_all();
    }
};

Stream::Stream(std::shared_ptr<const Clip> asset, bool looping, uint64_t position)
    : impl_(std::make_unique<Impl>(std::move(asset), looping, position))
{
}
Stream::~Stream() = default;

void Stream::Seek(uint64_t position)
{
    auto& s = *impl_;
    Impl::Lock lock(s.mutex);
    ++s.generation;
    s.begin = s.end = position;
    s.wake.notify_all();
}

size_t Stream::Copy(uint64_t position, size_t count, Stereo* output, bool wait, std::string& error)
{
    auto& s = *impl_;
    Impl::Lock lock(s.mutex);
    Require(count <= s.ring.size(), "mixer request exceeds stream window");
    if (position < s.begin)
    {
        ++s.generation;
        s.end = position;
    }
    s.begin = position;
    s.end = std::max(position, s.end);
    s.wake.notify_one();
    if (wait && !s.wake.wait_for(lock, std::chrono::seconds(10),
                                 [&] { return !s.failure.empty() || s.cancelled || s.end - position >= count; }))
    {
        error = "stream read timeout";
        return 0;
    }
    if (!s.failure.empty())
    {
        error = s.failure;
        return 0;
    }
    auto n = std::min(count, size_t(s.end - position));
    for (size_t k = 0; k < n; ++k)
        output[k] = s.ring[(position + k) % s.ring.size()];
    s.misses += count - n;
    return n;
}

Json Stream::Status() const
{
    auto& s = *impl_;
    Impl::Lock lock(s.mutex);
    return {{"generation", s.generation}, {"ready_frames", s.end - s.begin},
            {"capacity", s.ring.size()},  {"bytes", s.ring.size() * sizeof(Stereo)},
            {"decoded", s.decoded},       {"missing", s.misses},
            {"discarded", s.dropped},     {"error", s.failure}};
}
} // namespace Aurora::Audio
