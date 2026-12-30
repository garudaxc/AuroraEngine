#pragma once

#include "Render/MeshGen/MeshOps.h"
#include "Scene/InstanceComponent.h"

namespace Aurora
{

// Shared by the scatter command and scene restoration. All transforms in
// overrides are local to the target. Indices refer to the original placements,
// before any removals, replacements or additions.
struct SurfaceDistribution
{
    MeshGen::MeshScatterParams params;
    MeshGen::MeshScatterStats stats;
    std::vector<InstanceRecord> records;
    nlohmann::json rule;

    bool Parse(const nlohmann::json& options, std::string& error);
    bool Sample(const MeshGen::RawTriangleMesh& worldMesh, const Matrix4f& worldToTarget, std::string& error);
    bool Freeze(const Scene& scene, const SceneNode* source, const Matrix4f& worldToTarget,
        const nlohmann::json& options, std::string& error);

private:
    bool ApplyOverrides(const nlohmann::json& overrides, std::string& error);
};

} // namespace Aurora
