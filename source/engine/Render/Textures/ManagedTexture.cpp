#include "Core/stdheader.h"
#include "Render/Textures/ManagedTexture.h"
#include "Render/Textures/GpuTextureCache.h"
#include "Render/RHI/Renderer.h"

#include <algorithm>

namespace Aurora
{

const char* ManagedTextureStateName(ManagedTextureState state)
{
    switch (state)
    {
    case ManagedTextureState::Empty: return "empty";
    case ManagedTextureState::Pending: return "pending";
    case ManagedTextureState::Ready: return "ready";
    case ManagedTextureState::Failed: return "failed";
    default: return "empty";
    }
}

namespace
{

bool BuildSubresourceInitList(const TextureMipPayload& payload, std::vector<Texture::InitialData>& outSubs)
{
    outSubs.clear();
    if (!payload.IsValid())
        return false;
    const bool compressed = Surface::IsCompressed(payload.format);
    const uint32 blockExtent = Surface::GetBlockExtent(payload.format);
    const uint32 blockBytes = Surface::GetBlockBytes(payload.format);
    outSubs.resize(payload.mipLevels);
    for (uint32 mip = 0; mip < payload.mipLevels; ++mip)
    {
        const uint32 mw = (std::max)(1u, payload.width >> mip);
        const uint32 blocksX = (mw + blockExtent - 1u) / blockExtent;
        outSubs[mip].pixels = payload.mips[mip].data();
        outSubs[mip].size = payload.mips[mip].size();
        outSubs[mip].rowPitch = compressed ? static_cast<uint>(blocksX * blockBytes) : static_cast<uint>(mw * blockBytes);
    }
    return true;
}

} // namespace

// ============================================================================
// ManagedTexture
// ============================================================================

ManagedTexture::~ManagedTexture()
{
    CancelPending();
}

void ManagedTexture::CancelPending()
{
    if (cancelFlag_)
        cancelFlag_->store(true, std::memory_order_relaxed);
    cancelFlag_.reset();
    pendingTask_.reset();
}

void ManagedTexture::Reset()
{
    CancelPending();
    gpuTexture_.reset();
    retainedPayload_ = TextureMipPayload{};
    state_ = ManagedTextureState::Empty;
    lastError_.clear();
    lastBuildMs_ = 0.0;
    estimatedVramBytes_ = 0;
    uncompressedEquivalentBytes_ = 0;
}

void ManagedTexture::Request(std::shared_ptr<ITextureSource> source,
    const TextureTargetSpec& target,
    AsyncBlockCompressor* compressor)
{
    CancelPending();
    lastError_.clear();
    compressor_ = compressor ? compressor : &AsyncBlockCompressor::Global();
    ++generation_;

    if (!source)
    {
        state_ = ManagedTextureState::Failed;
        lastError_ = "ManagedTexture::Request received null texture source.";
        return;
    }

    sourceKind_ = source->Kind();
    cancelFlag_ = std::make_shared<std::atomic<bool>>(false);

    TextureMipPayload preProduced;
    if (source->RequiresMainThreadProduce())
    {
        std::string err;
        if (!source->ProducePayload(preProduced, target, *cancelFlag_, err))
        {
            state_ = ManagedTextureState::Failed;
            lastError_ = err.empty() ? "Main-thread texture source production failed." : err;
            return;
        }
    }

    state_ = ManagedTextureState::Pending;
    pendingTask_ = compressor_->SubmitTexture(std::move(source), target, generation_, cancelFlag_, std::move(preProduced));
}

bool ManagedTexture::UploadPayloadOnMainThread(TextureMipPayload&& payload,
    std::uint64_t uncompressedBytes, std::string& error)
{
    error.clear();
    if (!payload.IsValid())
    {
        error = "Completed texture payload is invalid.";
        return false;
    }

    if (!GRenderDevice)
    {
        // Headless CPU-only path (e.g. CPU unit tests without an active graphics device).
        if (retainCpuPayload_)
            retainedPayload_ = std::move(payload);
        estimatedVramBytes_ = static_cast<std::uint64_t>(
            Surface::ComputeMipChainSize(payload.format, payload.width, payload.height, payload.mipLevels, 1));
        uncompressedEquivalentBytes_ = uncompressedBytes;
        return true;
    }

    std::vector<Texture::InitialData> subs;
    if (!BuildSubresourceInitList(payload, subs))
    {
        error = "Failed preparing texture subresource upload descriptors.";
        return false;
    }

    // Fast path: in-place update when texture is dynamic and matches existing GPU dimensions/format.
    if (dynamicGpuUpdate_ && gpuTexture_ && gpuTexture_->GetType() == Texture::TP_2D)
    {
        const Texture::Desc& cur = gpuTexture_->GetDesc();
        if (cur.bDynamic && cur.nWidth == payload.width && cur.nHeight == payload.height &&
            cur.nFormat == payload.format && cur.nMipLevels == payload.mipLevels)
        {
            bool allUpdated = true;
            for (uint32 mip = 0; mip < payload.mipLevels; ++mip)
            {
                if (!GRenderDevice->UpdateTexture2D(*gpuTexture_, mip, subs[mip]))
                {
                    allUpdated = false;
                    break;
                }
            }
            if (allUpdated)
            {
                estimatedVramBytes_ = GpuTextureCache::EstimateTextureBytes(gpuTexture_.get());
                uncompressedEquivalentBytes_ = uncompressedBytes;
                if (retainCpuPayload_)
                    retainedPayload_ = std::move(payload);
                else
                    retainedPayload_ = TextureMipPayload{};
                return true;
            }
        }
    }

    Texture::Desc desc{};
    desc.nWidth = payload.width;
    desc.nHeight = payload.height;
    desc.nDepth = 1;
    desc.nMipLevels = payload.mipLevels;
    desc.nFormat = payload.format;
    desc.nUsage = Surface::USAGE_DEFAULT;
    desc.bDynamic = dynamicGpuUpdate_ ? 1u : 0u;
    desc.bMultiSample = 0;

    std::unique_ptr<Texture> uploaded;
    if (payload.mipLevels == 1 && !Surface::IsCompressed(payload.format))
        uploaded = GRenderDevice->CreateTexture2D(desc, subs[0]);
    if (!uploaded)
        uploaded = GRenderDevice->CreateTexture2DMips(desc, subs.data(), subs.size(), false);
    if (!uploaded)
    {
        error = "GPU texture upload failed for ManagedTexture.";
        return false;
    }

    gpuTexture_ = std::move(uploaded);
    estimatedVramBytes_ = GpuTextureCache::EstimateTextureBytes(gpuTexture_.get());
    uncompressedEquivalentBytes_ = uncompressedBytes;
    if (retainCpuPayload_)
        retainedPayload_ = std::move(payload);
    else
        retainedPayload_ = TextureMipPayload{};
    return true;
}

bool ManagedTexture::PollUpload()
{
    if (!pendingTask_ || !pendingTask_->IsFinished())
        return false;

    auto task = std::move(pendingTask_);
    if (task->generation != generation_)
        return false;

    lastBuildMs_ = task->elapsedMs;
    const AsyncTaskStatus st = task->status.load(std::memory_order_acquire);
    if (st == AsyncTaskStatus::Cancelled)
        return false;
    if (st != AsyncTaskStatus::Ready)
    {
        state_ = ManagedTextureState::Failed;
        lastError_ = task->error.empty() ? "Async texture preparation failed." : task->error;
        return false;
    }

    std::string uploadErr;
    if (!UploadPayloadOnMainThread(std::move(task->payload), task->uncompressedEquivalentBytes, uploadErr))
    {
        state_ = ManagedTextureState::Failed;
        lastError_ = uploadErr;
        return false;
    }

    lastError_.clear();
    state_ = ManagedTextureState::Ready;
    return true;
}

bool ManagedTexture::WaitReady(std::string& error)
{
    error.clear();
    if (pendingTask_ && compressor_)
    {
        compressor_->Wait(pendingTask_);
        PollUpload();
    }
    if (state_ == ManagedTextureState::Ready)
        return true;
    error = lastError_.empty() ? "ManagedTexture is not ready." : lastError_;
    return false;
}

// ============================================================================
// ManagedTextureArray
// ============================================================================

ManagedTextureArray::~ManagedTextureArray()
{
    CancelPending();
}

void ManagedTextureArray::CancelPending()
{
    if (cancelFlag_)
        cancelFlag_->store(true, std::memory_order_relaxed);
    cancelFlag_.reset();
    pendingTask_.reset();
}

void ManagedTextureArray::Reset()
{
    CancelPending();
    gpuTexture_.reset();
    state_ = ManagedTextureState::Empty;
    layerCount_ = 0;
    lastError_.clear();
    lastBuildMs_ = 0.0;
    estimatedVramBytes_ = 0;
    uncompressedEquivalentBytes_ = 0;
}

void ManagedTextureArray::Request(std::vector<std::shared_ptr<ITextureSource>> slices,
    const TextureTargetSpec& target,
    AsyncBlockCompressor* compressor)
{
    CancelPending();
    lastError_.clear();
    compressor_ = compressor ? compressor : &AsyncBlockCompressor::Global();
    ++generation_;
    layerCount_ = static_cast<uint32>(slices.size());

    if (slices.empty())
    {
        state_ = ManagedTextureState::Failed;
        lastError_ = "ManagedTextureArray::Request received empty slice list.";
        return;
    }

    cancelFlag_ = std::make_shared<std::atomic<bool>>(false);
    std::vector<TextureMipPayload> preProduced(slices.size());
    for (size_t i = 0; i < slices.size(); ++i)
    {
        if (!slices[i])
        {
            state_ = ManagedTextureState::Failed;
            lastError_ = "ManagedTextureArray::Request slice " + std::to_string(i) + " is null.";
            return;
        }
        if (slices[i]->RequiresMainThreadProduce())
        {
            std::string err;
            if (!slices[i]->ProducePayload(preProduced[i], target, *cancelFlag_, err))
            {
                state_ = ManagedTextureState::Failed;
                lastError_ = "Slice " + std::to_string(i) + ": " + err;
                return;
            }
        }
    }

    state_ = ManagedTextureState::Pending;
    pendingTask_ = compressor_->SubmitTextureArray(std::move(slices), target, generation_,
        cancelFlag_, std::move(preProduced));
}

bool ManagedTextureArray::UploadArrayOnMainThread(AsyncTextureArrayTask& task, std::string& error)
{
    error.clear();
    if (task.slices.empty() || task.width == 0 || task.height == 0 || task.mipLevels == 0)
    {
        error = "Completed Texture2DArray payload is invalid.";
        return false;
    }

    if (!GRenderDevice)
    {
        estimatedVramBytes_ = static_cast<std::uint64_t>(
            Surface::ComputeMipChainSize(task.format, task.width, task.height, task.mipLevels, task.layerCount));
        uncompressedEquivalentBytes_ = task.uncompressedEquivalentBytes;
        return true;
    }

    const bool compressed = Surface::IsCompressed(task.format);
    const uint32 blockExtent = Surface::GetBlockExtent(task.format);
    const uint32 blockBytes = Surface::GetBlockBytes(task.format);

    const size_t totalSubs = static_cast<size_t>(task.layerCount) * task.mipLevels;
    std::vector<Texture::InitialData> subs(totalSubs);
    for (uint32 layer = 0; layer < task.layerCount; ++layer)
    {
        const auto& slice = task.slices[layer];
        if (slice.mips.size() < task.mipLevels)
        {
            error = "Texture2DArray slice mip count mismatch.";
            return false;
        }
        for (uint32 mip = 0; mip < task.mipLevels; ++mip)
        {
            const size_t idx = static_cast<size_t>(layer) * task.mipLevels + mip;
            const uint32 mw = (std::max)(1u, task.width >> mip);
            const uint32 blocksX = (mw + blockExtent - 1u) / blockExtent;
            subs[idx].pixels = slice.mips[mip].data();
            subs[idx].size = slice.mips[mip].size();
            subs[idx].rowPitch = compressed ? static_cast<uint>(blocksX * blockBytes) : static_cast<uint>(mw * blockBytes);
        }
    }

    Texture::Desc desc{};
    desc.nWidth = task.width;
    desc.nHeight = task.height;
    desc.nDepth = task.layerCount;
    desc.nMipLevels = task.mipLevels;
    desc.nFormat = task.format;
    desc.nUsage = Surface::USAGE_DEFAULT;
    desc.bDynamic = 0;
    desc.bMultiSample = 0;

    std::unique_ptr<Texture> uploaded = GRenderDevice->CreateTexture2DArray(desc, subs.data(), subs.size());
    if (!uploaded)
    {
        error = "GPU Texture2DArray upload failed.";
        return false;
    }

    gpuTexture_ = std::move(uploaded);
    estimatedVramBytes_ = GpuTextureCache::EstimateTextureBytes(gpuTexture_.get());
    uncompressedEquivalentBytes_ = task.uncompressedEquivalentBytes;
    return true;
}

bool ManagedTextureArray::PollUpload()
{
    if (!pendingTask_ || !pendingTask_->IsFinished())
        return false;

    auto task = std::move(pendingTask_);
    if (task->generation != generation_)
        return false;

    lastBuildMs_ = task->elapsedMs;
    const AsyncTaskStatus st = task->status.load(std::memory_order_acquire);
    if (st == AsyncTaskStatus::Cancelled)
        return false;
    if (st != AsyncTaskStatus::Ready)
    {
        state_ = ManagedTextureState::Failed;
        lastError_ = task->error.empty() ? "Async Texture2DArray preparation failed." : task->error;
        return false;
    }

    std::string uploadErr;
    if (!UploadArrayOnMainThread(*task, uploadErr))
    {
        state_ = ManagedTextureState::Failed;
        lastError_ = uploadErr;
        return false;
    }

    lastError_.clear();
    state_ = ManagedTextureState::Ready;
    return true;
}

bool ManagedTextureArray::WaitReady(std::string& error)
{
    error.clear();
    if (pendingTask_ && compressor_)
    {
        compressor_->Wait(pendingTask_);
        PollUpload();
    }
    if (state_ == ManagedTextureState::Ready)
        return true;
    error = lastError_.empty() ? "ManagedTextureArray is not ready." : lastError_;
    return false;
}

} // namespace Aurora
