#include "Render/RHI/RhiDebug.h"
#include "Render/RHI/FrameReadback.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace Aurora
{
namespace
{

using nlohmann::json;

std::uint64_t PrimitiveTriangleCount(std::int8_t primType, std::uint32_t indexCount, std::uint32_t instanceCount)
{
    const std::uint64_t inst = instanceCount > 0 ? static_cast<std::uint64_t>(instanceCount) : 1ull;
    if (primType == RenderOperator::PT_TRIANGLELIST)
        return (static_cast<std::uint64_t>(indexCount) / 3ull) * inst;
    if (primType == RenderOperator::PT_TRIANGLESTRIP && indexCount >= 2)
        return static_cast<std::uint64_t>(indexCount - 2) * inst;
    return 0ull;
}

std::uint8_t ToSrgbByte(float linear)
{
    if (!std::isfinite(linear) || linear <= 0.0f)
        return 0;
    const float mapped = linear / (1.0f + linear);
    const float encoded = std::pow(std::clamp(mapped, 0.0f, 1.0f), 1.0f / 2.2f);
    return static_cast<std::uint8_t>(std::clamp(encoded * 255.0f + 0.5f, 0.0f, 255.0f));
}

json PassToJson(const RhiPassRecord& pass)
{
    return json{
        {"pass_index", pass.passIndex},
        {"name", pass.name},
        {"debug_group", pass.debugGroup},
        {"has_color", pass.hasColor},
        {"use_active_color", pass.useActiveColor},
        {"color_width", pass.colorWidth},
        {"color_height", pass.colorHeight},
        {"color_format", SurfaceFormatName(pass.colorFormat)},
        {"has_depth", pass.hasDepth},
        {"use_active_depth", pass.useActiveDepth},
        {"depth_width", pass.depthWidth},
        {"depth_height", pass.depthHeight},
        {"depth_format", SurfaceFormatName(pass.depthFormat)},
        {"clear_color", pass.clearColor},
        {"clear_depth", pass.clearDepth},
        {"draw_count", pass.drawCount},
        {"dispatch_count", pass.dispatchCount},
        {"total_triangles", pass.totalTriangles},
    };
}

json WorkToJsonObject(const RhiWorkRecord& work)
{
    return json{
        {"work_index", work.workIndex},
        {"pass_index", work.passIndex},
        {"type", work.type},
        {"debug_name", work.debugName},
        {"debug_group", work.debugGroup},
        {"prim_type", work.primType},
        {"index_count", work.indexCount},
        {"instance_count", work.instanceCount},
        {"indirect", work.indirect},
        {"indirect_args_offset", work.indirectArgsOffset},
        {"groups", json::array({work.groupX, work.groupY, work.groupZ})},
        {"srv_count", work.srvCount},
        {"uav_count", work.uavCount},
        {"cb_count", work.cbCount},
        {"tlas_count", work.tlasCount},
    };
}

} // namespace

const char* SurfaceFormatName(Surface::Format format)
{
    switch (format)
    {
    case Surface::FMT_A32B32G32R32F: return "RGBA32F";
    case Surface::FMT_A16B16G16R16F: return "RGBA16F";
    case Surface::FMT_A16B16G16R16: return "RGBA16";
    case Surface::FMT_R8G8B8A8: return "RGBA8";
    case Surface::FMT_R8G8B8A8_SRGB: return "RGBA8_SRGB";
    case Surface::FMT_R32F: return "R32F";
    case Surface::FMT_R32_TYPELESS: return "R32_TYPELESS";
    case Surface::FMT_R16F: return "R16F";
    case Surface::FMT_R16G16F: return "RG16F";
    case Surface::FMT_D32F: return "D32F";
    case Surface::FMT_D24S8: return "D24S8";
    case Surface::FMT_D16: return "D16";
    case Surface::FMT_INTZ: return "INTZ";
    case Surface::FMT_NULL: return "NULL";
    default: return "UNKNOWN";
    }
}

std::size_t SurfaceFormatBytesPerPixel(Surface::Format format)
{
    switch (format)
    {
    case Surface::FMT_A32B32G32R32F: return 16;
    case Surface::FMT_A16B16G16R16F:
    case Surface::FMT_A16B16G16R16: return 8;
    case Surface::FMT_R8G8B8A8:
    case Surface::FMT_R8G8B8A8_SRGB:
    case Surface::FMT_R32F:
    case Surface::FMT_R32_TYPELESS:
    case Surface::FMT_D32F:
    case Surface::FMT_D24S8:
    case Surface::FMT_INTZ:
    case Surface::FMT_R16G16F: return 4;
    case Surface::FMT_R16F:
    case Surface::FMT_D16: return 2;
    default: return 0;
    }
}

float HalfToFloat(std::uint16_t bits)
{
    const std::uint32_t sign = (static_cast<std::uint32_t>(bits & 0x8000u)) << 16u;
    std::uint32_t exp = (bits >> 10u) & 0x1Fu;
    std::uint32_t mant = bits & 0x03FFu;
    std::uint32_t out = 0;

    if (exp == 0)
    {
        if (mant == 0)
        {
            out = sign;
        }
        else
        {
            exp = 127 - 14;
            while ((mant & 0x0400u) == 0)
            {
                mant <<= 1u;
                --exp;
            }
            mant &= 0x03FFu;
            out = sign | (exp << 23u) | (mant << 13u);
        }
    }
    else if (exp == 31)
    {
        out = sign | 0x7F800000u | (mant << 13u);
    }
    else
    {
        out = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
    }

    float value = 0.0f;
    std::memcpy(&value, &out, sizeof(value));
    return value;
}

bool SampleRawTargetPixel(const std::vector<std::uint8_t>& raw, uint width, uint height,
    Surface::Format format, uint x, uint y, std::array<float, 4>& outRgba)
{
    if (width == 0 || height == 0 || x >= width || y >= height)
        return false;
    const std::size_t bpp = SurfaceFormatBytesPerPixel(format);
    if (bpp == 0)
        return false;
    const std::size_t offset = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
        static_cast<std::size_t>(x)) * bpp;
    if (offset + bpp > raw.size())
        return false;

    const std::uint8_t* ptr = raw.data() + offset;
    outRgba = {0.0f, 0.0f, 0.0f, 1.0f};
    switch (format)
    {
    case Surface::FMT_R8G8B8A8:
    case Surface::FMT_R8G8B8A8_SRGB:
        outRgba[0] = static_cast<float>(ptr[0]) / 255.0f;
        outRgba[1] = static_cast<float>(ptr[1]) / 255.0f;
        outRgba[2] = static_cast<float>(ptr[2]) / 255.0f;
        outRgba[3] = static_cast<float>(ptr[3]) / 255.0f;
        return true;
    case Surface::FMT_A16B16G16R16F:
    {
        std::uint16_t h[4]{};
        std::memcpy(h, ptr, sizeof(h));
        outRgba = {HalfToFloat(h[0]), HalfToFloat(h[1]), HalfToFloat(h[2]), HalfToFloat(h[3])};
        return true;
    }
    case Surface::FMT_A32B32G32R32F:
        std::memcpy(outRgba.data(), ptr, sizeof(float) * 4);
        return true;
    case Surface::FMT_R32F:
    case Surface::FMT_R32_TYPELESS:
    case Surface::FMT_D32F:
    {
        float v = 0.0f;
        std::memcpy(&v, ptr, sizeof(v));
        outRgba = {v, v, v, 1.0f};
        return true;
    }
    case Surface::FMT_R16F:
    {
        std::uint16_t h = 0;
        std::memcpy(&h, ptr, sizeof(h));
        const float v = HalfToFloat(h);
        outRgba = {v, v, v, 1.0f};
        return true;
    }
    case Surface::FMT_R16G16F:
    {
        std::uint16_t h[2]{};
        std::memcpy(h, ptr, sizeof(h));
        outRgba = {HalfToFloat(h[0]), HalfToFloat(h[1]), 0.0f, 1.0f};
        return true;
    }
    case Surface::FMT_D16:
    {
        std::uint16_t v = 0;
        std::memcpy(&v, ptr, sizeof(v));
        const float n = static_cast<float>(v) / 65535.0f;
        outRgba = {n, n, n, 1.0f};
        return true;
    }
    case Surface::FMT_D24S8:
    case Surface::FMT_INTZ:
    {
        std::uint32_t packed = 0;
        std::memcpy(&packed, ptr, sizeof(packed));
        const float d = static_cast<float>(packed & 0x00FFFFFFu) / 16777215.0f;
        outRgba = {d, d, d, 1.0f};
        return true;
    }
    case Surface::FMT_A16B16G16R16:
    {
        std::uint16_t u[4]{};
        std::memcpy(u, ptr, sizeof(u));
        outRgba = {
            static_cast<float>(u[0]) / 65535.0f,
            static_cast<float>(u[1]) / 65535.0f,
            static_cast<float>(u[2]) / 65535.0f,
            static_cast<float>(u[3]) / 65535.0f,
        };
        return true;
    }
    default:
        return false;
    }
}

