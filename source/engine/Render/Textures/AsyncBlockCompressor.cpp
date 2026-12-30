#include "Core/stdheader.h"
#include "Render/Textures/AsyncBlockCompressor.h"
#include "Core/CmdSystem.h"
#include "bc7enc_rdo/bc7enc.h"
#include "bc7enc_rdo/rgbcx.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <sstream>

namespace Aurora
{
namespace
{

struct TextureAsyncCVars
{
    CVar<int> workerThreads{"r.Texture.AsyncWorkerThreads", 0, CVarFlags::Engine,
        CVarRange<int>{0, 16},
        "Background worker thread count for async texture decode and block compression (0 = auto 1..4)."};
};

TextureAsyncCVars& GetTextureAsyncCVars()
{
    static TextureAsyncCVars vars;
    return vars;
}

std::once_flag gBlockEncodersInitOnce;

constexpr uint32 kBandHeight = 64u; // 16 block rows per parallel band

bool IsSupportedBlockTarget(Surface::Format fmt)
{
    switch (fmt)
    {
    case Surface::FMT_BC1_UNORM:
    case Surface::FMT_BC1_SRGB:
    case Surface::FMT_BC4_UNORM:
    case Surface::FMT_BC5_UNORM:
    case Surface::FMT_BC7_UNORM:
    case Surface::FMT_BC7_SRGB:
        return true;
    default:
        return false;
    }
}

bool IsSrgbBlockFormat(Surface::Format fmt)
{
    return fmt == Surface::FMT_BC1_SRGB || fmt == Surface::FMT_BC7_SRGB;
}

void EncodeMipBand(const uint8_t* srcRgba, uint32 width, uint32 height,
    Surface::Format targetFormat,
    uint32 blockYBegin, uint32 blockYEnd,
    uint8_t* dstBlocks)
{
    const uint32 blocksX = (width + 3u) / 4u;
    const uint32 blockBytes = Surface::GetBlockBytes(targetFormat);

    bc7enc_compress_block_params bc7Params{};
    if (targetFormat == Surface::FMT_BC7_UNORM || targetFormat == Surface::FMT_BC7_SRGB)
    {
        bc7enc_compress_block_params_init(&bc7Params);
        bc7Params.m_uber_level = 0;
        bc7Params.m_max_partitions = 16;
        if (IsSrgbBlockFormat(targetFormat))
            bc7enc_compress_block_params_init_perceptual_weights(&bc7Params);
        else
            bc7enc_compress_block_params_init_linear_weights(&bc7Params);
    }

    uint8_t blockPixels[64]{};
    for (uint32 by = blockYBegin; by < blockYEnd; ++by)
    {
        for (uint32 bx = 0; bx < blocksX; ++bx)
        {
            for (uint32 py = 0; py < 4u; ++py)
            {
                const uint32 sy = (std::min)(by * 4u + py, height - 1u);
                for (uint32 px = 0; px < 4u; ++px)
                {
                    const uint32 sx = (std::min)(bx * 4u + px, width - 1u);
                    const uint8_t* sp = srcRgba + (static_cast<size_t>(sy) * width + sx) * 4u;
                    uint8_t* dp = blockPixels + (py * 4u + px) * 4u;
                    dp[0] = sp[0];
                    dp[1] = sp[1];
                    dp[2] = sp[2];
                    dp[3] = sp[3];
                }
            }

            uint8_t* dst = dstBlocks + (static_cast<size_t>(by) * blocksX + bx) * blockBytes;
            switch (targetFormat)
            {
            case Surface::FMT_BC1_UNORM:
            case Surface::FMT_BC1_SRGB:
                rgbcx::encode_bc1(10u, dst, blockPixels, true, false);
                break;
            case Surface::FMT_BC4_UNORM:
                rgbcx::encode_bc4(dst, blockPixels, 4u);
                break;
            case Surface::FMT_BC5_UNORM:
                rgbcx::encode_bc5(dst, blockPixels, 0u, 1u, 4u);
                break;
            case Surface::FMT_BC7_UNORM:
            case Surface::FMT_BC7_SRGB:
                bc7enc_compress_block(dst, blockPixels, &bc7Params);
                break;
            default:
                break;
            }
        }
    }
}

std::string MakeCompressionCacheKey(const ITextureSource& source, const TextureTargetSpec& target)
{
    const auto key = source.CacheKey();
    if (key.empty())
        return {};
    std::ostringstream oss;
    oss << key
        << "|w=" << target.width
        << "|h=" << target.height
        << "|fmt=" << static_cast<int>(target.targetFormat)
        << "|mip=" << (target.generateMips ? 1 : 0)
        << "|srgb=" << (target.isSrgb ? 1 : 0)
        << "|nrm=" << (target.isNormalMap ? 1 : 0)
        << "|splat=" << (target.isSplatWeights ? 1 : 0)
        << "|fy=" << (target.flipNormalY ? 1 : 0);
    return oss.str();
}

std::uint64_t ComputeUncompressedEquivalentBytes(uint32 w, uint32 h, uint32 mips, Surface::Format fmt, uint32 layers = 1)
{
    if (fmt == Surface::FMT_R16_UNORM)
        return static_cast<std::uint64_t>(Surface::ComputeMipChainSize(Surface::FMT_R16_UNORM, w, h, mips, layers));
    return static_cast<std::uint64_t>(Surface::ComputeMipChainSize(Surface::FMT_R8G8B8A8, w, h, mips, layers));
}

bool NormalizePayloadToTarget(TextureMipPayload& payload,
    const TextureTargetSpec& target,
    std::atomic<bool>& cancelled,
    std::string& error)
{
    if (!payload.IsValid())
    {
        error = "Produced texture payload is invalid.";
        return false;
    }

    const bool srgb = target.isSrgb ||
        target.targetFormat == Surface::FMT_R8G8B8A8_SRGB ||
        target.targetFormat == Surface::FMT_BC7_SRGB ||
        target.targetFormat == Surface::FMT_BC1_SRGB;

    const uint32 dstW = target.width > 0 ? target.width : payload.width;
    const uint32 dstH = target.height > 0 ? target.height : payload.height;

    if (payload.format == Surface::FMT_R16_UNORM)
    {
        if (payload.width != dstW || payload.height != dstH)
        {
            std::vector<uint16_t> resized;
            ResizeR16UnormBilinear(reinterpret_cast<const uint16_t*>(payload.mips[0].data()),
                payload.width, payload.height, dstW, dstH, resized);
            payload.width = dstW;
            payload.height = dstH;
            payload.mipLevels = 1;
            payload.mips.resize(1);
            payload.mips[0].resize(resized.size() * 2u);
            std::memcpy(payload.mips[0].data(), resized.data(), payload.mips[0].size());
        }
        return true;
    }

    if (Surface::IsCompressed(payload.format))
    {
        // Already compressed; verify dimensions and format match target.
        if (payload.width == dstW && payload.height == dstH &&
            (target.targetFormat == Surface::FMT_NULL || payload.format == target.targetFormat))
        {
            const uint32 wantedMips = target.generateMips ? payload.mipLevels : 1u;
            if (payload.mips.size() > wantedMips)
            {
                payload.mips.resize(wantedMips);
                payload.mipLevels = wantedMips;
            }
            return true;
        }
        error = "Compressed payload dimensions or format do not match target spec.";
        return false;
    }

    if (payload.format != Surface::FMT_R8G8B8A8 && payload.format != Surface::FMT_R8G8B8A8_SRGB)
    {
        error = "Unsupported uncompressed intermediate payload format.";
        return false;
    }

    if (cancelled.load(std::memory_order_relaxed))
    {
        error = "Cancelled.";
        return false;
    }

    bool needRebuildMips = false;
    std::vector<uint8_t> mip0;
    if (payload.width != dstW || payload.height != dstH)
    {
        ResizeRgba8Bilinear(payload.mips[0].data(), payload.width, payload.height,
            dstW, dstH, srgb, target.isNormalMap, target.isSplatWeights, mip0);
        needRebuildMips = true;
    }
    else
    {
        const uint32 expectedMips = target.generateMips ? ComputeMipLevelCount(dstW, dstH) : 1u;
        if (payload.mipLevels != expectedMips)
        {
            mip0 = std::move(payload.mips[0]);
            needRebuildMips = true;
        }
    }

    if (needRebuildMips)
    {
        payload.width = dstW;
        payload.height = dstH;
        payload.format = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
        if (target.generateMips)
        {
            BuildRgba8MipChain(std::move(mip0), dstW, dstH,
                srgb, target.isNormalMap, target.isSplatWeights, payload.mips);
            payload.mipLevels = static_cast<uint32>(payload.mips.size());
        }
        else
        {
            payload.mipLevels = 1;
            payload.mips.clear();
            payload.mips.push_back(std::move(mip0));
        }
    }
    return payload.IsValid();
}

} // namespace

void RegisterTextureAsyncCVars()
{
    (void)GetTextureAsyncCVars();
}

void AsyncBlockCompressor::EnsureEncodersInitialized()
{
    std::call_once(gBlockEncodersInitOnce, []() {
        rgbcx::init(rgbcx::bc1_approx_mode::cBC1Ideal);
        bc7enc_compress_block_init();
    });
}

AsyncBlockCompressor& AsyncBlockCompressor::Global()
{
    static AsyncBlockCompressor instance(0, 64);
    return instance;
}

AsyncBlockCompressor::AsyncBlockCompressor(std::uint32_t workerCount, std::size_t maxCacheEntries)
    : requestedWorkers_(workerCount), maxCacheEntries_(maxCacheEntries)
{
}

AsyncBlockCompressor::~AsyncBlockCompressor()
{
    Shutdown();
}

void AsyncBlockCompressor::EnsureStarted()
{
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (started_ || stopping_)
        return;

    EnsureEncodersInitialized();
    std::uint32_t count = requestedWorkers_;
    if (count == 0)
    {
        const int cvarCount = GetTextureAsyncCVars().workerThreads.Get();
        if (cvarCount > 0)
        {
            count = static_cast<std::uint32_t>(cvarCount);
        }
        else
        {
            const std::uint32_t hw = std::thread::hardware_concurrency();
            count = std::clamp(hw > 1 ? (hw / 2u) : 1u, 1u, 4u);
        }
    }
    workerCount_ = (std::max)(1u, count);
    started_ = true;
    workers_.reserve(workerCount_);
    for (std::uint32_t i = 0; i < workerCount_; ++i)
        workers_.emplace_back([this]() { WorkerLoop(); });
}

void AsyncBlockCompressor::Shutdown()
{
    std::call_once(shutdownOnce_, [this]() {
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            // A band owns a barrier decrement, and a slice may already have a waiter.
            // Close admission only. Existing requests must be able to enqueue their dependencies.
            stopping_ = true;
        }
        queueCv_.notify_all();
        for (auto& t : workers_)
            t.join();
        workers_.clear();
        ClearCache();
    });
}

