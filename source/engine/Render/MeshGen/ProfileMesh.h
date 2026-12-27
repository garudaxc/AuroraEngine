#pragma once

#include "Render/MeshGen/MeshGenTypes.h"

namespace Aurora::MeshGen
{
enum class ProfileShape
{
    Box,
    Cylinder,
    Extrude,
    Sweep,
    Loft,
    CorrugatedSheet
};

struct ProfileMeshParams
{
    ProfileShape shape = ProfileShape::Box;
    Vector3f size{1, 1, 1};
    float radius = 0.5f;
    float height = 1;
    float bevel = 0;
    int bevelSegments = 2;
    int segments = 24;
    std::vector<std::vector<Vector2f>> sections;
    std::vector<float> heights;
    std::vector<Vector3f> path;
    bool closed = false;
    bool caps = true;
    float uvWorldScale = 1;
    std::string slot = "default";
};

// Passing nullptr validates the recipe and budgets without emitting geometry.
bool BuildProfileMesh(const ProfileMeshParams& params, const MeshEvalBudget& budget, RawTriangleMesh* output,
                      std::string& error);
} // namespace Aurora::MeshGen