bool ConvertRawTargetToRgba8(const std::vector<std::uint8_t>& raw, uint width, uint height,
    Surface::Format format, FramePixels& outFrame, json* outStats)
{
    const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    if (pixelCount == 0 || SurfaceFormatBytesPerPixel(format) == 0)
        return false;
    if (raw.size() < pixelCount * SurfaceFormatBytesPerPixel(format))
        return false;

    outFrame.width = width;
    outFrame.height = height;
    outFrame.rgba.resize(pixelCount * 4);

    const bool isHdrFloat = (format == Surface::FMT_A16B16G16R16F || format == Surface::FMT_A32B32G32R32F);
    const bool isRgba8 = (format == Surface::FMT_R8G8B8A8 || format == Surface::FMT_R8G8B8A8_SRGB);

    if (isRgba8)
    {
        std::memcpy(outFrame.rgba.data(), raw.data(), pixelCount * 4);
    }
    else
    {
        for (uint y = 0; y < height; ++y)
        {
            for (uint x = 0; x < width; ++x)
            {
                std::array<float, 4> px{};
                SampleRawTargetPixel(raw, width, height, format, x, y, px);
                const std::size_t dst = (static_cast<std::size_t>(y) * width + x) * 4;
                if (isHdrFloat)
                {
                    outFrame.rgba[dst + 0] = ToSrgbByte(px[0]);
                    outFrame.rgba[dst + 1] = ToSrgbByte(px[1]);
                    outFrame.rgba[dst + 2] = ToSrgbByte(px[2]);
                    outFrame.rgba[dst + 3] = 255;
                }
                else
                {
                    outFrame.rgba[dst + 0] = static_cast<std::uint8_t>(std::clamp(px[0] * 255.0f + 0.5f, 0.0f, 255.0f));
                    outFrame.rgba[dst + 1] = static_cast<std::uint8_t>(std::clamp(px[1] * 255.0f + 0.5f, 0.0f, 255.0f));
                    outFrame.rgba[dst + 2] = static_cast<std::uint8_t>(std::clamp(px[2] * 255.0f + 0.5f, 0.0f, 255.0f));
                    outFrame.rgba[dst + 3] = 255;
                }
            }
        }
    }

    if (outStats)
    {
        double sumR = 0.0, sumG = 0.0, sumB = 0.0;
        double sumL = 0.0, sumL2 = 0.0;
        std::size_t nonBlack = 0;
        for (std::size_t i = 0; i < pixelCount; ++i)
        {
            const std::size_t off = i * 4;
            const double r = outFrame.rgba[off + 0];
            const double g = outFrame.rgba[off + 1];
            const double b = outFrame.rgba[off + 2];
            sumR += r;
            sumG += g;
            sumB += b;
            const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            sumL += l;
            sumL2 += l * l;
            if (outFrame.rgba[off + 0] > 8 || outFrame.rgba[off + 1] > 8 || outFrame.rgba[off + 2] > 8)
                ++nonBlack;
        }
        const double inv = 1.0 / static_cast<double>(pixelCount);
        const double meanL = sumL * inv;
        const double var = std::max(0.0, sumL2 * inv - meanL * meanL);
        *outStats = json{
            {"mean_rgb", json::array({sumR * inv, sumG * inv, sumB * inv})},
            {"luma_stddev", std::sqrt(var)},
            {"non_black_ratio", static_cast<double>(nonBlack) * inv},
        };
    }
    return true;
}