bool AsyncBlockCompressor::EnqueueWork(std::function<void()> fn, WorkKind kind)
{
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (stopping_ && kind == WorkKind::Request)
            return false;
        if (kind == WorkKind::Band)
            bandQueue_.push_back({std::move(fn), true});
        else if (kind == WorkKind::Slice)
            sliceQueue_.push_back({std::move(fn), false});
        else
            taskQueue_.push_back({std::move(fn), false});
    }
    queueCv_.notify_one();
    return true;
}

bool AsyncBlockCompressor::RunOneJob(RunMode mode)
{
    WorkItem item;
    {
        std::unique_lock<std::mutex> lock(queueMutex_);
        if (mode == RunMode::Worker)
        {
            queueCv_.wait(lock, [this]() {
                return !bandQueue_.empty() || !sliceQueue_.empty() || !taskQueue_.empty() ||
                    (stopping_ && activeTasks_ == 0);
            });
        }
        if (!bandQueue_.empty())
        {
            item = std::move(bandQueue_.front());
            bandQueue_.pop_front();
        }
        else
        {
            // An array waiting for its slices must not recursively start unrelated arrays.
            if (mode == RunMode::BandsOnly || (mode == RunMode::Dependencies && sliceQueue_.empty()))
                return false;
            auto& queue = sliceQueue_.empty() ? taskQueue_ : sliceQueue_;
            if (queue.empty())
                return false;
            item = std::move(queue.front());
            queue.pop_front();
            // Wait() also executes tasks. Shutdown must cover these helpers as well as workers.
            ++activeTasks_;
        }
    }
    item.fn();
    if (!item.isBand)
    {
        // Each parent waits for its band barrier before returning.
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (--activeTasks_ == 0 && stopping_)
            queueCv_.notify_all();
    }
    return true;
}

