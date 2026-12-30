#include "Render/Terrain/TerrainFeatures.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>

int TestTerrainHydrology()
{
    using namespace Aurora;
    int failures = 0;
    auto check = [&](bool ok, const char* expr, int line) {
        if (!ok)
        {
            std::fprintf(stderr, "TerrainHydrologyTests: FAIL (line %d): %s\n", line, expr);
            ++failures;
        }
    };
#define GA_CHECK(cond) check((cond), #cond, __LINE__)

    constexpr int n = 64;
    TerrainCpuField base;
    base.resolution = n;
    base.worldSizeXY = {63.f, 63.f};
    base.worldOriginXY = {231.5f, -68.5f};
    TerrainRecipe recipe;
    recipe.worldSizeXY = base.worldSizeXY;
    recipe.worldOriginXY = base.worldOriginXY;
    recipe.heightmapResolution = n;
    TerrainFeature river;
    river.type = "river";
    river.mode = "auto";
    std::string error;

    // A flat basin with a deep enclosed pit. Only one outlet is reachable
    // without climbing the high boundary. Routing must not actually fill it.
    {
        TerrainRecipe basin = recipe;
        TerrainCpuField field = base;
        river.hasStart = true;
        river.startXY = base.WorldMinXY() + Vector2f(32.2f, 31.8f);
        basin.features = {river};
        std::vector<float> h(n * n, 10.f);
        for (int i = 0; i < n; ++i)
        {
            h[i] = h[(n - 1) * n + i] = 40.f;
            h[i * n] = h[i * n + n - 1] = 40.f;
        }
        h[17] = 0.f;
        h[32 * n + 32] = -5.f;
        const auto before = h;
        std::vector<TerrainPath> rivers;
        GA_CHECK(ApplyTerrainHydrology(basin, field, h, rivers, nullptr, error));
        GA_CHECK(error.empty() && h == before);
        GA_CHECK(field.masks.size() == 1 && field.masks.count("flow") == 1);
        const auto& flow = field.masks["flow"];
        GA_CHECK(flow.size() == h.size() && flow[17] == 255 && flow[16] == 0 && flow[18] == 0);
        GA_CHECK(rivers.size() == 1 && rivers[0].pointsXY.size() >= 2);
        if (!rivers.empty() && !rivers[0].pointsXY.empty())
        {
            GA_CHECK((rivers[0].pointsXY.front() - river.startXY).LengthSQ() == 0.f);
            GA_CHECK((rivers[0].pointsXY.back() - Vector2f(217.f, -100.f)).LengthSQ() == 0.f);
        }
        basin.features[0].startXY = base.WorldMinXY();
        GA_CHECK(!ApplyTerrainHydrology(basin, field, h, rivers, nullptr, error) && !error.empty());
    }

    // Both sides of a V-shaped valley feed its centre from diagonal inlets.
    {
        TerrainCpuField field = base;
        TerrainRecipe valley = recipe;
        river.hasStart = false;
        river.branches = 2;
        river.thresholdArea = 6.f;
        valley.features = {river};
        std::vector<float> h(n * n);
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x)
                h[y * n + x] = 0.9f * static_cast<float>(std::abs(x - 32)) + 0.42f * static_cast<float>(y);
        std::vector<TerrainPath> rivers;
        GA_CHECK(ApplyTerrainHydrology(valley, field, h, rivers, nullptr, error));
        GA_CHECK(rivers.size() == 3);
        if (rivers.size() == 3 && !rivers[0].pointsXY.empty())
        {
            const auto& trunk = rivers.front().pointsXY;
            GA_CHECK((trunk.back() - Vector2f(232.f, -100.f)).LengthSQ() == 0.f);
            for (size_t i = 1; i < rivers.size(); ++i)
            {
                const auto& branch = rivers[i];
                GA_CHECK(branch.pointsXY.size() >= 2 && branch.scale < 1 && branch.scale > 0);
                GA_CHECK(!branch.pointsXY.empty() && std::any_of(trunk.begin(), trunk.end(),
                    [&](const Vector2f& p) { return (p - branch.pointsXY.back()).LengthSQ() == 0.f; }));
            }
        }
        valley.features[0].thresholdArea = 1.e6f;
        rivers.clear();
        GA_CHECK(!ApplyTerrainHydrology(valley, field, h, rivers, nullptr, error) && !error.empty() && rivers.empty());
    }

    // A ramp feeds a flat shelf. Compare across a drainage rebuild and make
    // sure a second identical run produces exactly the same transport masks.
    for (bool multiFlow : {false, true})
    {
        TerrainRecipe ramp = recipe;
        ramp.erosion.multiFlow = multiFlow;
        ramp.erosion.hydraulicIterations = 5;
        TerrainCpuField field = base, repeated = base;
        std::vector<TerrainPath> rivers;
        std::vector<float> h(n * n);
        for (int y = 25; y < n; ++y)
            std::fill_n(h.begin() + y * n, n, 0.9f * static_cast<float>(y - 24));
        const auto before = h;
        std::atomic<bool> cancel{true};
        GA_CHECK(!ApplyTerrainHydrology(ramp, field, h, rivers, &cancel, error));
        GA_CHECK(h == before && field.masks.empty());
        cancel.store(false);
        GA_CHECK(ApplyTerrainHydrology(ramp, field, h, rivers, &cancel, error));
        GA_CHECK(h[62 * n + 32] < before[62 * n + 32] && h[24 * n + 32] > 0.f);
        for (const char* name : {"erosion", "deposition", "flow"})
        {
            const auto& mask = field.masks[name];
            GA_CHECK(mask.size() == h.size() && *std::max_element(mask.begin(), mask.end()) > 0);
        }
        GA_CHECK(std::accumulate(h.begin(), h.end(), 0.0) <= std::accumulate(before.begin(), before.end(), 0.0) + 0.01);
        auto copy = before;
        GA_CHECK(ApplyTerrainHydrology(ramp, repeated, copy, rivers, nullptr, error));
        GA_CHECK(h == copy && field.masks == repeated.masks && rivers.empty());
    }

    // A single source drains to all eight sides. A fully settling load
    // stays inside the map, even after spreading beyond the first ring.
    {
        TerrainCpuField field = base;
        field.worldSizeXY = {126.f, 126.f};
        TerrainRecipe mound = recipe;
        mound.worldSizeXY = field.worldSizeXY;
        mound.erosion.multiFlow = true;
        mound.erosion.hydraulicIterations = 1;
        mound.erosion.deposition = 1.f;
        std::vector<TerrainPath> rivers;
        constexpr int centre = 32 * n + 32;
        std::vector<float> h(n * n, 0.f);
        h[centre] = 1.5f;
        GA_CHECK(ApplyTerrainHydrology(mound, field, h, rivers, nullptr, error));
        GA_CHECK(h[centre] < 1.5f && h[centre + 1] > h[centre + n + 1]);
        for (int offset : {1, -1, n, -n})
        {
            GA_CHECK(std::abs(h[centre + offset] - h[centre + 1]) < 1.e-6f);
            GA_CHECK(h[centre + 2 * offset] > 0.f);
        }
        for (int offset : {n + 1, n - 1, -n + 1, -n - 1})
            GA_CHECK(h[centre + offset] > 0.f);
        GA_CHECK(std::abs(std::accumulate(h.begin(), h.end(), 0.0) - 1.5) < 1.e-6);

        // An enclosed depression has no real gradient toward the spillway.
        // Priority-Flood must drain it without inventing erosive energy.
        std::fill(h.begin(), h.end(), 0.f);
        h[centre] = -1.5f;
        const auto before = h;
        GA_CHECK(ApplyTerrainHydrology(mound, field, h, rivers, nullptr, error));
        GA_CHECK(h == before);
    }

    // At 45 degrees a 1.5 m isolated mound exceeds the talus angle along Y
    // (1 m cells) but not X (2 m cells). Relaxation should conserve soil.
    {
        TerrainCpuField field = base;
        field.worldSizeXY.x = 126.f;
        TerrainRecipe thermal = recipe;
        thermal.worldSizeXY = field.worldSizeXY;
        thermal.erosion.thermalIterations = 1;
        thermal.erosion.talusAngleDeg = 45.f;
        constexpr int centre = 32 * n + 32;
        std::vector<float> h(n * n, 0.f);
        h[centre] = 1.5f;
        std::vector<TerrainPath> rivers;
        GA_CHECK(ApplyTerrainHydrology(thermal, field, h, rivers, nullptr, error));
        GA_CHECK(h[centre] < 1.5f && h[centre + n] > 0.f && h[centre - n] == h[centre + n]);
        GA_CHECK(h[centre - 1] == 0.f && h[centre + 1] == 0.f);
        GA_CHECK(std::abs(std::accumulate(h.begin(), h.end(), 0.0) - 1.5) < 1.e-6);
        GA_CHECK(field.masks.count("flow") == 0);
    }
#undef GA_CHECK
    return failures;
}
