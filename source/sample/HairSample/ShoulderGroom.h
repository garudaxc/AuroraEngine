#pragma once

#include <string>
#include <vector>

namespace Aurora::HairSample
{
// The GPU reads this as two float4 values. Positions and radii are in metres.
struct GroomPoint
{
    float x, y, z, radius;
    float nx, ny, nz, tone;
};

// GPU layout. Positions are in metres, region is 0 outer, 1 fringe, 2 inner.
struct GuidePoint
{
    float x, y, z, region;
};

struct GuideBinding
{
    unsigned a, b;
    float weightB; // Weight of a is 1 - weightB.
    unsigned pad;
};

struct GuideData
{
    std::vector<GuidePoint> rest;    // 600 curves of 16 points, root to tip
    std::vector<GuideBinding> bindings; // one per render strand
    std::vector<unsigned> neighbours;  // one per guide, same side and region
};

std::vector<GroomPoint> MakeShoulderGroom(unsigned strandCount, unsigned pointsPerStrand);
GuideData MakeGuides(unsigned strandCount);
bool ValidateGroom(std::string& error, unsigned strandCount = 24000, unsigned pointsPerStrand = 40);
} // namespace Aurora::HairSample