void AsyncBlockCompressor::WorkerLoop()
{
    while (RunOneJob(RunMode::Worker)) {}
}

bool AsyncBlockCompressor::CompressPayloadSync(const TextureMipPayload& src,
    Surface::Format targetFormat,
    TextureMipPayload& outCompressed,
    std::atomic<bool>* cancelFlag,
    std::string& error)
{
    error.clear();
    outCompressed = TextureMipPayload{};
    if (!src.IsValid())
    {
        error = "Source payload is invalid.";
        return false;
    }

    if (targetFormat == Surface::FMT_NULL || src.format == targetFormat || !Surface::IsCompressed(targetFormat))
    {
        if (src.format == targetFormat || targetFormat == Surface::FMT_NULL)
        {
            outCompressed = src;
            return true;
        }
        if ((src.format == Surface::FMT_R8G8B8A8 || src.format == Surface::FMT_R8G8B8A8_SRGB) &&
            (targetFormat == Surface::FMT_R8G8B8A8 || targetFormat == Surface::FMT_R8G8B8A8_SRGB))
        {
            outCompressed = src;
            outCompressed.format = targetFormat;
            return true;
        }
        error = "Unsupported uncompressed target format conversion.";
        return false;
    }

    if (!IsSupportedBlockTarget(targetFormat))
    {
        error = "Unsupported runtime block compression format.";
        return false;
    }
    if (src.format != Surface::FMT_R8G8B8A8 && src.format != Surface::FMT_R8G8B8A8_SRGB)
    {
        error = "Block compression expects RGBA8 source payload.";
        return false;
    }

    EnsureEncodersInitialized();
    outCompressed.width = src.width;
    outCompressed.height = src.height;
    outCompressed.mipLevels = src.mipLevels;
    outCompressed.format = targetFormat;
    outCompressed.mips.resize(src.mipLevels);

    const uint32 blockBytes = Surface::GetBlockBytes(targetFormat);
    for (uint32 mip = 0; mip < src.mipLevels; ++mip)
    {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
        {
            error = "Cancelled.";
            return false;
        }
        const uint32 mw = (std::max)(1u, src.width >> mip);
        const uint32 mh = (std::max)(1u, src.height >> mip);
        const uint32 blocksX = (mw + 3u) / 4u;
        const uint32 blocksY = (mh + 3u) / 4u;
        outCompressed.mips[mip].resize(static_cast<size_t>(blocksX) * blocksY * blockBytes);

        const uint32 bandBlocksY = kBandHeight / 4u;
        for (uint32 by = 0; by < blocksY; by += bandBlocksY)
        {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
            {
                error = "Cancelled.";
                return false;
            }
            const uint32 byEnd = (std::min)(blocksY, by + bandBlocksY);
            EncodeMipBand(src.mips[mip].data(), mw, mh, targetFormat, by, byEnd, outCompressed.mips[mip].data());
        }
    }
    return outCompressed.IsValid();
}

