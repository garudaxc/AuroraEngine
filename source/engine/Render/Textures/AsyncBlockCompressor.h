#pragma once

#include "Resource/TextureSource.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Aurora
{

void RegisterTextureAsyncCVars();

enum class AsyncTaskStatus : std::uint8_t
{
    Pending = 0,
    Running = 1,
    Ready = 2,
    Cancelled = 3,
    Failed = 4,
};

struct AsyncTextureTask
{
    std::atomic<AsyncTaskStatus> status{AsyncTaskStatus::Pending};
    std::shared_ptr<std::atomic<bool>> cancelFlag;
    std::uint64_t generation = 0;

    TextureMipPayload payload;
    std::uint64_t uncompressedEquivalentBytes = 0;
    double elapsedMs = 0.0;
    std::string error;

    std::mutex waitMutex;
    std::condition_variable waitCv;

    bool IsFinished() const
    {
        const AsyncTaskStatus s = status.load(std::memory_order_acquire);
        return s == AsyncTaskStatus::Ready || s == AsyncTaskStatus::Cancelled || s == AsyncTaskStatus::Failed;
    }
};

struct AsyncTextureArrayTask
{
    std::atomic<AsyncTaskStatus> status{AsyncTaskStatus::Pending};
    std::shared_ptr<std::atomic<bool>> cancelFlag;
    std::uint64_t generation = 0;

    uint32 width = 0;
    uint32 height = 0;
    uint32 mipLevels = 0;
    uint32 layerCount = 0;
    Surface::Format format = Surface::FMT_NULL;
    // Slice-major mip payloads: slices[layer].mips[mip]
    std::vector<TextureMipPayload> slices;
    std::uint64_t uncompressedEquivalentBytes = 0;
    double elapsedMs = 0.0;
    std::string error;

    std::mutex waitMutex;
    std::condition_variable waitCv;

    bool IsFinished() const
    {
        const AsyncTaskStatus s = status.load(std::memory_order_acquire);
        return s == AsyncTaskStatus::Ready || s == AsyncTaskStatus::Cancelled || s == AsyncTaskStatus::Failed;
    }
};

struct AsyncCompressorStats
{
    std::uint32_t workerThreads = 0;
    std::uint64_t submittedTasks = 0;
    std::uint64_t completedTasks = 0;
    std::uint64_t cancelledTasks = 0;
    std::uint64_t cacheHits = 0;
    std::uint64_t cacheMisses = 0;
    std::size_t cachedPayloads = 0;
};

// Background worker thread pool that performs CPU texture decoding, procedural payload generation,
// mip generation, and band-parallel hardware block compression (BC1/BC4/BC5/BC7) off the main thread.
class AsyncBlockCompressor
{
public:
    static AsyncBlockCompressor& Global();
    static void EnsureEncodersInitialized();

    // workerCount == 0 reads CVar r.Texture.AsyncWorkerThreads (auto: clamp(hw/2, 1, 4)).
    explicit AsyncBlockCompressor(std::uint32_t workerCount = 0, std::size_t maxCacheEntries = 64);
    ~AsyncBlockCompressor();

    AsyncBlockCompressor(const AsyncBlockCompressor&) = delete;
    AsyncBlockCompressor& operator=(const AsyncBlockCompressor&) = delete;

    // Deterministic synchronous block compression (single-threaded reference & unit-test helper).
    static bool CompressPayloadSync(const TextureMipPayload& src,
        Surface::Format targetFormat,
        TextureMipPayload& outCompressed,
        std::atomic<bool>* cancelFlag,
        std::string& error);

    // Submits a single 2D texture preparation + compression job to background workers.
    // If preProducedPayload is valid, skips source->ProducePayload() and goes straight to normalization/compression.
    std::shared_ptr<AsyncTextureTask> SubmitTexture(
        std::shared_ptr<ITextureSource> source,
        const TextureTargetSpec& target,
        std::uint64_t generation,
        std::shared_ptr<std::atomic<bool>> cancelFlag,
        TextureMipPayload preProducedPayload = {});

    // Submits an N-slice heterogeneous Texture2DArray job; all slices execute concurrently on workers.
    std::shared_ptr<AsyncTextureArrayTask> SubmitTextureArray(
        std::vector<std::shared_ptr<ITextureSource>> slices,
        const TextureTargetSpec& target,
        std::uint64_t generation,
        std::shared_ptr<std::atomic<bool>> cancelFlag,
        std::vector<TextureMipPayload> preProducedSlices = {});

    // Blocks until the specified task completes (cooperatively helps drain queued band jobs to prevent deadlock).
    void Wait(const std::shared_ptr<AsyncTextureTask>& task);
    void Wait(const std::shared_ptr<AsyncTextureArrayTask>& task);

    void ClearCache();
    // Drain accepted work, including any slices and bands it still needs. Later submissions are cancelled.
    void Shutdown();
    AsyncCompressorStats Stats() const;
    std::uint32_t WorkerCount() const { return workerCount_; }

private:
    enum class WorkKind { Request, Slice, Band };
    enum class RunMode { Worker, Help, Dependencies, BandsOnly };

    struct WorkItem
    {
        std::function<void()> fn;
        bool isBand = false;
    };

    void EnsureStarted();
    void WorkerLoop();
    bool RunOneJob(RunMode mode);
    template <typename Task>
    void WaitFor(const std::shared_ptr<Task>& task, RunMode mode);
    bool EnqueueWork(std::function<void()> fn, WorkKind kind);
    std::shared_ptr<AsyncTextureTask> SubmitTextureImpl(
        std::shared_ptr<ITextureSource> source,
        const TextureTargetSpec& target,
        std::uint64_t generation,
        std::shared_ptr<std::atomic<bool>> cancelFlag,
        TextureMipPayload preProducedPayload,
        WorkKind kind);
    bool CompressPayloadParallel(const TextureMipPayload& src,
        Surface::Format targetFormat,
        TextureMipPayload& outCompressed,
        std::atomic<bool>& cancelled,
        std::string& error);

    bool LookupCache(const std::string& key, TextureMipPayload& outPayload);
    void StoreCache(const std::string& key, const TextureMipPayload& payload);

    std::uint32_t requestedWorkers_ = 0;
    std::atomic<std::uint32_t> workerCount_{0};
    std::size_t maxCacheEntries_ = 64;

    mutable std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<WorkItem> bandQueue_;
    std::deque<WorkItem> sliceQueue_;
    std::deque<WorkItem> taskQueue_;
    std::vector<std::thread> workers_;
    std::once_flag shutdownOnce_;
    std::size_t activeTasks_ = 0;
    bool started_ = false;
    bool stopping_ = false;

    mutable std::mutex cacheMutex_;
    std::list<std::pair<std::string, TextureMipPayload>> cacheLru_;
    std::unordered_map<std::string, std::list<std::pair<std::string, TextureMipPayload>>::iterator> cacheIndex_;

    std::atomic<std::uint64_t> submittedTasks_{0};
    std::atomic<std::uint64_t> completedTasks_{0};
    std::atomic<std::uint64_t> cancelledTasks_{0};
    std::atomic<std::uint64_t> cacheHits_{0};
    std::atomic<std::uint64_t> cacheMisses_{0};
};

} // namespace Aurora
