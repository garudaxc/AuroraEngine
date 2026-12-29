#include "ShoulderGroom.h"
#include "Math/Vector.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace Aurora::HairSample
{
namespace
{
using V = Vector3f;
constexpr int Knots = 12;
using Guide = V[Knots];

// Half of a shoulder-length cut, ordered from the cheek to the nape.
// Millimetres, +Y facing the lens. The last knots turn back towards the
// neck. The temple layer stops higher where it rests on the shoulder.
constexpr unsigned FringeLocks = 13;
constexpr unsigned FringeStride = 8;
constexpr unsigned Locks = 223;
constexpr unsigned InnerLanes = 64;
constexpr unsigned GuideSamples = 16;
constexpr unsigned GuideCount = 2 * (Locks + FringeLocks + InnerLanes);
static_assert(GuideCount == 600 && sizeof(GuidePoint) == 16 && sizeof(GuideBinding) == 16);

struct Section
{
    unsigned first, size;
    float region;
};

// In each section the negative-X guides precede the positive-X guides.
constexpr Section Outer{0, Locks, 0.f};
constexpr Section Bangs{2 * Locks, FringeLocks, 1.f};
constexpr Section Inner{2 * (Locks + FringeLocks), InnerLanes, 2.f};

const Guide Bob[] = {
    {{0, 58, 1349}, {16, 76, 1346}, {34, 84, 1328}, {46, 81, 1303},
     {53, 73, 1272}, {54, 76, 1244}, {52, 80, 1215}, {54, 82, 1187},
     {56, 84, 1160}, {50, 87, 1138}, {40, 87, 1122}, {32, 85, 1113}},
    {{0, 48, 1361}, {24, 65, 1358}, {45, 74, 1338}, {58, 70, 1309},
     {65, 63, 1276}, {64, 66, 1244}, {62, 70, 1213}, {64, 74, 1181},
     {65, 76, 1153}, {60, 79, 1128}, {49, 79, 1110}, {37, 80, 1104}},
    {{0, 31, 1370}, {25, 42, 1369}, {52, 48, 1350}, {69, 47, 1318},
     {76, 44, 1281}, {77, 46, 1247}, {77, 49, 1212}, {80, 53, 1180},
     {80, 56, 1150}, {73, 62, 1123}, {61, 69, 1108}, {47, 75, 1101}},
    {{0, 14, 1374}, {28, 18, 1373}, {56, 24, 1354}, {75, 24, 1322},
     {82, 20, 1284}, {85, 18, 1249}, {87, 22, 1215}, {88, 26, 1184},
     {88, 32, 1157}, {84, 44, 1132}, {76, 54, 1117}, {65, 65, 1108}},
    {{0, 1, 1376}, {29, -4, 1374}, {57, -6, 1357}, {76, -6, 1326},
     {85, -8, 1290}, {90, -10, 1252}, {92, -9, 1219}, {94, -8, 1190},
     {94, -5, 1166}, {91, 1, 1149}, {86, 10, 1138}, {80, 18, 1130}},
    {{0, -14, 1376}, {28, -23, 1373}, {57, -31, 1357}, {76, -35, 1328},
     {85, -38, 1293}, {87, -41, 1256}, {89, -44, 1224}, {91, -48, 1191},
     {91, -54, 1165}, {87, -60, 1144}, {80, -66, 1131}, {72, -71, 1123}},
    {{0, -24, 1374}, {26, -43, 1370}, {51, -60, 1354}, {68, -68, 1325},
     {75, -74, 1291}, {78, -78, 1255}, {80, -82, 1222}, {82, -86, 1189},
     {81, -90, 1163}, {76, -92, 1138}, {67, -93, 1120}, {58, -92, 1110}},
    {{0, -28, 1373}, {18, -57, 1367}, {36, -81, 1349}, {47, -95, 1323},
     {52, -102, 1289}, {54, -105, 1253}, {56, -108, 1219}, {57, -111, 1187},
     {55, -113, 1158}, {52, -112, 1134}, {46, -108, 1113}, {40, -102, 1102}},
    {{0, -31, 1372}, {10, -63, 1365}, {18, -90, 1345}, {24, -106, 1319},
     {27, -114, 1286}, {28, -116, 1250}, {29, -118, 1215}, {31, -120, 1184},
     {30, -121, 1156}, {27, -119, 1131}, {24, -114, 1110}, {20, -106, 1099}},
    {{0, -33, 1372}, {0, -66, 1364}, {0, -93, 1344}, {0, -110, 1318},
     {0, -118, 1285}, {0, -120, 1249}, {0, -122, 1214}, {0, -124, 1182},
     {0, -125, 1154}, {0, -123, 1129}, {0, -118, 1108}, {0, -109, 1098}},
};

struct Random
{
    uint32_t state;
    float Unit()
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) / 16777216.f;
    }
    float Signed() { return 2.f * Unit() - 1.f; }
};