RhiDebugTracker& RhiDebugTracker::Get()
{
    static RhiDebugTracker tracker;
    return tracker;
}

void RhiDebugTracker::BeginFrameCapture(std::uint64_t frameIndex, std::string renderer)
{
    capturing_ = true;
    activePassStack_.clear();
    activeFrame_ = {};
    activeFrame_.frameIndex = frameIndex;
    activeFrame_.renderer = std::move(renderer);
    lastTargetCapture_ = {};
    hasDeferredReadback_ = false;
    deferredReadbackCtx_ = {};
    deferredReadbackAttachment_.clear();
}

void RhiDebugTracker::RequestPassTargetReadback(int passIndex, std::string attachment)
{
    requestedReadbackPass_ = passIndex;
    requestedAttachment_ = std::move(attachment);
}

void RhiDebugTracker::FlushPendingReadback(IRenderDevice& device)
{
    if (!hasDeferredReadback_)
        return;
    hasDeferredReadback_ = false;
    const ActivePassContext ctx = std::move(deferredReadbackCtx_);
    const std::string attachment = std::move(deferredReadbackAttachment_);
    deferredReadbackCtx_ = {};
    deferredReadbackAttachment_.clear();
    ExecuteTargetReadback(device, ctx, attachment);
}

void RhiDebugTracker::EndFrameCapture()
{
    if (!capturing_)
        return;
    capturing_ = false;
    activePassStack_.clear();
    lastFrame_ = std::move(activeFrame_);
    activeFrame_ = {};
    requestedReadbackPass_ = -1;
    requestedAttachment_.clear();
    hasDeferredReadback_ = false;
    deferredReadbackCtx_ = {};
    deferredReadbackAttachment_.clear();
}

