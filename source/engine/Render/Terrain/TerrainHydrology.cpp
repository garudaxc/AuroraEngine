#include "Core/stdheader.h"
#include "Render/Terrain/TerrainFeatures.h"
#include "Render/Terrain/TerrainDrainage.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Aurora
{
namespace
{
using TerrainDetail::Drainage;

void AddMask(uint8_t& value, float metres)
{
    // Both transport passes write the same distance scale. The two masks can
    // overlap if a sample is incised in one pass and receives soil in another.
    value = static_cast<uint8_t>((std::min)(255.f, value + 510.f * metres + 0.5f));
}

// Spread only this iteration's change, leaving the source relief intact.
// Jacobi diffusion has variance 2 * weight * pitch^2 per axis per pass.
// Bound work on very dense grids and keep at least 20% at the source.
bool SpreadSediment(const Drainage& grid, const TerrainCpuField& field, const std::vector<float>& h,
    std::vector<float>& delta, std::vector<float>& scratch)
{
    constexpr float sigma = 0.55f; // metres
    const float pitch = (std::min)(grid.dx, grid.dy);
    const int passes = static_cast<int>(std::clamp(std::ceil(sigma * sigma / (0.4f * pitch * pitch)), 1.f, 4.f));
    const float wx = (std::min)(0.2f, sigma * sigma / (2.f * passes * grid.dx * grid.dx));
    const float wy = (std::min)(0.2f, sigma * sigma / (2.f * passes * grid.dy * grid.dy));
    for (int pass = 0; pass < passes; ++pass)
    {
        scratch = delta;
        auto spread = [&](int i, int j, float weight) {
            // Limit each exchange by both cells' headroom before applying
            // its weight. Equal and opposite transfers preserve net volume.
            if (delta[i] < delta[j])
                std::swap(i, j);
            const float amount = weight * (std::min)({delta[i] - delta[j],
                (h[i] - field.minHeight) + delta[i], (field.maxHeight - h[j]) - delta[j]});
            scratch[i] -= amount;
            scratch[j] += amount;
        };
        for (int y = 0; y < grid.n; ++y)
        {
            if ((y & 15) == 0 && grid.Cancelled())
                return false;
            for (int x = 0; x < grid.n; ++x)
            {
                const int i = y * grid.n + x;
                if (x + 1 < grid.n)
                    spread(i, i + 1, wx);
                if (y + 1 < grid.n)
                    spread(i, i + grid.n, wy);
            }
        }
        delta.swap(scratch);
    }
    return true;
}

bool ErodeMultiFlow(const TerrainErosion& erosion, Drainage& grid, TerrainCpuField& field,
    std::vector<float>& h, std::vector<float>& sediment)
{
    auto& wear = field.masks["erosion"];
    auto& deposit = field.masks["deposition"];
    const float cellArea = grid.dx * grid.dy;
    const float maxCut = 0.5f * (std::min)(1.f, std::sqrt(cellArea));
    // Excess load travels farther along the floodplain instead of building
    // a one-cell levee where a channel suddenly flattens.
    const float maxFill = 0.16f * maxCut;
    std::vector<uint16_t> levels;
    std::vector<float> water(h.size()), delta(h.size());
    for (int iteration = 0; iteration < erosion.hydraulicIterations; ++iteration)
    {
        if (grid.Cancelled() || (iteration % 4 == 0 && !grid.Route(h, &levels)))
            return false;
        std::fill(sediment.begin(), sediment.end(), 0.f);
        std::fill(water.begin(), water.end(), cellArea);
        std::fill(delta.begin(), delta.end(), 0.f);
        for (int rank = static_cast<int>(grid.order.size()) - 1; rank >= 0; --rank)
        {
            if ((rank & 16383) == 0 && grid.Cancelled())
                return false;
            const int i = grid.order[rank];
            if (grid.receiver[i] == i)
                continue; // Export the remaining load at boundary outlets.
            float total = 0.f, slopeSum = 0.f, dropSum = 0.f;
            std::array<float, 8> weights{};
            for (int k = 0; k < 8; ++k)
            {
                const int j = i + grid.offsets[k];
                if (levels[j] >= levels[i] || h[j] >= h[i])
                    continue;
                const float drop = h[i] - h[j];
                const float slope = drop / grid.lengths[k];
                weights[k] = slope * slope;
                total += weights[k];
                slopeSum += weights[k] * slope;
                dropSum += weights[k] * drop;
            }
            if (total == 0.f)
            {
                // Flat, flooded or locally reversed after a previous pass.
                // The flood predecessor guarantees at least one exit. Do
                // not use the artificial spill gradient for incision.
                for (int k = 0; k < 8; ++k)
                {
                    const int j = i + grid.offsets[k];
                    if (grid.area[j] < rank)
                    {
                        weights[k] = 1.f / grid.lengths[k];
                        total += weights[k];
                    }
                }
            }
            const float invTotal = 1.f / total;
            const float capacity = erosion.strength * std::sqrt(water[i]) * (slopeSum * invTotal);
            const float deficit = capacity - sediment[i];
            if (deficit > 0.f)
                delta[i] = -(std::min)({0.25f * deficit, 0.45f * dropSum * invTotal, maxCut, h[i] - field.minHeight});
            else
                delta[i] = (std::min)({-deficit * erosion.deposition, maxFill, field.maxHeight - h[i]});
            const float load = sediment[i] - delta[i];
            for (int k = 0; k < 8; ++k)
            {
                if (weights[k] == 0.f)
                    continue;
                const int j = i + grid.offsets[k];
                const float fraction = weights[k] * invTotal;
                water[j] += water[i] * fraction;
                sediment[j] += load * fraction;
            }
        }
        if (!SpreadSediment(grid, field, h, delta, water))
            return false;
        for (size_t i = 0; i < h.size(); ++i)
        {
            h[i] += delta[i];
            if (delta[i] < 0.f)
                AddMask(wear[i], -delta[i]);
            else
                AddMask(deposit[i], delta[i]);
        }
    }
    return true;
}

bool Erode(const TerrainErosion& erosion, Drainage& grid, TerrainCpuField& field, std::vector<float>& h)
{
    auto& wear = field.masks["erosion"];
    auto& deposit = field.masks["deposition"];
    wear.assign(h.size(), 0);
    deposit.assign(h.size(), 0);
    std::vector<float> work(h.size());
    const float cellArea = grid.dx * grid.dy;
    const float maxStep = (std::min)(0.5f, 0.5f * std::sqrt(cellArea));

    if (erosion.multiFlow && erosion.hydraulicIterations > 0 && !ErodeMultiFlow(erosion, grid, field, h, work))
        return false;
    for (int iteration = 0; !erosion.multiFlow && iteration < erosion.hydraulicIterations; ++iteration)
    {
        if (grid.Cancelled() || (iteration % 4 == 0 && !grid.Route(h)))
            return false;
        std::fill(work.begin(), work.end(), 0.0f);
        // Upstream first. All cells have equal area, so sediment in transit
        // can be represented by thickness. Outlets export any remaining load.
        size_t processed = 0;
        for (auto it = grid.order.rbegin(); it != grid.order.rend(); ++it)
        {
            if ((++processed & 16383u) == 0u && grid.Cancelled())
                return false;
            const int i = *it;
            const int j = grid.receiver[i];
            if (i == j)
                continue;
            const float drop = (std::max)(0.f, h[i] - h[j]);
            const float slope = drop / grid.Length(i, j);
            const float capacity = erosion.strength * std::sqrt(static_cast<float>(grid.area[i]) * cellArea) * slope;
            const float deficit = capacity - work[i];
            if (deficit > 0.f)
            {
                const float cut = (std::max)(0.f, (std::min)({0.25f * deficit, 0.45f * drop, maxStep, h[i] - field.minHeight}));
                h[i] -= cut;
                work[i] += cut;
                AddMask(wear[i], cut);
            }
            else
            {
                const float fill = (std::max)(0.f, (std::min)({-deficit * erosion.deposition, maxStep, field.maxHeight - h[i]}));
                h[i] += fill;
                work[i] -= fill;
                AddMask(deposit[i], fill);
            }
            work[j] += work[i];
        }
    }

    // Jacobi relaxation. Evaluate each undirected edge once, using its actual
    // horizontal length so that the talus angle also holds on rectangular maps.
    const float talus = std::tan(erosion.talusAngleDeg * 0.01745329252f);
    for (int iteration = 0; iteration < erosion.thermalIterations; ++iteration)
    {
        std::fill(work.begin(), work.end(), 0.0f);
        auto relax = [&](int i, int j, float length) {
            const float diff = h[i] - h[j];
            const float excess = std::abs(diff) - talus * length;
            if (excess <= 0.f)
                return;
            const float amount = std::copysign(0.125f * erosion.thermalStrength * excess, diff);
            work[i] -= amount;
            work[j] += amount;
        };
        for (int y = 0; y < grid.n; ++y)
        {
            if ((y & 15) == 0 && grid.Cancelled())
                return false;
            for (int x = 0; x < grid.n; ++x)
            {
                const int i = y * grid.n + x;
                if (x + 1 < grid.n)
                    relax(i, i + 1, grid.dx);
                if (y + 1 < grid.n)
                {
                    relax(i, i + grid.n, grid.dy);
                    if (x > 0)
                        relax(i, i + grid.n - 1, grid.diagonal);
                    if (x + 1 < grid.n)
                        relax(i, i + grid.n + 1, grid.diagonal);
                }
            }
        }
        for (size_t i = 0; i < h.size(); ++i)
        {
            h[i] += work[i];
            if (work[i] < 0.f)
                AddMask(wear[i], -work[i]);
            else
                AddMask(deposit[i], work[i]);
        }
    }
    return !grid.Cancelled();
}

// Trace the dominant channel upstream. The largest catchment wins at each fork.
std::vector<int> Trace(const Drainage& grid, int from, float minimum)
{
    std::vector<int> path;
    while (from >= 0)
    {
        if ((path.size() & 16383u) == 0u && grid.Cancelled())
            break;
        path.push_back(from);
        int next = -1;
        for (int offset : grid.offsets)
        {
            const int i = from + offset;
            if (i >= 0 && i < grid.n * grid.n && grid.receiver[i] == from &&
                static_cast<float>(grid.area[i]) >= minimum && (next < 0 || grid.area[i] > grid.area[next]))
                next = i;
        }
        from = next;
    }
    std::reverse(path.begin(), path.end());
    return path;
}

// Thin D8 stair steps before spline fitting. Never skip a confluence, so both
// the tributary and its parent have a control point at exactly the same XY.
TerrainPath MakePath(const Drainage& grid, size_t index, const std::vector<int>& path,
    float width, float scale, const std::vector<uint8_t>& junctions = {})
{
    TerrainPath result;
    result.featureIndex = index;
    result.scale = scale;
    const float spacing = (std::max)(width * scale * 0.45f, (std::min)(grid.dx, grid.dy) * 2.5f);
    for (size_t i = 0; i < path.size(); ++i)
    {
        const auto p = grid.Position(path[i]);
        if (i == 0 || i + 1 == path.size() || (!junctions.empty() && junctions[i]) ||
            (p - result.pointsXY.back()).LengthSQ() >= spacing * spacing)
            result.pointsXY.push_back(p);
    }
    return result;
}

bool ExtractRiver(const TerrainRecipe& recipe, size_t index, const Drainage& grid, int maxArea,
    std::vector<TerrainPath>& rivers, std::string& error)
{
    const auto& f = recipe.features[index];
    const float threshold = f.thresholdArea > 0.f ? f.thresholdArea / (grid.dx * grid.dy)
        : (std::max)(2.f, (std::min)(0.02f * static_cast<float>(maxArea), 0.00075f * static_cast<float>(grid.area.size())));
    std::vector<int> trunk;
    if (f.hasStart)
    {
        const Vector2f local = f.startXY - grid.origin;
        if (local.x < 0 || local.y < 0 || local.x > recipe.worldSizeXY.x || local.y > recipe.worldSizeXY.y)
        {
            error = "Automatic river start_xy lies outside the terrain.";
            return false;
        }
        const int x = std::clamp(static_cast<int>(std::lround(local.x / grid.dx)), 0, grid.n - 1);
        const int y = std::clamp(static_cast<int>(std::lround(local.y / grid.dy)), 0, grid.n - 1);
        int i = y * grid.n + x;
        while (true)
        {
            if ((trunk.size() & 16383u) == 0u && grid.Cancelled())
                return false;
            trunk.push_back(i);
            if (grid.receiver[i] == i)
                break;
            i = grid.receiver[i];
        }
    }
    else
    {
        // Rank distinct outlets by area. Seeded variation breaks ties on
        // regular slopes without letting a tiny stream beat a major river.
        int outlet = -1;
        float best = 0.f;
        auto consider = [&](int i) {
            if (static_cast<float>(grid.area[i]) <= threshold)
                return;
            auto bits = recipe.seed ^ f.seedOffset ^ static_cast<std::uint64_t>(i);
            bits = (bits ^ (bits >> 30)) * 0xbf58476d1ce4e5b9ULL;
            bits = (bits ^ (bits >> 27)) * 0x94d049bb133111ebULL;
            const float score = static_cast<float>(grid.area[i]) * (1.f + static_cast<float>(bits >> 56) / 2048.f);
            if (score <= best)
                return;
            for (const auto& other : rivers)
            {
                if (!other.pointsXY.empty() && (other.pointsXY.back() - grid.Position(i)).LengthSQ() < f.width * f.width)
                    return;
            }
            for (int offset : grid.offsets)
            {
                const int j = i + offset;
                if (j >= 0 && j < grid.n * grid.n && grid.receiver[j] == i && static_cast<float>(grid.area[j]) >= threshold)
                {
                    outlet = i;
                    best = score;
                    return;
                }
            }
        };
        for (int x = 0; x < grid.n; ++x)
        {
            consider(x);
            consider(grid.n * (grid.n - 1) + x);
            if (x > 0 && x + 1 < grid.n)
            {
                consider(x * grid.n);
                consider(x * grid.n + grid.n - 1);
            }
        }
        trunk = Trace(grid, outlet, threshold);
    }
    if (grid.Cancelled())
        return false;
    if (trunk.size() < 2)
    {
        error = f.hasStart ? "River start_xy is already on the outlet boundary."
                           : "No distinct river outlet meets threshold_area. Lower it or set start_xy.";
        return false;
    }

    struct Inlet { size_t junction; int cell; };
    std::vector<Inlet> inlets;
    if (f.branches > 0)
    {
        for (size_t i = 1; i + 1 < trunk.size(); ++i)
        {
            for (int offset : grid.offsets)
            {
                const int j = trunk[i] + offset;
                if (j != trunk[i - 1] && grid.receiver[j] == trunk[i] && static_cast<float>(grid.area[j]) >= threshold)
                    inlets.push_back({i, j});
            }
        }
        std::stable_sort(inlets.begin(), inlets.end(), [&](const Inlet& a, const Inlet& b) {
            return grid.area[a.cell] > grid.area[b.cell];
        });
    }

    std::vector<uint8_t> junctions(trunk.size(), 0);
    const size_t first = rivers.size();
    rivers.emplace_back();
    for (const auto& inlet : inlets)
    {
        if (grid.Cancelled())
            return false;
        if (rivers.size() - first - 1 >= static_cast<size_t>(f.branches))
            break;
        // On planar slopes many adjacent pixels have nearly parallel incoming
        // streams. Keep distinct junctions instead of superimposing riverbeds.
        const Vector2f junction = grid.Position(trunk[inlet.junction]);
        auto close = [&](const Vector2f& p) { return (p - junction).LengthSQ() < f.width * f.width; };
        if (close(grid.Position(trunk.front())) || close(grid.Position(trunk.back())) ||
            std::any_of(rivers.begin() + first + 1, rivers.end(), [&](const TerrainPath& path) { return close(path.pointsXY.back()); }))
            continue;
        auto branch = Trace(grid, inlet.cell, threshold);
        if (branch.size() < 3)
            continue;
        branch.push_back(trunk[inlet.junction]);
        const float fraction = static_cast<float>(grid.area[inlet.cell]) / static_cast<float>(grid.area[trunk.back()]);
        const float scale = std::clamp(std::sqrt(fraction), 0.4f, 0.8f);
        auto path = MakePath(grid, index, branch, f.width, scale);
        if ((path.pointsXY.front() - path.pointsXY.back()).Length() < f.width)
            continue;
        junctions[inlet.junction] = 1;
        rivers.push_back(std::move(path));
    }
    rivers[first] = MakePath(grid, index, trunk, f.width, 1.f, junctions);
    if (f.hasStart)
        rivers[first].pointsXY.front() = f.startXY;
    return !grid.Cancelled();
}
} // namespace

bool ApplyTerrainHydrology(const TerrainRecipe& recipe, TerrainCpuField& field, std::vector<float>& h,
    std::vector<TerrainPath>& rivers, std::atomic<bool>* cancelFlag, std::string& error, bool preRoute)
{
    // Natural channels need a route before the wide valley can guide erosion.
    // Uniform channels keep their original post-erosion extraction order.
    auto automatic = [preRoute](const TerrainFeature& f) {
        return f.type == "river" && f.mode == "auto" && f.naturalRiver == preRoute;
    };
    const bool hydraulic = !preRoute && recipe.erosion.hydraulicIterations > 0;
    const bool thermal = !preRoute && recipe.erosion.thermalIterations > 0;
    const bool routing = hydraulic || (thermal && field.masks.count("flow")) ||
        std::any_of(recipe.features.begin(), recipe.features.end(), automatic);
    if (!routing && !thermal)
        return true;
    if (field.resolution < 2 || field.resolution > 2048 ||
        field.worldSizeXY.x <= 0.f || field.worldSizeXY.y <= 0.f ||
        h.size() != static_cast<size_t>(field.resolution) * field.resolution)
    {
        error = "Invalid hydrology grid.";
        return false;
    }
    Drainage grid(field, cancelFlag);
    error = "Cancelled.";
    if (grid.Cancelled())
        return false;
    if ((hydraulic || thermal) && !Erode(recipe.erosion, grid, field, h))
        return false;
    if (routing)
    {
        // Rebuild after thermal relaxation. These channels describe the natural
        // terrain, before any riverbed grading, road excavation or user paint.
        if (!grid.Route(h))
            return false;
        auto& flow = field.masks["flow"];
        flow.resize(h.size());
        const int maxArea = *std::max_element(grid.area.begin(), grid.area.end());
        const float gain = 255.f / std::log(static_cast<float>((std::max)(2, maxArea)));
        for (size_t i = 0; i < h.size(); ++i)
        {
            if ((i & 16383u) == 0u && grid.Cancelled())
                return false;
            flow[i] = static_cast<uint8_t>(std::lround(std::log(static_cast<float>(grid.area[i])) * gain));
        }
        for (size_t i = 0; i < recipe.features.size(); ++i)
            if (automatic(recipe.features[i]) && !ExtractRiver(recipe, i, grid, maxArea, rivers, error))
                return false;
    }
    error.clear();
    return true;
}
} // namespace Aurora