float Ramp(float a, float b, float x)
{
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

V Sample(const Guide& g, float u)
{
    const int i = (std::min)(static_cast<int>(u), Knots - 2);
    const float t = u - i;
    const V& a = g[i], &b = g[i + 1];
    const V da = (b - g[(std::max)(0, i - 1)]) * .5f;
    const V db = (g[(std::min)(Knots - 1, i + 2)] - a) * .5f;
    return a + (b - a) * (t * t * (3.f - 2.f * t)) + (da * (1.f - t) - db * t) * (t * (1.f - t));
}

V SurfaceNormal(V p)
{
    V n(p.x, .86f * (p.y + 12.f), (std::max)(0.f, p.z - 1288.f));
    n.Normalize();
    return n;
}

// A separate, forward-combed section. The part fans out into locks with
// staggered ends, leaving small gaps across the eyebrows. The longer outer
// locks curve past the temples and join the main cut.
void Fringe(Guide& g, unsigned lock, float side, float spread, Random& tuft, Random& fibre)
{
    const float distance = (static_cast<float>(lock) + .5f) / FringeLocks;
    const float outer = Ramp(.60f, 1.f, distance);
    const float x = distance * 56.f + 1.45f * tuft.Signed();
    const float swept = 2.5f * tuft.Signed() + 1.4f;
    const float endZ = 1273.f + 3.f * tuft.Signed() + 3.1f * fibre.Signed() - 31.f * outer;
    const float loft = 2.8f * tuft.Signed() + 2.f * fibre.Signed();
    const float base = 17.f + 13.f * fibre.Signed();
    for (int j = 0; j < Knots; ++j)
    {
        const float t = static_cast<float>(j) / (Knots - 1);
        const float fan = .26f + .74f * std::sin(1.57f * t);
        const float tip = Ramp(.58f, 1.f, t);
        const float sweep = std::sin(3.14159f * t);
        const float px = side * x * fan + swept * t - 7.f * (1.f - t) - 4.f * sweep
                       + side * 2.4f * std::sin(distance * 10.f + side) * tip
                       + spread * (5.f - 3.75f * tip);
        const float y = base + (99.f - base) * std::sin(1.57f * t);
        const float py = y - .0074f * px * px + loft + sweep * 4.f - (8.f + 2.f * outer) * tip;
        const float pz = 1375.f - .009f * base * base - 12.f * t
                       - (1363.f - .009f * base * base - endZ) * t * t - .006f * px * px * sweep;
        g[j] = V(px, py, pz);
    }
}

GuideBinding Bind(Section section, unsigned side, unsigned lock, float offset)
{
    const unsigned a = section.first + side * section.size + lock;
    const bool next = !lock || (offset >= 0.f && lock + 1 < section.size);
    return {a, next ? a + 1 : a - 1, std::abs(offset), 0};
}

void Comb(unsigned strand, unsigned count, GroomPoint* dst, GuideBinding* binding = nullptr)
{
    // Distribute both the fringe and the body throughout the strand indices
    // so a lower strand budget keeps the same silhouette.
    const bool fringe = strand % FringeStride == 0;
    const unsigned index = fringe ? strand / FringeStride : strand - strand / FringeStride - 1u;
    const float side = (index & 1u) ? 1.f : -1.f;
    const unsigned lock = (index / 2u * 137u) % (fringe ? FringeLocks : Locks);
    Random tuft{10177u + (2 * lock + (side > 0.f ? 1u : 0u)) * 2654435769u};
    Random fibre{71299u + strand * 2246822519u};
    const bool undercoat = !fringe && (index / 2u) % 4u == 2u;
    const bool loose = !undercoat && fibre.Unit() < .024f;
    const float phase = 6.2831853f * tuft.Unit();
    const float lift = tuft.Signed();
    const float depth = undercoat ? -3.2f + 1.5f * fibre.Signed() :
                                     4.f * lift + 2.4f * fibre.Signed() + (loose ? 4.f : 0.f);
    const float ripple = 6.2831853f * fibre.Unit();
    const float tint = (.78f + .1f * tuft.Signed() + .09f * fibre.Signed()) * (1.f + .19f * lift);
    const float radius = ((fringe ? .052f : .058f) + .011f * fibre.Signed()) * (loose ? .59f : 1.f);
    // Both the fringe spread and the body drift consume this same RNG draw.
    const float spread = fibre.Signed();
    const float layer = std::fmod((index / 8u + 1u) * .61803399f, 1.f);
    const float lane = undercoat ? 1.75f + 7.25f * layer : (lock + .5f) * 9.f / Locks;
    const float drift = .14f * spread;
    if (binding)
    {
        if (undercoat)
        {
            // The interior uses its own continuous lanes, unrelated to the
            // outer lock number. Interpolate between adjacent bin centres.
            const float u = std::clamp((lane + drift - 1.75f) * (InnerLanes / 7.25f) - .5f,
                                       0.f, static_cast<float>(InnerLanes - 1));
            const unsigned nearest = static_cast<unsigned>(u + .5f);
            *binding = Bind(Inner, index & 1u, nearest, u - nearest);
        }
        else
        {
            // Keep most of the motion of this lock. Blend towards the next
            // one in the direction the individual fibre fans out.
            *binding = Bind(fringe ? Bangs : Outer, index & 1u, lock, .38f * (fringe ? side : 1.f) * spread);
        }
    }
    if (!dst) return;

    Guide g;
    if (fringe)
        Fringe(g, lock, side, spread, tuft, fibre);
    else
    {
        // Spread the interior uniformly from temple to nape. Keeping this
        // layer independent of the outer locks prevents coincident gaps.
        const float face = 1.f - Ramp(0.f, 1.6f, lane);
        const float shortLayer = face * (9.f + 18.f * tuft.Unit());
        const float cut = shortLayer + 8.f * tuft.Signed() + 6.f * fibre.Signed() + (loose ? 10.f : 0.f);
        const float sweep = 3.2f * tuft.Signed() + 1.2f * fibre.Signed();
        const float volume = Ramp(4.8f, 7.8f, lane);
        const float root = fibre.Signed();
        for (int j = 0; j < Knots; ++j)
        {
            const float s = static_cast<float>(j);
            const float drop = Ramp(2.f, 7.f, s);
            const float turn = Ramp(7.f, 11.f, s);
            const float cling = undercoat ? 0.f : .57f * Ramp(6.f, 11.f, s);
            const float u = std::clamp(lane + drift * (1.f - cling), 0.f, 9.f);
            const unsigned k = (std::min)(static_cast<unsigned>(u), 8u);
            V p = V::Lerp(Bob[k][j], Bob[k + 1][j], u - static_cast<float>(k));
            const float crown = 1.f - Ramp(0.f, 3.4f, s);
            p.x = side * p.x - (4.f + .065f * p.y) * crown;
            p.x += 4.f * root * crown + sweep * Ramp(0.f, 3.f, s);
            p.z += 1.8f * std::sin(phase + .71f * s) + cut * Ramp(6.f, 11.f, s);
            p.y += 3.f * root * crown + face * side * 2.5f;
            // Carry separate locks down the cheeks, bending in just once.
            const float bend = std::sin(.71f * s + phase);
            p.x += (2.7f * bend + 2.f * std::sin(2.1f * lane + s * .44f)) * drop;
            p.y += 3.5f * drop * std::cos(.67f * s + phase);
            p.x += side * turn * 4.1f * std::sin(phase);
            // Round the occiput over the raised rim of the studio headgear.
            const float cap = volume * Ramp(0.f, 1.8f, s) * (1.f - Ramp(2.f, 5.f, s));
            p.z += 7.f * cap;
            p.y -= volume * (5.f * turn + 5.f * Ramp(0.f, 2.f, s)) + 4.f * cap;
            p.x -= side * face * (3.f + 1.5f * side) * Ramp(1.f, 4.f, s) * (1.f - turn);
            p.x += face * sweep * 1.7f * turn;
            p += SurfaceNormal(p) * (depth * Ramp(0.f, 1.6f, s));
            // Lift the hem where the two curtains skim the raised shoulder.
            const float shoulder = Ramp(3.65f, 4.45f, lane) * (1.f - Ramp(4.72f, 6.35f, lane));
            p.z += turn * shoulder * 23.f;
            g[j] = p;
        }
    }

    for (unsigned j = 0; j < count; ++j)
    {
        const float t = static_cast<float>(j) / static_cast<float>(count - 1u);
        const float s = (Knots - 1) * t;
        V p = Sample(g, s);
        const float fly = (loose ? 1.6f : .53f) * Ramp(0.f, 1.5f, s) * (1.f + .7f * t);
        p.x += fly * std::sin(1.76f * s + ripple);
        p.y += fly * .9f * std::cos(1.9f * s + ripple);
        p.z += fly * .55f * std::sin(2.f * s + ripple);
        if (loose)
            p += SurfaceNormal(p) * (5.f * Ramp(1.f, 5.f, s) * (.5f + .5f * std::cos(.9f * s + ripple)));
        V n = SurfaceNormal(p);
        n += V(n.y, -n.x, 0.f) * (.23f * Ramp(1.f, 4.f, s) * std::sin(s * .73f + phase));
        n.Normalize();
        const float tip = 1.f - .975f * Ramp(fringe ? .76f : .84f, 1.f, t);
        const float tone = tint * (.60f + .40f * Ramp(0.f, 1.8f, s)) * (1.f + .08f * std::sin(s * .72f + phase));
        const float body = undercoat ? 1.3f + 1.9f * Ramp(1110.f, 1180.f, p.z) : 1.f;
        const float emerge = .03f + .97f * Ramp(0.f, .72f, s);
        const float width = radius * .001f * tip * body * emerge;
        dst[j] = {p.x * .001f, p.y * .001f, p.z * .001f, width,
                  n.x, n.y, n.z, tone * (undercoat ? .54f : 1.f)};
    }
}
} // namespace