bool AsyncBlockCompressor::CompressPayloadParallel(const TextureMipPayload& src,
    Surface::Format targetFormat,
    TextureMipPayload& outCompressed,
    std::atomic<bool>& cancelled,
    std::string& error)
{
    if (workerCount_ <= 1 || !Surface::IsCompressed(targetFormat) || src.format == targetFormat ||
        targetFormat == Surface::FMT_NULL || src.height < kBandHeight)
    {
        return CompressPayloadSync(src, targetFormat, outCompressed, &cancelled, error);
    }

    error.clear();
    outCompressed = TextureMipPayload{};
    if (!src.IsValid() || !IsSupportedBlockTarget(targetFormat) ||
        (src.format != Surface::FMT_R8G8B8A8 && src.format != Surface::FMT_R8G8B8A8_SRGB))
    {
        return CompressPayloadSync(src, targetFormat, outCompressed, &cancelled, error);
    }

    EnsureEncodersInitialized();
    outCompressed.width = src.width;
    outCompressed.height = src.height;
    outCompressed.mipLevels = src.mipLevels;
    outCompressed.format = targetFormat;
    outCompressed.mips.resize(src.mipLevels);

    const uint32 blockBytes = Surface::GetBlockBytes(targetFormat);
    const uint32 bandBlocksY = kBandHeight / 4u;

    struct BandBarrier
    {
        std::atomic<int> remaining{0};
        std::mutex mutex;
        std::condition_variable cv;
    };
    auto barrier = std::make_shared<BandBarrier>();

    struct BandJobDesc
    {
        uint32 mip = 0;
        uint32 mw = 0;
        uint32 mh = 0;
        uint32 byBegin = 0;
        uint32 byEnd = 0;
    };
    std::vector<BandJobDesc> parallelBands;

    for (uint32 mip = 0; mip < src.mipLevels; ++mip)
    {
        const uint32 mw = (std::max)(1u, src.width >> mip);
        const uint32 mh = (std::max)(1u, src.height >> mip);
        const uint32 blocksX = (mw + 3u) / 4u;
        const uint32 blocksY = (mh + 3u) / 4u;
        outCompressed.mips[mip].resize(static_cast<size_t>(blocksX) * blocksY * blockBytes);

        if (mh >= kBandHeight && blocksY > bandBlocksY)
        {
            for (uint32 by = 0; by < blocksY; by += bandBlocksY)
                parallelBands.push_back({mip, mw, mh, by, (std::min)(blocksY, by + bandBlocksY)});
        }
    }

    // Dispatch large mip bands across worker pool; run tiny tail mips inline on current worker.
    if (!parallelBands.empty())
    {
        barrier->remaining.store(static_cast<int>(parallelBands.size()), std::memory_order_release);
        for (const auto& band : parallelBands)
        {
            const uint8_t* srcPtr = src.mips[band.mip].data();
            uint8_t* dstPtr = outCompressed.mips[band.mip].data();
            EnqueueWork([srcPtr, dstPtr, band, targetFormat, &cancelled, barrier]() {
                if (!cancelled.load(std::memory_order_relaxed))
                    EncodeMipBand(srcPtr, band.mw, band.mh, targetFormat, band.byBegin, band.byEnd, dstPtr);
                if (barrier->remaining.fetch_sub(1, std::memory_order_acq_rel) == 1)
                {
                    std::lock_guard<std::mutex> lock(barrier->mutex);
                    barrier->cv.notify_all();
                }
            }, WorkKind::Band);
        }
    }

    // Encode small mips inline while other workers chew on large bands.
    for (uint32 mip = 0; mip < src.mipLevels; ++mip)
    {
        const uint32 mw = (std::max)(1u, src.width >> mip);
        const uint32 mh = (std::max)(1u, src.height >> mip);
        const uint32 blocksY = (mh + 3u) / 4u;
        if (mh >= kBandHeight && blocksY > bandBlocksY)
            continue;
        if (cancelled.load(std::memory_order_relaxed))
            break;
        EncodeMipBand(src.mips[mip].data(), mw, mh, targetFormat, 0, blocksY, outCompressed.mips[mip].data());
    }

    // Cooperatively drain band jobs while waiting so the pool can never deadlock regardless of thread count.
    while (barrier->remaining.load(std::memory_order_acquire) > 0)
    {
        if (!RunOneJob(RunMode::BandsOnly))
        {
            std::unique_lock<std::mutex> lock(barrier->mutex);
            barrier->cv.wait_for(lock, std::chrono::milliseconds(1), [&]() {
                return barrier->remaining.load(std::memory_order_acquire) <= 0;
            });
        }
    }

    if (cancelled.load(std::memory_order_relaxed))
    {
        error = "Cancelled.";
        return false;
    }
    return outCompressed.IsValid();
}

