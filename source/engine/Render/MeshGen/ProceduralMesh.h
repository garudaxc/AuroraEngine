#pragma once

#include "Resource/GltfStaticScene.h"
#include "Scene/AABB.h"
#include "Scene/SceneComponents.h"

#include <cstdint>
#include <vector>

namespace Aurora
{

struct ProceduralMeshData
{
    std::vector<GltfStaticVertex> vertices;
    std::vector<std::uint32_t> indices;
    AABB bounds;
};

// Generates right-handed Z-up meshes centered at origin (Plane lies in XY facing +Z;
// Cylinder/Cone axes align with +Z).
ProceduralMeshData GenerateProceduralMesh(PrimitiveKind kind, const Vector3f& size, unsigned segments = 24);

} // namespace Aurora
