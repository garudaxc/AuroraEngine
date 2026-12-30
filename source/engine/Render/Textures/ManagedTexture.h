#pragma once

#include "Render/Textures/AsyncBlockCompressor.h"
#include "Resource/Texture.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

enum class ManagedTextureState : std::uint8_t
{
    Empty = 0,
    Pending = 1,
    Ready = 2,
    Failed = 3,
};

const char* ManagedTextureStateName(ManagedTextureState state);

// Render-side managed 2D texture unifying external files, catalog KTX2 assets, and runtime procedural generation.
// Background decoding and BC1/BC4/BC5/BC7 compression run on AsyncBlockCompressor worker threads;
// main thread invokes PollUpload() to atomically swap GPU textures without blocking frames.
class ManagedTexture
{
public:
    ManagedTexture() = default;
    ~ManagedTexture();

    ManagedTexture(const ManagedTexture&) = delete;
    ManagedTexture& operator=(const ManagedTexture&) = delete;

    // Optional fallback texture returned by ActiveTexture() before async upload finishes or on failure.
    void SetFallbackTexture(Texture* fallback) { fallbackTexture_ = fallback; }
    // Keep CPU copy after upload (e.g., for terrain heightmap shared with physics).
    void SetRetainCpuPayload(bool retain) { retainCpuPayload_ = retain; }
    // Create GPU texture with bDynamic=1 so subsequent matching-size updates use UpdateTexture2D in place.
    void SetDynamicGpuUpdate(bool dynamicUpdate) { dynamicGpuUpdate_ = dynamicUpdate; }

    void Request(std::shared_ptr<ITextureSource> source,
        const TextureTargetSpec& target,
        AsyncBlockCompressor* compressor = nullptr);

    // Main-thread poll: returns true if a newly completed GPU upload happened this call.
    bool PollUpload();
    // Deterministic synchronous path (Headless / tests / Agent flush).
    bool WaitReady(std::string& error);
    void CancelPending();
    void Reset();

    Texture* ActiveTexture() const { return gpuTexture_ ? gpuTexture_.get() : fallbackTexture_; }
    Texture* OwnedTexture() const { return gpuTexture_.get(); }
    ManagedTextureState State() const { return state_; }
    TextureSourceKind SourceKind() const { return sourceKind_; }
    const std::string& LastError() const { return lastError_; }
    double LastBuildMs() const { return lastBuildMs_; }
    std::uint64_t EstimatedVramBytes() const { return estimatedVramBytes_; }
    std::uint64_t UncompressedEquivalentBytes() const { return uncompressedEquivalentBytes_; }
    const TextureMipPayload* RetainedCpuPayload() const { return retainedPayload_.IsValid() ? &retainedPayload_ : nullptr; }

private:
    bool UploadPayloadOnMainThread(TextureMipPayload&& payload, std::uint64_t uncompressedBytes, std::string& error);

    AsyncBlockCompressor* compressor_ = nullptr;
    std::shared_ptr<AsyncTextureTask> pendingTask_;
    std::shared_ptr<std::atomic<bool>> cancelFlag_;
    std::uint64_t generation_ = 0;

    std::unique_ptr<Texture> gpuTexture_;
    Texture* fallbackTexture_ = nullptr;
    TextureMipPayload retainedPayload_;
    bool retainCpuPayload_ = false;
    bool dynamicGpuUpdate_ = false;

    ManagedTextureState state_ = ManagedTextureState::Empty;
    TextureSourceKind sourceKind_ = TextureSourceKind::Constant;
    std::string lastError_;
    double lastBuildMs_ = 0.0;
    std::uint64_t estimatedVramBytes_ = 0;
    std::uint64_t uncompressedEquivalentBytes_ = 0;
};

// Render-side managed Texture2DArray supporting heterogeneous per-slice ITextureSources
// (e.g., slice 0 catalog KTX2 + slice 1 external PNG + slice 2 procedural TextureGen + slice 3 constant).
class ManagedTextureArray
{
public:
    ManagedTextureArray() = default;
    ~ManagedTextureArray();

    ManagedTextureArray(const ManagedTextureArray&) = delete;
    ManagedTextureArray& operator=(const ManagedTextureArray&) = delete;

    void SetFallbackTexture(Texture* fallback) { fallbackTexture_ = fallback; }

    void Request(std::vector<std::shared_ptr<ITextureSource>> slices,
        const TextureTargetSpec& target,
        AsyncBlockCompressor* compressor = nullptr);

    bool PollUpload();
    bool WaitReady(std::string& error);
    void CancelPending();
    void Reset();

    Texture* ActiveTexture() const { return gpuTexture_ ? gpuTexture_.get() : fallbackTexture_; }
    Texture* OwnedTexture() const { return gpuTexture_.get(); }
    ManagedTextureState State() const { return state_; }
    uint32 LayerCount() const { return layerCount_; }
    const std::string& LastError() const { return lastError_; }
    double LastBuildMs() const { return lastBuildMs_; }
    std::uint64_t EstimatedVramBytes() const { return estimatedVramBytes_; }
    std::uint64_t UncompressedEquivalentBytes() const { return uncompressedEquivalentBytes_; }

private:
    bool UploadArrayOnMainThread(AsyncTextureArrayTask& task, std::string& error);

    AsyncBlockCompressor* compressor_ = nullptr;
    std::shared_ptr<AsyncTextureArrayTask> pendingTask_;
    std::shared_ptr<std::atomic<bool>> cancelFlag_;
    std::uint64_t generation_ = 0;

    std::unique_ptr<Texture> gpuTexture_;
    Texture* fallbackTexture_ = nullptr;

    ManagedTextureState state_ = ManagedTextureState::Empty;
    uint32 layerCount_ = 0;
    std::string lastError_;
    double lastBuildMs_ = 0.0;
    std::uint64_t estimatedVramBytes_ = 0;
    std::uint64_t uncompressedEquivalentBytes_ = 0;
};

} // namespace Aurora