void RhiDebugTracker::OnPushDebugGroup(const char* name)
{
    debugGroupStack_.emplace_back(name ? name : "");
}

void RhiDebugTracker::OnPopDebugGroup()
{
    if (!debugGroupStack_.empty())
        debugGroupStack_.pop_back();
}

std::string RhiDebugTracker::CurrentDebugGroup() const
{
    if (debugGroupStack_.empty())
        return {};
    std::string out;
    for (std::size_t i = 0; i < debugGroupStack_.size(); ++i)
    {
        if (i > 0)
            out += "/";
        out += debugGroupStack_[i];
    }
    return out;
}

void RhiDebugTracker::RecordResourceWrite(const RenderTarget* target, int passIndex)
{
    if (!target)
        return;
    const auto handle = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(target));
    auto it = std::find_if(activeFrame_.resources.begin(), activeFrame_.resources.end(),
        [handle](const RhiResourceRecord& r) { return r.handle == handle; });
    if (it == activeFrame_.resources.end())
    {
        RhiResourceRecord rec;
        rec.handle = handle;
        rec.width = target->GetRealWidth();
        rec.height = target->GetRealHeight();
        rec.format = target->GetDesc().nFormat;
        rec.writtenByPasses.push_back(passIndex);
        activeFrame_.resources.push_back(std::move(rec));
    }
    else if (std::find(it->writtenByPasses.begin(), it->writtenByPasses.end(), passIndex) == it->writtenByPasses.end())
    {
        it->writtenByPasses.push_back(passIndex);
    }
}

ScopedSceneCounters::ScopedSceneCounters(bool enabled)
{
    if (enabled)
    {
        passes.push_back({"unscoped"});
        stack.push_back(0);
        previous_ = std::exchange(RhiDebugTracker::Get().sceneCounters_, this);
    }
}

ScopedSceneCounters::~ScopedSceneCounters()
{
    auto& active = RhiDebugTracker::Get().sceneCounters_;
    if (active == this)
        active = previous_;
}