std::vector<GroomPoint> MakeShoulderGroom(unsigned strandCount, unsigned pointsPerStrand)
{
    if (pointsPerStrand < 2) return {};
    std::vector<GroomPoint> points(static_cast<size_t>(strandCount) * pointsPerStrand);
    for (unsigned i = 0; i < strandCount; ++i)
        Comb(i, pointsPerStrand, points.data() + static_cast<size_t>(i) * pointsPerStrand);
    return points;
}

GuideData MakeGuides(unsigned strandCount)
{
    GuideData result;
    result.rest.resize(GuideCount * GuideSamples);
    result.bindings.resize(strandCount);
    result.neighbours.resize(GuideCount);

    // A fixed population keeps the simulation identical at every render
    // density. Seven complete cycles of the paired body locks and undercoat
    // yield 21 representatives per outer guide. Average at the same t used
    // by the render groom, so fine ripple and flyaways stay on the fibres.
    constexpr unsigned Population = FringeStride * 2 * Locks * 4;
    std::array<unsigned, GuideCount> counts{};
    GroomPoint samples[GuideSamples];
    for (unsigned i = 0; i < Population; ++i)
    {
        GuideBinding binding;
        Comb(i, GuideSamples, samples, &binding);
        if (i < strandCount) result.bindings[i] = binding;
        ++counts[binding.a];
        auto* guide = result.rest.data() + binding.a * GuideSamples;
        for (unsigned j = 0; j < GuideSamples; ++j)
        {
            guide[j].x += samples[j].x;
            guide[j].y += samples[j].y;
            guide[j].z += samples[j].z;
        }
    }
    for (unsigned i = Population; i < strandCount; ++i)
        Comb(i, 0, nullptr, &result.bindings[i]);

    for (const Section section : {Outer, Bangs, Inner})
    {
        for (unsigned i = section.first; i < section.first + 2 * section.size; ++i)
        {
            const bool last = (i - section.first + 1) % section.size == 0;
            result.neighbours[i] = last ? i - 1 : i + 1;
            const float inv = 1.f / counts[i];
            auto* guide = result.rest.data() + i * GuideSamples;
            for (unsigned j = 0; j < GuideSamples; ++j)
            {
                guide[j].x *= inv;
                guide[j].y *= inv;
                guide[j].z *= inv;
                guide[j].region = section.region;
            }
        }
    }
    return result;
}