bool AsyncBlockCompressor::LookupCache(const std::string& key, TextureMipPayload& outPayload)
{
    if (key.empty() || maxCacheEntries_ == 0)
        return false;
    std::lock_guard<std::mutex> lock(cacheMutex_);
    const auto it = cacheIndex_.find(key);
    if (it == cacheIndex_.end())
        return false;
    cacheLru_.splice(cacheLru_.begin(), cacheLru_, it->second);
    outPayload = it->second->second;
    cacheHits_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void AsyncBlockCompressor::StoreCache(const std::string& key, const TextureMipPayload& payload)
{
    if (key.empty() || maxCacheEntries_ == 0 || !payload.IsValid())
        return;
    std::lock_guard<std::mutex> lock(cacheMutex_);
    if (const auto it = cacheIndex_.find(key); it != cacheIndex_.end())
    {
        it->second->second = payload;
        cacheLru_.splice(cacheLru_.begin(), cacheLru_, it->second);
        return;
    }
    cacheLru_.emplace_front(key, payload);
    cacheIndex_[key] = cacheLru_.begin();
    while (cacheLru_.size() > maxCacheEntries_)
    {
        cacheIndex_.erase(cacheLru_.back().first);
        cacheLru_.pop_back();
    }
}

void AsyncBlockCompressor::ClearCache()
{
    std::lock_guard<std::mutex> lock(cacheMutex_);
    cacheIndex_.clear();
    cacheLru_.clear();
}

std::shared_ptr<AsyncTextureTask> AsyncBlockCompressor::SubmitTexture(
    std::shared_ptr<ITextureSource> source,
    const TextureTargetSpec& target,
    std::uint64_t generation,
    std::shared_ptr<std::atomic<bool>> cancelFlag,
    TextureMipPayload preProducedPayload)
{
    EnsureStarted();
    return SubmitTextureImpl(std::move(source), target, generation, std::move(cancelFlag),
        std::move(preProducedPayload), WorkKind::Request);
}

std::shared_ptr<AsyncTextureTask> AsyncBlockCompressor::SubmitTextureImpl(
    std::shared_ptr<ITextureSource> source,
    const TextureTargetSpec& target,
    std::uint64_t generation,
    std::shared_ptr<std::atomic<bool>> cancelFlag,
    TextureMipPayload preProducedPayload,
    WorkKind kind)
{
    auto task = std::make_shared<AsyncTextureTask>();
    task->generation = generation;
    task->cancelFlag = cancelFlag ? std::move(cancelFlag) : std::make_shared<std::atomic<bool>>(false);
    submittedTasks_.fetch_add(1, std::memory_order_relaxed);

    auto prePtr = std::make_shared<TextureMipPayload>(std::move(preProducedPayload));
    const bool queued = EnqueueWork([this, task, source = std::move(source), target, prePtr]() {
        const auto startTime = std::chrono::steady_clock::now();
        auto finish = [&](AsyncTaskStatus finalStatus) {
            const auto endTime = std::chrono::steady_clock::now();
            task->elapsedMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();
            if (finalStatus == AsyncTaskStatus::Ready)
                completedTasks_.fetch_add(1, std::memory_order_relaxed);
            else if (finalStatus == AsyncTaskStatus::Cancelled)
                cancelledTasks_.fetch_add(1, std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lock(task->waitMutex);
                task->status.store(finalStatus, std::memory_order_release);
            }
            task->waitCv.notify_all();
        };

        if (task->cancelFlag->load(std::memory_order_relaxed))
        {
            task->error = "Cancelled.";
            finish(AsyncTaskStatus::Cancelled);
            return;
        }
        task->status.store(AsyncTaskStatus::Running, std::memory_order_release);

        if (!source && !prePtr->IsValid())
        {
            task->error = "No texture source or pre-produced payload provided.";
            finish(AsyncTaskStatus::Failed);
            return;
        }

        const std::string cacheKey = source ? MakeCompressionCacheKey(*source, target) : std::string{};
        if (!cacheKey.empty() && LookupCache(cacheKey, task->payload))
        {
            task->uncompressedEquivalentBytes = ComputeUncompressedEquivalentBytes(
                task->payload.width, task->payload.height, task->payload.mipLevels, task->payload.format);
            finish(AsyncTaskStatus::Ready);
            return;
        }
        if (!cacheKey.empty())
            cacheMisses_.fetch_add(1, std::memory_order_relaxed);

        TextureMipPayload rawPayload;
        if (prePtr->IsValid())
        {
            rawPayload = std::move(*prePtr);
        }
        else if (!source->ProducePayload(rawPayload, target, *task->cancelFlag, task->error))
        {
            finish(task->cancelFlag->load(std::memory_order_relaxed) ? AsyncTaskStatus::Cancelled : AsyncTaskStatus::Failed);
            return;
        }

        if (!NormalizePayloadToTarget(rawPayload, target, *task->cancelFlag, task->error))
        {
            finish(task->cancelFlag->load(std::memory_order_relaxed) ? AsyncTaskStatus::Cancelled : AsyncTaskStatus::Failed);
            return;
        }

        const Surface::Format finalFormat = target.targetFormat == Surface::FMT_NULL ? rawPayload.format : target.targetFormat;
        if (!CompressPayloadParallel(rawPayload, finalFormat, task->payload, *task->cancelFlag, task->error))
        {
            finish(task->cancelFlag->load(std::memory_order_relaxed) ? AsyncTaskStatus::Cancelled : AsyncTaskStatus::Failed);
            return;
        }

        task->uncompressedEquivalentBytes = ComputeUncompressedEquivalentBytes(
            task->payload.width, task->payload.height, task->payload.mipLevels, task->payload.format);
        if (!cacheKey.empty())
            StoreCache(cacheKey, task->payload);
        finish(AsyncTaskStatus::Ready);
    }, kind);
    if (!queued)
    {
        task->error = "Compressor shut down.";
        task->status.store(AsyncTaskStatus::Cancelled, std::memory_order_release);
        cancelledTasks_.fetch_add(1, std::memory_order_relaxed);
    }

    return task;
}

std::shared_ptr<AsyncTextureArrayTask> AsyncBlockCompressor::SubmitTextureArray(
    std::vector<std::shared_ptr<ITextureSource>> slices,
    const TextureTargetSpec& target,
    std::uint64_t generation,
    std::shared_ptr<std::atomic<bool>> cancelFlag,
    std::vector<TextureMipPayload> preProducedSlices)
{
    EnsureStarted();
    auto arrayTask = std::make_shared<AsyncTextureArrayTask>();
    arrayTask->generation = generation;
    arrayTask->cancelFlag = cancelFlag ? std::move(cancelFlag) : std::make_shared<std::atomic<bool>>(false);
    arrayTask->layerCount = static_cast<uint32>(slices.size());
    submittedTasks_.fetch_add(1, std::memory_order_relaxed);

    if (slices.empty())
    {
        arrayTask->error = "Texture2DArray request must contain at least one slice.";
        arrayTask->status.store(AsyncTaskStatus::Failed, std::memory_order_release);
        return arrayTask;
    }

    auto preVecPtr = std::make_shared<std::vector<TextureMipPayload>>(std::move(preProducedSlices));
    const bool queued = EnqueueWork([this, arrayTask, slices = std::move(slices), target, preVecPtr]() {
        const auto startTime = std::chrono::steady_clock::now();
        auto finish = [&](AsyncTaskStatus finalStatus) {
            const auto endTime = std::chrono::steady_clock::now();
            arrayTask->elapsedMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();
            if (finalStatus == AsyncTaskStatus::Ready)
                completedTasks_.fetch_add(1, std::memory_order_relaxed);
            else if (finalStatus == AsyncTaskStatus::Cancelled)
                cancelledTasks_.fetch_add(1, std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lock(arrayTask->waitMutex);
                arrayTask->status.store(finalStatus, std::memory_order_release);
            }
            arrayTask->waitCv.notify_all();
        };

        if (arrayTask->cancelFlag->load(std::memory_order_relaxed))
        {
            arrayTask->error = "Cancelled.";
            finish(AsyncTaskStatus::Cancelled);
            return;
        }
        arrayTask->status.store(AsyncTaskStatus::Running, std::memory_order_release);

        // Enforce uniform dimensions across all array slices.
        TextureTargetSpec uniformTarget = target;
        if (uniformTarget.width == 0) uniformTarget.width = 256;
        if (uniformTarget.height == 0) uniformTarget.height = 256;

        std::vector<std::shared_ptr<AsyncTextureTask>> sliceTasks;
        sliceTasks.reserve(slices.size());
        for (size_t i = 0; i < slices.size(); ++i)
        {
            TextureMipPayload pre;
            if (i < preVecPtr->size() && (*preVecPtr)[i].IsValid())
                pre = std::move((*preVecPtr)[i]);
            sliceTasks.push_back(SubmitTextureImpl(slices[i], uniformTarget, arrayTask->generation,
                arrayTask->cancelFlag, std::move(pre), WorkKind::Slice));
        }

        arrayTask->slices.resize(slices.size());
        for (size_t i = 0; i < sliceTasks.size(); ++i)
        {
            WaitFor(sliceTasks[i], RunMode::Dependencies);
            const AsyncTaskStatus st = sliceTasks[i]->status.load(std::memory_order_acquire);
            if (st != AsyncTaskStatus::Ready)
            {
                arrayTask->error = "Slice " + std::to_string(i) + ": " + sliceTasks[i]->error;
                finish(st == AsyncTaskStatus::Cancelled ? AsyncTaskStatus::Cancelled : AsyncTaskStatus::Failed);
                return;
            }
            arrayTask->slices[i] = std::move(sliceTasks[i]->payload);
        }

        const auto& first = arrayTask->slices.front();
        uint32 commonMips = first.mipLevels;
        for (size_t i = 1; i < arrayTask->slices.size(); ++i)
        {
            const auto& s = arrayTask->slices[i];
            if (s.width != first.width || s.height != first.height || s.format != first.format)
            {
                arrayTask->error = "Texture2DArray slice dimensions or format mismatch at slice " + std::to_string(i);
                finish(AsyncTaskStatus::Failed);
                return;
            }
            commonMips = (std::min)(commonMips, s.mipLevels);
        }
        if (commonMips == 0)
        {
            arrayTask->error = "Texture2DArray produced zero mip levels.";
            finish(AsyncTaskStatus::Failed);
            return;
        }
        for (auto& s : arrayTask->slices)
        {
            if (s.mipLevels > commonMips)
            {
                s.mips.resize(commonMips);
                s.mipLevels = commonMips;
            }
        }

        arrayTask->width = first.width;
        arrayTask->height = first.height;
        arrayTask->mipLevels = commonMips;
        arrayTask->format = first.format;
        arrayTask->uncompressedEquivalentBytes = ComputeUncompressedEquivalentBytes(
            arrayTask->width, arrayTask->height, arrayTask->mipLevels, arrayTask->format, arrayTask->layerCount);
        finish(AsyncTaskStatus::Ready);
    }, WorkKind::Request);
    if (!queued)
    {
        arrayTask->error = "Compressor shut down.";
        arrayTask->status.store(AsyncTaskStatus::Cancelled, std::memory_order_release);
        cancelledTasks_.fetch_add(1, std::memory_order_relaxed);
    }

    return arrayTask;
}

template <typename Task>
void AsyncBlockCompressor::WaitFor(const std::shared_ptr<Task>& task, RunMode mode)
{
    if (!task)
        return;
    while (!task->IsFinished())
    {
        if (!RunOneJob(mode))
        {
            std::unique_lock<std::mutex> lock(task->waitMutex);
            task->waitCv.wait_for(lock, std::chrono::milliseconds(1), [&]() { return task->IsFinished(); });
        }
    }
}

void AsyncBlockCompressor::Wait(const std::shared_ptr<AsyncTextureTask>& task)
{
    WaitFor(task, RunMode::Help);
}

void AsyncBlockCompressor::Wait(const std::shared_ptr<AsyncTextureArrayTask>& task)
{
    WaitFor(task, RunMode::Help);
}

AsyncCompressorStats AsyncBlockCompressor::Stats() const
{
    AsyncCompressorStats stats;
    stats.workerThreads = workerCount_;
    stats.submittedTasks = submittedTasks_.load(std::memory_order_relaxed);
    stats.completedTasks = completedTasks_.load(std::memory_order_relaxed);
    stats.cancelledTasks = cancelledTasks_.load(std::memory_order_relaxed);
    stats.cacheHits = cacheHits_.load(std::memory_order_relaxed);
    stats.cacheMisses = cacheMisses_.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        stats.cachedPayloads = cacheLru_.size();
    }
    return stats;
}

} // namespace Aurora