void RhiDebugTracker::OnBeginRenderPass(const RenderPassDesc& desc, RenderTarget* resolvedColor,
    RenderTarget* resolvedDepth, uint activeWidth, uint activeHeight)
{
    if (sceneCounters_)
    {
        sceneCounters_->stack.push_back(sceneCounters_->passes.size());
        sceneCounters_->passes.push_back({desc.debugName ? desc.debugName : "unnamed"});
    }
    if (!capturing_)
        return;

    const int passIndex = static_cast<int>(activeFrame_.passes.size());
    RhiPassRecord rec;
    rec.passIndex = passIndex;
    rec.name = desc.debugName ? desc.debugName : ("Pass_" + std::to_string(passIndex));
    rec.debugGroup = CurrentDebugGroup();
    rec.useActiveColor = desc.useActiveColor;
    rec.useActiveDepth = desc.useActiveDepth;
    rec.clearColor = desc.clearColor;
    rec.clearDepth = desc.clearDepth;

    if (resolvedColor)
    {
        rec.hasColor = true;
        rec.colorWidth = resolvedColor->GetRealWidth();
        rec.colorHeight = resolvedColor->GetRealHeight();
        rec.colorFormat = resolvedColor->GetDesc().nFormat;
        rec.colorHandle = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(resolvedColor));
        RecordResourceWrite(resolvedColor, passIndex);
    }
    else if (desc.useActiveColor)
    {
        rec.hasColor = true;
        rec.colorWidth = activeWidth;
        rec.colorHeight = activeHeight;
        rec.colorFormat = Surface::FMT_R8G8B8A8;
    }

    if (resolvedDepth)
    {
        rec.hasDepth = true;
        rec.depthWidth = resolvedDepth->GetRealWidth();
        rec.depthHeight = resolvedDepth->GetRealHeight();
        rec.depthFormat = resolvedDepth->GetDesc().nFormat;
        rec.depthHandle = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(resolvedDepth));
        RecordResourceWrite(resolvedDepth, passIndex);
    }
    else if (desc.useActiveDepth)
    {
        rec.hasDepth = true;
        rec.depthWidth = activeWidth;
        rec.depthHeight = activeHeight;
        rec.depthFormat = Surface::FMT_D32F;
    }

    activeFrame_.passes.push_back(std::move(rec));
    activePassStack_.push_back(ActivePassContext{
        passIndex,
        activeFrame_.passes.back().name,
        desc.useActiveColor,
        desc.useActiveDepth,
        resolvedColor,
        resolvedDepth,
        activeWidth,
        activeHeight,
    });
}

void RhiDebugTracker::ExecuteTargetReadback(IRenderDevice& device, const ActivePassContext& ctx,
    const std::string& attachment)
{
    RhiTargetCaptureResult result;
    result.passIndex = ctx.passIndex;
    result.passName = ctx.name;
    result.attachment = attachment.empty() ? "color" : attachment;

    if (result.attachment == "depth")
    {
        if (!ctx.resolvedDepth)
        {
            result.error = "Pass '" + ctx.name + "' does not have a readable depth target.";
            lastTargetCapture_ = std::move(result);
            return;
        }
        const auto& desc = ctx.resolvedDepth->GetDesc();
        const std::size_t bpp = SurfaceFormatBytesPerPixel(desc.nFormat);
        const uint w = ctx.resolvedDepth->GetRealWidth();
        const uint h = ctx.resolvedDepth->GetRealHeight();
        const std::size_t bytes = static_cast<std::size_t>(w) * h * bpp;
        if (bytes == 0)
        {
            result.error = "Unsupported depth target format for readback.";
            lastTargetCapture_ = std::move(result);
            return;
        }
        result.rawBytes.resize(bytes);
        if (!device.ReadTexture2D(*ctx.resolvedDepth, result.rawBytes.data(), result.rawBytes.size()))
        {
            result.rawBytes.clear();
            result.error = "ReadTexture2D failed for depth target of pass '" + ctx.name + "'.";
            lastTargetCapture_ = std::move(result);
            return;
        }
        result.width = w;
        result.height = h;
        result.format = desc.nFormat;
        result.captured = true;
        lastTargetCapture_ = std::move(result);
        return;
    }

    if (ctx.resolvedColor)
    {
        const auto& desc = ctx.resolvedColor->GetDesc();
        const std::size_t bpp = SurfaceFormatBytesPerPixel(desc.nFormat);
        const uint w = ctx.resolvedColor->GetRealWidth();
        const uint h = ctx.resolvedColor->GetRealHeight();
        const std::size_t bytes = static_cast<std::size_t>(w) * h * bpp;
        if (bytes == 0)
        {
            result.error = "Unsupported color target format for readback.";
            lastTargetCapture_ = std::move(result);
            return;
        }
        result.rawBytes.resize(bytes);
        if (!device.ReadTexture2D(*ctx.resolvedColor, result.rawBytes.data(), result.rawBytes.size()))
        {
            result.rawBytes.clear();
            result.error = "ReadTexture2D failed for color target of pass '" + ctx.name + "'.";
            lastTargetCapture_ = std::move(result);
            return;
        }
        result.width = w;
        result.height = h;
        result.format = desc.nFormat;
        result.captured = true;
        lastTargetCapture_ = std::move(result);
        return;
    }

    if (ctx.useActiveColor)
    {
        device.FinishFrame();
        FramePixels frame;
        if (!ReadRenderFrame(frame) || frame.rgba.empty())
        {
            result.error = "ReadRenderFrame failed for active color target of pass '" + ctx.name + "'.";
            lastTargetCapture_ = std::move(result);
            return;
        }
        result.width = frame.width;
        result.height = frame.height;
        result.format = Surface::FMT_R8G8B8A8;
        result.rawBytes = std::move(frame.rgba);
        result.isBackbufferRgba8 = true;
        result.captured = true;
        lastTargetCapture_ = std::move(result);
        return;
    }

    result.error = "Pass '" + ctx.name + "' does not have a color target.";
    lastTargetCapture_ = std::move(result);
}