namespace
{
bool ValidateGuides(std::string& error, unsigned strandCount, unsigned pointsPerStrand)
{
    const auto data = MakeGuides(strandCount);
    if (data.rest.size() != GuideCount * GuideSamples || data.bindings.size() != strandCount ||
        data.neighbours.size() != GuideCount)
    {
        error = "Invalid simulation guide dimensions.";
        return false;
    }
    const auto position = [&](unsigned guide, unsigned j) {
        const auto& p = data.rest[guide * GuideSamples + j];
        return V(p.x, p.y, p.z);
    };
    for (unsigned g = 0; g < GuideCount; ++g)
    {
        const Section section = g < Bangs.first ? Outer : g < Inner.first ? Bangs : Inner;
        const unsigned neighbour = data.neighbours[g];
        const unsigned first = g - (g - section.first) % section.size;
        if (neighbour < first || neighbour >= first + section.size || (neighbour + 1 != g && neighbour != g + 1))
        {
            error = "Invalid simulation guide neighbour.";
            return false;
        }
        for (unsigned j = 0; j < GuideSamples; ++j)
        {
            const float length = j ? (position(g, j) - position(g, j - 1)).Length() : 0.f;
            if (data.rest[g * GuideSamples + j].region != section.region ||
                (j && !(length > .001f && length < .045f)))
            {
                error = "Invalid region or rest length on guide " + std::to_string(g);
                return false;
            }
        }
    }

    // Exercise the same normalised t interpolation for odd render point
    // counts, the two endpoints, and the binding-only path beyond Population.
    std::vector<GroomPoint> fibre(pointsPerStrand);
    for (unsigned i = 0; i < strandCount; ++i)
    {
        const auto& b = data.bindings[i];
        const bool fringe = i % FringeStride == 0;
        const unsigned index = fringe ? i / FringeStride : i - i / FringeStride - 1;
        const Section section = fringe ? Bangs : (index / 2) % 4 == 2 ? Inner : Outer;
        const unsigned first = section.first + (index & 1u) * section.size;
        if (b.a < first || b.a >= first + section.size || b.b < first || b.b >= first + section.size ||
            (b.a + 1 != b.b && b.b + 1 != b.a) || !(b.weightB >= 0.f && b.weightB <= .5f))
        {
            error = "Invalid guide binding on strand " + std::to_string(i);
            return false;
        }
        Comb(i, pointsPerStrand, fibre.data());
        for (unsigned j = 0; j < pointsPerStrand; ++j)
        {
            const float u = static_cast<float>(j * (GuideSamples - 1)) / (pointsPerStrand - 1);
            const unsigned k = (std::min)(static_cast<unsigned>(u), GuideSamples - 2);
            const auto sample = [&](unsigned g) { return V::Lerp(position(g, k), position(g, k + 1), u - k); };
            const V centre = V::Lerp(sample(b.a), sample(b.b), b.weightB);
            const V p(fibre[j].x, fibre[j].y, fibre[j].z);
            if (!((p - centre).LengthSQ() < .04f * .04f))
            {
                error = "Distant guide binding on strand " + std::to_string(i);
                return false;
            }
        }
    }
    return true;
}
} // namespace

