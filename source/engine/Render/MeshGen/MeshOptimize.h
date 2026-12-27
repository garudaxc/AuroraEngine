#pragma once
#include "MeshGenTypes.h"

namespace Aurora::MeshGen
{
struct RetriangulateOptions
{
    float minAngleDeg = 15;
    float maxDisplacement = 0;
    float creaseDeg = 45;
    int iterations = 4;
};
struct SimplifyOptions
{
    float ratio = 1;
    float targetError = .01f;
    float minAngleDeg = 5;
    float maxEdge = 0;
};
bool RetriangulateMesh(RawTriangleMesh&, const RetriangulateOptions&, std::string&);
bool SimplifyMesh(RawTriangleMesh&, const SimplifyOptions&, std::string&);
} // namespace Aurora::MeshGen