void RhiDebugTracker::OnEndRenderPass(IRenderDevice& device)
{
    if (sceneCounters_ && sceneCounters_->stack.size() > 1)
        sceneCounters_->stack.pop_back();
    if (!capturing_ || activePassStack_.empty())
        return;

    const ActivePassContext ctx = activePassStack_.back();
    activePassStack_.pop_back();

    if (requestedReadbackPass_ != ctx.passIndex)
        return;

    // Defer readback until all nested render passes finish so Vulkan outputStack_ is empty
    // and mid-frame GPU stalls cannot corrupt downstream passes.
    if (!activePassStack_.empty())
    {
        hasDeferredReadback_ = true;
        deferredReadbackCtx_ = ctx;
        deferredReadbackAttachment_ = requestedAttachment_.empty() ? "color" : requestedAttachment_;
        return;
    }

    ExecuteTargetReadback(device, ctx, requestedAttachment_);
}

void RhiDebugTracker::OnDraw(const RenderOperator& op, const char* fallbackName)
{
    if (!capturing_ && !sceneCounters_)
        return;

    const int passIndex = activePassStack_.empty() ? -1 : activePassStack_.back().passIndex;
    const std::uint64_t tris = PrimitiveTriangleCount(op.PrimType,
        op.IndexCount > 0 ? static_cast<std::uint32_t>(op.IndexCount) : 0u, op.InstanceCount);
    if (sceneCounters_)
    {
        auto& pass = sceneCounters_->passes[sceneCounters_->stack.back()];
        ++sceneCounters_->draws;
        ++pass.draws;
        pass.triangles += tris;
        pass.instances += op.InstanceCount;
    }
    if (!capturing_)
        return;

    RhiWorkRecord work;
    work.workIndex = static_cast<int>(activeFrame_.works.size());
    work.passIndex = passIndex;
    work.type = "draw";
    work.debugName = op.debugName ? op.debugName : (fallbackName ? fallbackName : "");
    work.debugGroup = CurrentDebugGroup();
    work.primType = op.PrimType;
    work.indexCount = op.IndexCount > 0 ? static_cast<std::uint32_t>(op.IndexCount) : 0u;
    work.instanceCount = op.InstanceCount > 0 ? op.InstanceCount : 1u;
    activeFrame_.works.push_back(std::move(work));

    if (passIndex >= 0 && static_cast<std::size_t>(passIndex) < activeFrame_.passes.size())
    {
        ++activeFrame_.passes[passIndex].drawCount;
        activeFrame_.passes[passIndex].totalTriangles += tris;
    }
}

void RhiDebugTracker::OnDrawIndirect(const IndirectDrawDesc& desc, const char* fallbackName)
{
    if (!capturing_ && !sceneCounters_)
        return;

    const int passIndex = activePassStack_.empty() ? -1 : activePassStack_.back().passIndex;
    if (sceneCounters_)
    {
        auto& pass = sceneCounters_->passes[sceneCounters_->stack.back()];
        ++sceneCounters_->draws;
        ++pass.draws;
    }
    if (!capturing_)
        return;

    RhiWorkRecord work;
    work.workIndex = static_cast<int>(activeFrame_.works.size());
    work.passIndex = passIndex;
    work.type = "draw_indirect";
    work.debugName = desc.debugName ? desc.debugName : (fallbackName ? fallbackName : "");
    work.debugGroup = CurrentDebugGroup();
    work.primType = desc.primType;
    work.indirect = true;
    work.indirectArgsOffset = desc.indirectArgsOffset;
    activeFrame_.works.push_back(std::move(work));

    if (passIndex >= 0 && static_cast<std::size_t>(passIndex) < activeFrame_.passes.size())
        ++activeFrame_.passes[passIndex].drawCount;
}

