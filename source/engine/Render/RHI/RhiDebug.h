#pragma once

#include "Core/AgentTypes.h"
#include "Render/RHI/Renderer.h"
#include "tinygltf/json.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Aurora
{

struct FramePixels;

struct RhiPassRecord
{
    int passIndex = -1;
    std::string name;
    std::string debugGroup;
    bool hasColor = false;
    bool useActiveColor = false;
    uint colorWidth = 0;
    uint colorHeight = 0;
    Surface::Format colorFormat = Surface::FMT_R8G8B8A8;
    std::uint64_t colorHandle = 0;
    bool hasDepth = false;
    bool useActiveDepth = false;
    uint depthWidth = 0;
    uint depthHeight = 0;
    Surface::Format depthFormat = Surface::FMT_D32F;
    std::uint64_t depthHandle = 0;
    bool clearColor = false;
    bool clearDepth = false;
    std::uint32_t drawCount = 0;
    std::uint32_t dispatchCount = 0;
    std::uint64_t totalTriangles = 0;
};

struct RhiWorkRecord
{
    int workIndex = -1;
    int passIndex = -1;
    std::string type; // "draw" | "draw_indirect" | "compute"
    std::string debugName;
    std::string debugGroup;
    std::int8_t primType = 0;
    std::uint32_t indexCount = 0;
    std::uint32_t instanceCount = 0;
    std::uint32_t indirectArgsOffset = 0;
    bool indirect = false;
    std::uint32_t groupX = 0;
    std::uint32_t groupY = 0;
    std::uint32_t groupZ = 0;
    std::uint32_t srvCount = 0;
    std::uint32_t uavCount = 0;
    std::uint32_t cbCount = 0;
    std::uint32_t tlasCount = 0;
};

struct RhiResourceRecord
{
    std::uint64_t handle = 0;
    uint width = 0;
    uint height = 0;
    Surface::Format format = Surface::FMT_R8G8B8A8;
    std::vector<int> writtenByPasses;
    std::vector<int> readByPasses;
};

struct RhiFrameModel
{
    std::uint64_t frameIndex = 0;
    std::string renderer;
    std::vector<RhiPassRecord> passes;
    std::vector<RhiWorkRecord> works;
    std::vector<RhiResourceRecord> resources;
};

struct RhiTargetCaptureResult
{
    bool captured = false;
    int passIndex = -1;
    std::string passName;
    std::string attachment;
    uint width = 0;
    uint height = 0;
    Surface::Format format = Surface::FMT_R8G8B8A8;
    std::vector<std::uint8_t> rawBytes;
    bool isBackbufferRgba8 = false;
    std::string error;
};

const char* SurfaceFormatName(Surface::Format format);
std::size_t SurfaceFormatBytesPerPixel(Surface::Format format);
float HalfToFloat(std::uint16_t bits);
bool SampleRawTargetPixel(const std::vector<std::uint8_t>& raw, uint width, uint height,
    Surface::Format format, uint x, uint y, std::array<float, 4>& outRgba);
bool ConvertRawTargetToRgba8(const std::vector<std::uint8_t>& raw, uint width, uint height,
    Surface::Format format, FramePixels& outFrame, nlohmann::json* outStats = nullptr);

// Counter-only observation, independent of explicit RHI captures and GPU readbacks.
struct ScopedSceneCounters
{
    explicit ScopedSceneCounters(bool enabled);
    ~ScopedSceneCounters();
    ScopedSceneCounters(const ScopedSceneCounters&) = delete;
    ScopedSceneCounters& operator=(const ScopedSceneCounters&) = delete;

    struct Pass
    {
        std::string name;
        std::uint32_t draws = 0;
        std::uint64_t triangles = 0;
        std::uint64_t instances = 0;
    };
    std::vector<Pass> passes;
    std::vector<std::size_t> stack;
    std::uint32_t draws = 0;
private:
    ScopedSceneCounters* previous_ = nullptr;
};

class RhiDebugTracker
{
public:
    static RhiDebugTracker& Get();

    RhiDebugTracker() = default;

    bool IsCapturing() const { return capturing_; }

    void BeginFrameCapture(std::uint64_t frameIndex, std::string renderer);
    void RequestPassTargetReadback(int passIndex, std::string attachment);
    void FlushPendingReadback(IRenderDevice& device);
    void EndFrameCapture();

    void OnPushDebugGroup(const char* name);
    void OnPopDebugGroup();
    void OnBeginRenderPass(const RenderPassDesc& desc, RenderTarget* resolvedColor,
        RenderTarget* resolvedDepth, uint activeWidth, uint activeHeight);
    // Backends MUST call this after popping their pass/output stack so ReadTexture2D succeeds.
    void OnEndRenderPass(IRenderDevice& device);
    void OnDraw(const RenderOperator& op, const char* fallbackName = nullptr);
    void OnDrawIndirect(const IndirectDrawDesc& desc, const char* fallbackName = nullptr);
    void OnDispatchCompute(const ComputeDispatchDesc& desc);

    const RhiFrameModel& LastFrame() const { return lastFrame_; }
    const RhiTargetCaptureResult& LastTargetCapture() const { return lastTargetCapture_; }

    nlohmann::json FrameToJson(AgentDetailLevel detail, bool& truncated, std::vector<std::string>& omitted) const;
    nlohmann::json PassesToJson() const;
    bool WorkToJson(int workIndex, nlohmann::json& outJson) const;

private:
    friend struct ScopedSceneCounters;
    ScopedSceneCounters* sceneCounters_ = nullptr;
    struct ActivePassContext
    {
        int passIndex = -1;
        std::string name;
        bool useActiveColor = false;
        bool useActiveDepth = false;
        RenderTarget* resolvedColor = nullptr;
        RenderTarget* resolvedDepth = nullptr;
        uint activeWidth = 0;
        uint activeHeight = 0;
    };

    void RecordResourceWrite(const RenderTarget* target, int passIndex);
    std::string CurrentDebugGroup() const;
    void ExecuteTargetReadback(IRenderDevice& device, const ActivePassContext& ctx, const std::string& attachment);

    bool capturing_ = false;
    int requestedReadbackPass_ = -1;
    std::string requestedAttachment_;
    bool hasDeferredReadback_ = false;
    ActivePassContext deferredReadbackCtx_{};
    std::string deferredReadbackAttachment_;
    std::vector<std::string> debugGroupStack_;
    std::vector<ActivePassContext> activePassStack_;

    RhiFrameModel activeFrame_;
    RhiFrameModel lastFrame_;
    RhiTargetCaptureResult lastTargetCapture_;
};

} // namespace Aurora
