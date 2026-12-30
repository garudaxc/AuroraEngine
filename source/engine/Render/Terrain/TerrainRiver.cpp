#include "Core/stdheader.h"
#include "Render/Terrain/TerrainRaster.h"
#include "Render/MeshGen/SdfNoise.h"

namespace Aurora::TerrainDetail
{
namespace
{
// A cut is always measured against the input of this pass, never against
// a previously lowered branch. Round the seam where two cuts are comparable.
float JoinCuts(float a, float b)
{
    const float k = .35f * (std::min)(a, b);
    if (k <= 0.f) return (std::max)(a, b);
    const float t = Sat(1.f - std::abs(a - b) / k);
    return (std::max)(a, b) + .25f * k * t * t;
}

float Noise(V p, float metres, std::uint64_t seed)
{
    return 2.f * MeshGen::ValueNoise2D(p / metres, seed) - 1.f;
}

struct Station
{
    float arc = 0.f, ground = 0.f, level = 0.f, bend = 0.f, width = 1.f, depth = 1.f;
};

// A guide running across a hillside needs to sit below the downhill bank.
// Sample a band outside the bed so a single pit cannot lower the whole reach.
float LowerBank(const Grid& g, V p, V tangent, float half)
{
    const V normal = V(-tangent.y, tangent.x) * (half / (std::max)(.001f, tangent.Length()));
    float lower = g.field.maxHeight;
    for (float side : {-1.f, 1.f})
    {
        float crest = g.field.minHeight;
        for (float distance : {1.15f, 1.4f, 1.7f, 2.f})
            crest = (std::max)(crest, g.At(p + normal * (distance * side)).Read(g.h.data()));
        lower = (std::min)(lower, crest);
    }
    return lower;
}

void JoinTributary(const TerrainCpuField& field, const std::vector<V>& line,
    std::vector<Station>& sections, float width, float depth)
{
    float best = width * .5f, level = 0.f, outletDepth = 0.f;
    bool joined = false;
    for (const auto& trunk : field.paths)
    {
        if (trunk.type != "river") continue;
        for (size_t j = 1; j < trunk.points.size(); ++j)
        {
            const auto& a = trunk.points[j - 1];
            const auto& b = trunk.points[j];
            const V v(b.x - a.x, b.y - a.y), delta = line.back() - V(a.x, a.y);
            const float t = Sat(delta.Dot(v) / (std::max)(1e-8f, v.LengthSQ()));
            const float dist = (delta - v * t).Length();
            if (dist >= best) continue;
            joined = true;
            best = dist;
            level = Mix(a.z, b.z, t) - field.worldOriginZ;
            outletDepth = trunk.depth;
            if (!trunk.depthScales.empty())
                outletDepth *= Mix(trunk.depthScales[j - 1], trunk.depthScales[j], t);
        }
    }
    if (!joined) return;
    // Ease the approach to the junction over several channel widths.
    for (size_t i = sections.size(); i-- > 0;)
    {
        Station& s = sections[i];
        const float blend = 1.f - Fade((sections.back().arc - s.arc) / (2.5f * width));
        s.level = Mix(s.level, level, blend);
        if (i + 1 < sections.size()) s.level = (std::max)(s.level, sections[i+1].level);
        s.depth = Mix(s.depth, std::clamp(outletDepth / depth, .7f, 1.6f), blend);
        s.width *= 1.f + .24f * blend;
    }
}

bool ShapePath(Grid& g, const TerrainFeature& f, const TerrainPath& path, std::uint64_t seed,
    bool valleyPass, std::vector<float>& cuts)
{
    const float width = f.width * path.scale, depth = f.depth * path.scale;
    if (depth >= g.field.maxHeight - g.field.minHeight)
        return g.Fail("River depth exceeds the height range.");
    std::vector<V> line;
    if (!FitPath(g, f, path, line)) return false;
    std::vector<Station> sections(line.size());
    TerrainProfile profile{f.type, path.featureIndex, {}, width, depth};
    for (size_t i = 0; i < line.size(); ++i)
    {
        auto& s = sections[i];
        if (i) s.arc = sections[i-1].arc + (line[i] - line[i-1]).Length();
        s.ground = g.At(line[i]).Read(g.h.data());
        profile.points.emplace_back(line[i].x, line[i].y, s.ground + g.field.worldOriginZ);
    }
    const auto area = f.mode == "auto" ? RiverSectionScales(g.field, profile) : std::vector<float>{};
    for (size_t i = 0; i < line.size(); ++i)
    {
        auto& s = sections[i];
        const size_t a = i > 3 ? i - 3 : 0, b = (std::min)(i + 3, line.size() - 1);
        const V u = line[i] - line[a], v = line[b] - line[i];
        s.bend = std::clamp(1.6f * (u.x*v.y - u.y*v.x) / (std::max)(.001f, u.Length()*v.Length()), -1.f, 1.f);
        const float grade = std::abs(sections[b].ground - sections[a].ground) / (sections[b].arc - sections[a].arc);
        const float head = Fade(s.arc / (4.f * width));
        const float growth = area.empty() ? Mix(.52f, 1.f, head) : area[i];
        const float reach = Noise(line[i], 2.1f * width, seed);
        s.width = growth * (1.f + .31f * reach + .16f * Noise(line[i], width, seed+1))
            * (1.f - .36f * Fade(grade));
        s.width = (std::max)(s.width, (std::min)(1.f, 3.f * g.step / width));
        s.depth = (.58f + .42f * growth) * (.86f - .15f * reach + .12f * Noise(line[i], width, seed+2));
        // Keep the reference surface close to local ground at steep cascades.
        // A shallow pool is preferable to excavating a sill in one narrow cut.
        const float local = .25f * (sections[i ? i-1 : i].ground + 2.f*s.ground +
            sections[(std::min)(i+1, line.size()-1)].ground);
        s.level = std::clamp(local - .1f * depth, s.ground - .35f * depth, s.ground + .28f * depth);
        if (!valleyPass)
        {
            const V tangent = line[(std::min)(i+1, line.size()-1)] - line[i ? i-1 : i];
            const float bank = LowerBank(g, line[i], tangent, .5f * s.width * width);
            // Limit extra excavation at cliffs and preserve the natural cascade.
            s.level = (std::min)(s.level, (std::max)(bank - .28f * depth, s.ground - 2.f * depth));
        }
        s.level = (std::max)(s.level, g.field.minHeight + depth);
        if (i) s.level = (std::min)(s.level, sections[i-1].level);
    }
    if (!valleyPass)
    {
        JoinTributary(g.field, line, sections, width, depth);
        for (size_t i = 0; i < line.size(); ++i)
        {
            profile.points[i].z = sections[i].level + g.field.worldOriginZ;
            profile.sectionScales.push_back(sections[i].width);
            profile.depthScales.push_back(sections[i].depth);
        }
        g.field.paths.push_back(std::move(profile));
    }

    auto& bed = g.Channel("riverbed");
    auto& bank = g.Channel("riverbank");
    auto& exclusion = g.Channel("vegetation_exclusion");
    const float radius = valleyPass ? 3.6f * width : 2.f * width + 1.7f * (std::max)(g.step, f.falloff);
    return Raster(g, line, radius, [&](uint32 i, V p, const Hit& hit) {
        const auto& a = sections[hit.segment];
        const auto& b = sections[hit.segment + 1];
        const float level = Mix(a.level, b.level, hit.t);
        const float ground = Mix(a.ground, b.ground, hit.t);
        const float half = .5f * width * Mix(a.width, b.width, hit.t);
        const float d = depth * Mix(a.depth, b.depth, hit.t);
        const float dist = hit.distance;
        if (valleyPass)
        {
            // Broad valley, lower floodplain, and a shallow runoff guide.
            // Distribute the extra cut through a reverse grade across the valley.
            const float spread = (width + 2.f * half) * (1.f + .16f * Noise(p, 2.f*width, seed+3));
            const float valley = 1.f - Fade(dist / spread);
            const float plain = 1.f - Fade(dist / (.58f * spread));
            const float sill = (std::max)(0.f, ground - level - .35f * depth);
            const float cut = d * (.25f * valley + .28f * plain + .18f * (1.f - Fade(dist / half)))
                + .78f * sill * plain;
            cuts[i] = JoinCuts(cuts[i], cut);
            return;
        }

        // Positive signed distance is left of flow. A left bend carries a
        // shallow bar on the left and pushes the deep thread to the right.
        const float bend = Mix(a.bend, b.bend, hit.t);
        const float broad = Noise(p, width * .83f, seed+4);
        const float fine = Noise(p, width * .32f, seed+5);
        const float lateral = std::copysign(dist, hit.side) / (half * (1.f + .14f*broad + .07f*fine));
        const float bar = bend * std::clamp(lateral, -1.f, 1.f);
        const float offset = std::abs(lateral + .23f*bend - .09f*broad);
        const float flank = (std::max)(g.step, f.falloff * (1.f + .38f*bar + .25f*broad));
        const float channel = 1.f - Fade(offset / 1.28f);
        const float shore = 1.f - Fade((dist - .55f*half) / (.65f * half + flank));
        const float relief = d * (.74f * channel + .26f * shore) * (1.f - .25f*bar + .055f*fine);
        const float crossSlope = std::clamp(g.h[i] - ground, -1.6f*d, 1.25f*d);
        const float lowSide = Fade((level + .45f*d - g.h[i]) / d);
        const float cut = (relief + (ground - level + crossSlope) * (.6f*channel + .4f*shore))
            * (1.f - lowSide * Fade((std::abs(lateral) - .25f) / .8f));
        cuts[i] = JoinCuts(cuts[i], (std::max)(0.f, cut));

        const float relative = (g.h[i] - cuts[i] - level) / d;
        const float wall = Fade(relative / .7f) * Fade((std::abs(lateral) - .25f) / .5f);
        const float core = (1.f - Fade((std::abs(lateral) - .55f) / .56f)) * (1.f - wall);
        const float margin = (1.f - core) * shore;
        bed[i] = (std::max)(bed[i], Byte(core));
        bank[i] = (std::max)(bank[i], Byte(margin));
        exclusion[i] = (std::max)(exclusion[i], Byte(core + .75f * margin));

        // Sorting varies in patches, independent of geometric mask boundaries.
        const float patch = Noise(p, (std::max)(g.step, width*.14f), seed+6);
        const float wet = 1.f - Fade((relative + .5f) / 1.15f);
        const float extent = .35f * bar + .32f * broad + .28f * fine + .14f * patch;
        const float thread = 1.f - Fade(offset / .85f);
        const float footprint = 1.f - Fade((std::abs(lateral) - .22f - extent) / (1.f + .65f*flank/half));
        // Retain some of the local substrate even below the deepest deposits.
        const float cover = .95f * Sat(footprint * (.46f + .51f*wet + .12f*fine + .09f*patch) + .08f*thread);
        const uint8_t opacity = (std::max)(Byte(cover), uint8_t(core + margin > 0.f));
        if (!opacity) return;
        // Keep a finer, more continuous dark deposit in the deep thread.
        // Interpolate the sediment mix where the two reaches overlap.
        float gravel = .43f + .24f*bar + .26f*broad - .28f*fine + .18f*patch + .12f*(1.f-wet);
        gravel = Mix(gravel, .3f + .15f*broad - .1f*fine + .06f*patch, thread);
        const float old = g.field.riverCover[i];
        const float share = opacity * opacity / (opacity * opacity + old * old);
        g.field.riverGravel[i] = Byte(Mix(g.field.riverGravel[i] / 255.f, Sat(gravel), share));
        if (opacity <= old) return;
        g.field.riverCover[i] = opacity;
        SetLayer(g.field.featureLayers[i], 2, f.bedLayer);
        SetLayer(g.field.featureLayers[i], 4, f.bankLayer);
    });
}
} // namespace

bool ShapeNaturalRivers(Grid& g, const TerrainRecipe& recipe, const std::vector<TerrainPath>& paths, bool valleyPass)
{
    std::vector<float> cuts(g.h.size());
    if (!valleyPass)
    {
        g.field.riverCover.resize(g.h.size());
        g.field.riverGravel.resize(g.h.size());
    }
    for (const auto& path : paths)
    {
        const auto& f = recipe.features[path.featureIndex];
        if (!f.naturalRiver) continue;
        const auto seed = FeatureSeed(recipe, path.featureIndex);
        if (!ShapePath(g, f, path, seed, valleyPass, cuts)) return false;
    }
    for (size_t i = 0; i < g.h.size(); ++i)
        g.h[i] = (std::max)(g.field.minHeight, g.h[i] - cuts[i]);
    return !g.Cancelled();
}
} // namespace Aurora::TerrainDetail