void RhiDebugTracker::OnDispatchCompute(const ComputeDispatchDesc& desc)
{
    if (!capturing_)
        return;

    const int passIndex = activePassStack_.empty() ? -1 : activePassStack_.back().passIndex;
    RhiWorkRecord work;
    work.workIndex = static_cast<int>(activeFrame_.works.size());
    work.passIndex = passIndex;
    work.type = "compute";
    work.debugName = desc.debugName ? desc.debugName : "";
    work.debugGroup = CurrentDebugGroup();
    work.groupX = desc.groupCountX;
    work.groupY = desc.groupCountY;
    work.groupZ = desc.groupCountZ;
    work.srvCount = desc.srvBufferCount + desc.srvTextureCount;
    work.uavCount = desc.uavBufferCount + desc.uavTextureCount;
    work.cbCount = desc.constantCount;
    work.tlasCount = desc.tlasCount;
    activeFrame_.works.push_back(std::move(work));

    if (passIndex >= 0 && static_cast<std::size_t>(passIndex) < activeFrame_.passes.size())
        ++activeFrame_.passes[passIndex].dispatchCount;
}

json RhiDebugTracker::PassesToJson() const
{
    json arr = json::array();
    for (const auto& pass : lastFrame_.passes)
        arr.push_back(PassToJson(pass));
    return arr;
}

bool RhiDebugTracker::WorkToJson(int workIndex, json& outJson) const
{
    if (workIndex < 0 || static_cast<std::size_t>(workIndex) >= lastFrame_.works.size())
        return false;
    outJson = WorkToJsonObject(lastFrame_.works[static_cast<std::size_t>(workIndex)]);
    return true;
}

json RhiDebugTracker::FrameToJson(AgentDetailLevel detail, bool& truncated, std::vector<std::string>& omitted) const
{
    std::uint32_t totalDraws = 0;
    std::uint32_t totalDispatches = 0;
    std::uint64_t totalTris = 0;
    for (const auto& pass : lastFrame_.passes)
    {
        totalDraws += pass.drawCount;
        totalDispatches += pass.dispatchCount;
        totalTris += pass.totalTriangles;
    }
    for (const auto& work : lastFrame_.works)
    {
        if (work.passIndex < 0)
        {
            if (work.type == "draw" || work.type == "draw_indirect")
                ++totalDraws;
            else if (work.type == "compute")
                ++totalDispatches;
        }
    }

    json result{
        {"frame_index", lastFrame_.frameIndex},
        {"renderer", lastFrame_.renderer},
        {"pass_count", lastFrame_.passes.size()},
        {"work_count", lastFrame_.works.size()},
        {"resource_count", lastFrame_.resources.size()},
        {"total_draws", totalDraws},
        {"total_dispatches", totalDispatches},
        {"total_triangles", totalTris},
        {"passes", PassesToJson()},
    };

    if (detail == AgentDetailLevel::Full)
    {
        json works = json::array();
        for (const auto& work : lastFrame_.works)
            works.push_back(WorkToJsonObject(work));
        json resources = json::array();
        for (const auto& res : lastFrame_.resources)
        {
            resources.push_back(json{
                {"handle", res.handle},
                {"width", res.width},
                {"height", res.height},
                {"format", SurfaceFormatName(res.format)},
                {"written_by_passes", res.writtenByPasses},
                {"read_by_passes", res.readByPasses},
            });
        }
        result["works"] = std::move(works);
        result["resources"] = std::move(resources);
    }
    else
    {
        if (!lastFrame_.works.empty())
        {
            truncated = true;
            omitted.push_back("works");
        }
        if (!lastFrame_.resources.empty())
        {
            truncated = true;
            omitted.push_back("resources");
        }
    }

    return result;
}

} // namespace Aurora