bool ValidateGroom(std::string& error, unsigned strandCount, unsigned pointsPerStrand)
{
    if (!strandCount || pointsPerStrand < 8 || pointsPerStrand > 128 || strandCount > 4194304 / pointsPerStrand)
    {
        error = "Expected 8 to 128 points per strand and at most 4,194,304 points.";
        return false;
    }
    constexpr unsigned Count = 32;
    const auto points = MakeShoulderGroom(1024, Count);
    if (points.size() != 1024 * Count || !MakeShoulderGroom(4, 1).empty())
    {
        error = "Invalid shoulder groom dimensions.";
        return false;
    }
    unsigned front = 0, back = 0, fringe = 0;
    for (size_t j = 0; j < points.size(); ++j)
    {
        const auto& p = points[j];
        const float len = p.nx * p.nx + p.ny * p.ny + p.nz * p.nz;
        if (!(std::abs(len - 1.f) < .001f && p.radius > 0.f && p.tone > 0.f &&
              std::abs(p.x) < .119f && std::abs(p.y) < .15f && p.z > 1.072f && p.z < 1.395f))
        {
            error = "Invalid shoulder groom point or normal.";
            return false;
        }
        if ((j + 1) % Count == 0)
        {
            const bool bang = (j / Count) % FringeStride == 0;
            const bool inCut = bang ? (p.y > .038f && p.z > 1.22f && p.z < 1.288f) : p.z < 1.19f;
            if (p.radius >= points[j - Count / 2].radius * .1f || !inCut)
            {
                error = "Expected tapered ends at the shoulder or fringe.";
                return false;
            }
            if (bang) ++fringe;
            else if (p.y > .05f) ++front;
            else if (p.y < -.07f) ++back;
        }
    }
    if (front < 210 || back < 300 || fringe != 1024 / FringeStride)
    {
        error = "Missing fringe or shoulder coverage.";
        return false;
    }
    return ValidateGuides(error, 1, 8) && ValidateGuides(error, 67, 127) &&
           ValidateGuides(error, strandCount, pointsPerStrand);
}
} // namespace Aurora::HairSample
