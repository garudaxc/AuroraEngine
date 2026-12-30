#include "Core/stdheader.h"
#include "Render/Terrain/TerrainRaster.h"
#include "Render/Terrain/TerrainDrainage.h"
#include "Render/MeshGen/SdfNoise.h"

namespace Aurora::TerrainDetail
{
namespace
{
// Change noise axes at each scale so grid-aligned lattice crossings do not
// turn into cross cuts through the whole mountain.
float Relief(V p, std::uint64_t seed)
{
    const V q(.83f*p.x - .56f*p.y, .56f*p.x + .83f*p.y);
    return 2.f * MeshGen::ValueNoise2D(q, seed) - 1.f;
}
} // namespace

bool RaiseRange(Grid& grid, const TerrainFeature& f, const std::vector<V>& spine, std::uint64_t seed,
    std::vector<float>& uplift)
{
    uplift.resize(grid.h.size());
    auto& mountain = grid.Channel("mountain");
    auto& ridge = grid.Channel("ridge");
    // A broad asymmetric envelope supplies potential relief. Spurs are
    // elongated in the fall direction and fade out before the valley floor.
    V axis = spine.back() - spine.front();
    if (axis.LengthSQ() < .001f) axis = spine[1] - spine[0];
    axis.Normalize();
    const V normal(-axis.y, axis.x);
    float length = 0.f;
    for (size_t i = 1; i < spine.size(); ++i) length += (spine[i] - spine[i-1]).Length();
    const float spacing = std::clamp(length / (std::max)(1, f.branches), f.width * .13f, f.width * .7f);
    return Raster(grid, spine, 1.18f * f.width, [&](uint32 i, V p, const Hit& hit) {
        const V q = p / f.width;
        const float broad = Relief(q * 1.75f, seed);
        const float folded = Relief(V(q.y, q.x) * 3.8f, seed+1);
        const float warp = .13f*broad + .05f*folded;
        const float distance = hit.distance / (f.width * (.99f + warp));
        if (distance >= 1.f) return;
        const float t = (float(hit.segment) + hit.t) / float(spine.size()-1);
        const float ends = .66f + .34f * Fade(6.f * (std::min)(t, 1.f-t));
        // Fade the two profile exponents into one near the crest.
        const float slope = Mix(1.f, hit.side > 0.f ? f.leftSlope : f.rightSlope, Fade(5.f * distance));
        const float flank = std::pow(1.f-distance, 1.62f * slope);
        const float toe = Fade((1.f-distance) * 3.5f);
        float spurs = 0.f;
        if (f.branches > 0)
        {
            const V uv(p.Dot(axis)/spacing + .55f*folded, p.Dot(normal)/(f.width*.64f));
            spurs = MeshGen::ValueNoise2D(uv * 1.7f, seed+2) - .5f;
        }
        const float peaks = Relief(q * 3.15f, seed+3) + .45f*Relief(q * 7.7f, seed+4);
        const float detail = Relief(q * 12.f, seed+5) + .55f*Relief(V(q.y,q.x) * 22.f, seed+6);
        const float profile = flank * (1.f + .26f*broad + .19f*peaks + .056f*detail)
            + .41f*spurs*Fade(6.f*distance)*(1.f-distance);
        const float amount = ends * toe * (std::max)(0.f, profile);
        const float h = .69f * f.height * amount;
        // Choose the highest envelope, avoiding stacked peaks where two ranges meet.
        if (h > uplift[i])
        {
            uplift[i] = h;
            mountain[i] = Byte(amount);
            SetLayer(grid.field.featureLayers[i], 0, f.layer);
        }
        ridge[i] = (std::max)(ridge[i], Byte(ends * (1.f-Fade(distance * 9.f))));
    });
}

namespace
{
using Heights = std::vector<float>;

// Work only on height differences when refining the coarse grid. This
// preserves input height ops, external DEM detail and the river guide.
struct Level
{
    uint32 n = 0;
    Heights change;
    float Sample(uint32 x, uint32 y, uint32 size) const
    {
        if (change.empty()) return 0.f;
        const float scale = float(n-1) / (size-1);
        return Location(n, x*scale, y*scale).Read(change.data());
    }
};

// Read the same world-space guides at each resolution. A river is an
// internal drainage boundary for its tributaries, not a deep prefabricated trench.
bool Outlets(Grid& coarse, const TerrainRecipe& recipe, const std::vector<TerrainPath>& rivers, Mask& base)
{
    auto mark = [&](const TerrainPath& path) {
        const auto& f = recipe.features[path.featureIndex];
        std::vector<V> line;
        if (!FitPath(coarse, f, path, line)) return false;
        const auto outlet = [&](uint32 i, V, const Hit&) { base[i] = 1; };
        const float radius = .26f * f.width * path.scale;
        if (coarse.dx == coarse.dy || radius >= .72f * coarse.step)
            return Raster(coarse, line, (std::max)(.72f * coarse.step, radius), outlet);
        // Cover the physical bed, then close sub-cell gaps in grid coordinates.
        // A radius based on the longer axis alone can drain an entire narrow map.
        if (!Raster(coarse, line, radius, outlet)) return false;
        Grid cells = coarse;
        cells.lo = V(0.f, 0.f);
        cells.dx = cells.dy = cells.step = 1.f;
        for (V& p : line)
            p = V((p.x - coarse.lo.x) / coarse.dx, (p.y - coarse.lo.y) / coarse.dy);
        return Raster(cells, line, .72f, outlet);
    };
    for (const auto& path : rivers)
        if (!mark(path)) return false;
    for (size_t i = 0; i < recipe.features.size(); ++i)
    {
        const auto& f = recipe.features[i];
        if (f.type == "river" && !f.naturalRiver && f.mode == "manual" &&
            !mark({i, f.pointsXY, 1.f})) return false;
    }
    return true;
}

// Stream power with area exponent 1/2 and slope exponent 1. The implicit
// downstream-first solve keeps steep reaches stable even for large catchments.
// Eroded material is exported at this scale. MFD handles local sediment later.
bool Incise(Drainage& graph, const Mask& outlets, const Heights& initial, const Heights& activity,
    const Heights& mobility, Heights& z, int steps, float force)
{
    Heights pass(z.size());
    const float cell = std::sqrt(graph.dx * graph.dy);
    for (int step = 0; step < steps; ++step)
    {
        if (!graph.Route(z, nullptr, &outlets, mobility.data())) return false;
        for (int i : graph.order)
        {
            const int j = graph.receiver[i];
            pass[i] = z[i];
            if (i == j || z[i] <= pass[j]) continue;
            const float length = graph.Length(i, j);
            const float areaRoot = cell * std::sqrt(float(graph.area[i]));
            const float lambda = force * activity[i] * areaRoot / length;
            // Relaxation toward the uplift envelope resists retreat of the divides.
            const float u = (std::min)(.065f, force*.25f) * (initial[i]-z[i]);
            pass[i] += (u - lambda * (z[i]-pass[j])) / (1.f+lambda);
        }
        // Let valley walls retreat laterally. Evaluate from an immutable buffer
        // to avoid directional bias, with a larger flux above the slope limit.
        for (int y = 1; y < graph.n-1; ++y)
        {
            if (graph.Cancelled()) return false;
            for (int i = y*graph.n+1; i < (y+1)*graph.n-1; ++i)
            {
                if (outlets[i]) continue;
                float sum = 0.f, excess = 0.f;
                for (int k = 0; k < 8; ++k)
                {
                    const float d = pass[i+graph.offsets[k]]-pass[i];
                    sum += d;
                    excess = (std::max)(excess, -d - graph.lengths[k]*.87f);
                }
                z[i] = pass[i] + activity[i] * Sat(force*6.f) * ((.18f/8.f)*sum - .24f*excess);
            }
        }
    }
    // Spread steep cuts into their banks before the next finer network forms.
    // A symmetric flux with total weight below one avoids overshooting the
    // neighbours. Valley bottoms settle to gentler slopes than mountain tops.
    for (int step = 0; step < steps; ++step)
    {
        pass = z;
        for (int y = 1; y < graph.n-1; ++y)
        {
            if (graph.Cancelled()) return false;
            for (int i = y*graph.n+1; i < (y+1)*graph.n-1; ++i)
            {
                if (outlets[i]) continue;
                float flux = 0.f;
                for (int k = 0; k < 8; ++k)
                {
                    const int j = i+graph.offsets[k];
                    const float drop = z[j]-z[i];
                    const float threshold = graph.lengths[k] * (.30f + .1f*(activity[i]+activity[j]));
                    const float excess = (std::max)(0.f, std::abs(drop) - threshold);
                    flux += std::copysign(excess, drop) * (std::max)(activity[i], activity[j]);
                }
                pass[i] += .104f * Sat(force*8.f) * flux;
            }
        }
        z.swap(pass);
    }
    return !graph.Cancelled();
}

void Smooth(Heights& values, uint32 n)
{
    Heights source = values;
    for (uint32 y = 1; y+1 < n; ++y)
    for (uint32 i = y*n+1; i < (y+1)*n-1; ++i)
        values[i] = (4.f*source[i] + 2.f*(source[i-1]+source[i+1]+source[i-n]+source[i+n])
            + source[i-n-1]+source[i-n+1]+source[i+n-1]+source[i+n+1]) * .0625f;
}

// Order channels from headwaters to outlets (Strahler). Confluences of
// significant tributaries split catchments. Follow the largest upstream
// contribution through a junction to keep the trunk's label continuous.
bool Classify(Drainage& graph, const Heights& z, const Mask& outlets, const Heights& mobility,
    Heights& channels, Heights& divides)
{
    if (!graph.Route(z, nullptr, &outlets, mobility.data())) return false;
    std::vector<int> trunk(z.size(), -1), basin(z.size(), -1);
    Mask order(z.size()), second(z.size());
    const float cellArea = graph.dx * graph.dy;
    const float threshold = (std::max)(32.f, 6.f * cellArea);
    for (auto it = graph.order.rbegin(); it != graph.order.rend(); ++it)
    {
        const int i = *it, j = graph.receiver[i];
        if (graph.area[i]*cellArea < threshold) continue;
        if (order[i] == second[i]) ++order[i];
        channels[i] = Sat(.2f + .18f*order[i] + .08f*std::log2(graph.area[i]*cellArea/threshold));
        if (i == j) continue;
        if (trunk[j] < 0 || graph.area[i] > graph.area[trunk[j]]) trunk[j] = i;
        if (order[i] > order[j])
        {
            second[j] = order[j];
            order[j] = order[i];
        }
        else second[j] = (std::max)(second[j], order[i]);
    }
    for (int i : graph.order)
    {
        const int j = graph.receiver[i];
        if (outlets[i]) channels[i] = 1.f;
        basin[i] = i == j || (trunk[j] != i && graph.area[i]*cellArea >= 4.f*threshold) ? i : basin[j];
    }
    // Do not label every individual pixel draining directly to an edge as a divide.
    for (int y = 1; y < graph.n-1; ++y)
    for (int i = y*graph.n+1; i < (y+1)*graph.n-1; ++i)
    {
        if (channels[i] > 0.f || graph.area[basin[i]]*cellArea < 4.f*threshold) continue;
        for (int k = 0; k < 4; ++k)
        {
            const int b = basin[i+graph.offsets[k]];
            if (b == basin[i] || graph.area[b]*cellArea < 4.f*threshold) continue;
            divides[i] = 1.f;
            break;
        }
    }
    return !graph.Cancelled();
}
} // namespace

bool EvolveWatersheds(Grid& g, const TerrainRecipe& recipe, const std::vector<TerrainPath>& rivers)
{
    Level previous;
    Heights channels, divides;
    const auto& erosion = recipe.erosion;
    const bool enabled = erosion.hydraulicIterations > 0 && erosion.strength > 0.f;
    const auto mountain = g.field.masks.find("mountain");
    const uint32 last = (std::min)(g.n, 513u);
    for (uint32 n : {(last+3)/4, (last+1)/2, last})
    {
        if (n < 2 || (!enabled && n < last)) continue;
        TerrainCpuField field;
        field.worldOriginXY = g.field.worldOriginXY;
        field.worldSizeXY = g.field.worldSizeXY;
        field.resolution = n;
        const size_t count = size_t(n)*n;
        Heights initial(count), z(count), activity(count), mobility(count);
        Mask outlets(count);
        Grid coarse{field, z, g.cancel, g.error};
        Drainage graph(field, g.cancel);
        if (!Outlets(coarse, recipe, rivers, outlets)) return false;
        for (uint32 y = 0; y < n; ++y)
        {
            if (g.Cancelled()) return false;
            for (uint32 x = 0; x < n; ++x)
            {
                const uint32 i = y*n+x;
                const V p = coarse.XY(x,y);
                const Location pos = g.At(p);
                initial[i] = pos.Read(g.h.data());
                // Local resistance breaks D8 alignment. Correlated patches
                // let neighbouring streams converge into common hollows.
                const V cell{float(x), float(y)};
                mobility[i] = .58f + .84f * MeshGen::ValueNoise2D(cell, recipe.seed+241u)
                    + .27f * Relief(cell * .23f, recipe.seed+242u);
                if (mountain != g.field.masks.end())
                    activity[i] = Fade(pos.Read(mountain->second.data()) / 85.f);
            }
        }
        Smooth(initial,n);
        for (uint32 y = 0; y < n; ++y)
        for (uint32 x = 0; x < n; ++x)
        {
            const uint32 i = y*n+x;
            z[i] = initial[i]+previous.Sample(x,y,n);
            if (x == 0 || y == 0 || x+1 == n || y+1 == n) continue;
            const float dx = (initial[i+1]-initial[i-1]) / (2.f*graph.dx);
            const float dy = (initial[i+n]-initial[i-n]) / (2.f*graph.dy);
            activity[i] = (std::max)(activity[i], Fade((std::sqrt(dx*dx+dy*dy)-.09f)/.37f));
        }
        Smooth(activity,n);
        if (enabled)
        {
            const int steps = (std::min)(erosion.hydraulicIterations, 16);
            const float scale = n==last ? .69f : (previous.change.empty() ? .56f : .6f);
            if (!Incise(graph, outlets, initial, activity, mobility, z, steps, erosion.strength*scale))
                return g.Fail("Cancelled.");
        }
        if (n == last)
        {
            channels.resize(count);
            divides.resize(count);
            if (!Classify(graph, z, outlets, mobility, channels, divides)) return g.Fail("Cancelled.");
            for (size_t i = 0; i < count; ++i)
            {
                // On flat ground the flood order alone can create artificial
                // divides. Keep the through channels, suppress the divides.
                divides[i] *= activity[i];
                if (!outlets[i]) channels[i] *= (std::max)(activity[i], Fade(channels[i]));
            }
            Smooth(channels,n);
            Smooth(divides,n);
        }
        for (size_t i = 0; i < count; ++i) z[i] -= initial[i];
        Smooth(z,n);
        previous = {n,std::move(z)};
    }
    auto& channel = g.Channel("channel");
    auto& divide = g.Channel("divide");
    const float scale = float(last-1)/(g.n-1);
    for (uint32 y = 0; y < g.n; ++y)
    {
        if (g.Cancelled()) return false;
        for (uint32 x = 0; x < g.n; ++x)
        {
            const uint32 i = y*g.n+x;
            const Location pos(last,x*scale,y*scale);
            g.h[i] = std::clamp(g.h[i]+pos.Read(previous.change.data()),g.field.minHeight,g.field.maxHeight);
            channel[i] = Byte(pos.Read(channels.data()));
            divide[i] = Byte(pos.Read(divides.data()));
        }
    }
    return true;
}
} // namespace Aurora::TerrainDetail
