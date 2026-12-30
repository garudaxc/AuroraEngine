#pragma once

#include "Core/Profiler.h"
#include "Core/FrameCapture.h"
#include "Render/RHI/Renderer.h"
#include "tinygltf/json.hpp"

#include <array>
#include <cmath>
#include <deque>

namespace Aurora
{
// The RHI only supports one open interval. Split the view around the measured
// dispatches and add adjacent intervals rather than nesting timestamp queries.
class ViewTimings
{
public:
    enum Stage { Other, SkyLighting, Cloud, Shadows, Clusters, OceanSimulation, Planar, Ssr,
        HairSim, HairDeform, HairShadows, HairPrepare, HairBin, HairRaster, HairResolve, VfxEvaluate, VfxDraw, Count };
    static_assert(2 * Count - 1 <= FrameCapture::MaxViewIntervals);
    nlohmann::json result;

    void Begin(uint64 request)
    {
        result = nullptr;
        if (!Profiler::Get().IsEnabled()) return;
        while (!pending_.empty())
        {
            const auto& sample = pending_.front();
            std::array<double, Count> times{};
            double total = 0;
            bool valid = true, ready = true;
            for (unsigned i = 0; i < sample.size; ++i)
            {
                const auto& part = sample.parts[i];
                double ms = -1;
                if (!GRenderDevice->TryGpuInterval(part.query, ms))
                {
                    ready = false;
                    break;
                }
                if (ms < 0 || !std::isfinite(ms)) valid = false;
                times[part.stage] += ms;
                total += ms;
            }
            if (!ready) break;
            if (valid)
            {
                result = {{"request_id", sample.request}, {"gpu_ms", total}};
                const char* keys[] = {"", "sky_convolution_gpu_ms", "cloud_bake_gpu_ms",
                                      "shadows_gpu_ms", "clusters_gpu_ms", "ocean_simulation_gpu_ms",
                                      "planar_gpu_ms", "ssr_gpu_ms",
                                      "hair_sim_gpu_ms", "hair_deform_gpu_ms", "hair_shadow_gpu_ms", "hair_prepare_gpu_ms",
                                      "hair_bin_gpu_ms", "hair_raster_gpu_ms", "hair_resolve_gpu_ms",
                                      "vfx_evaluate_gpu_ms", "vfx_draw_gpu_ms"};
                static_assert(sizeof(keys) / sizeof(keys[0]) == Count);
                for (int i = SkyLighting; i < Count; ++i)
                    if (times[i] > 0) result[keys[i]] = times[i];
            }
            pending_.pop_front();
        }
        const char* name = "Frame";
        const double elapsed = result.is_null() ? -1 : result.at("gpu_ms").get<double>();
        Profiler::Get().SetGpuStageTimes(&name, &elapsed, result.is_null() ? 0 : 1);
        current_.request = request;
        Start(Other);
    }

    void Switch(Stage stage)
    {
        if (!current_.size) return;
        FinishPart();
        Start(stage);
    }

    void End(bool publish)
    {
        if (!current_.size)
        {
            if (publish && FrameCapture::Active() && GRenderDevice)
                FrameCapture::View(current_.request, GRenderDevice->GetDeviceGeneration(), nullptr, 0);
            current_ = {};
            return;
        }
        FinishPart();
        if (publish)
        {
            if (FrameCapture::Active())
            {
                std::array<std::uint64_t, 2 * Count - 1> ids{};
                for (unsigned i = 0; i < current_.size; ++i) ids[i] = current_.parts[i].query;
                FrameCapture::View(current_.request, GRenderDevice->GetDeviceGeneration(), ids.data(), current_.size);
            }
            pending_.push_back(current_);
        }
        current_ = {};
    }

    // Invalid or missing queries drop the entire sample. Never substitute
    // another request's time for a failed or skipped update.
    template<class Draw>
    static bool Measure(ViewTimings* timing, Stage stage, Draw draw)
    {
        if (timing) timing->Switch(stage);
        const bool ok = draw();
        if (timing) timing->Switch(Other);
        return ok;
    }

private:
    struct Part { uint64 query = 0; Stage stage = Other; };
    struct Sample
    {
        uint64 request = 0;
        unsigned size = 0;
        std::array<Part, 2 * Count - 1> parts{};
    };
    std::deque<Sample> pending_;
    Sample current_;

    void FinishPart() { GRenderDevice->EndGpuInterval(current_.parts[current_.size - 1].query); }
    void Start(Stage stage)
    {
        const uint64 query = current_.size < current_.parts.size() ? GRenderDevice->BeginGpuInterval() : 0;
        if (query) current_.parts[current_.size++] = {query, stage};
        else current_.size = 0; // Keep the request ID when timestamps are unavailable.
    }
};
} // namespace Aurora
