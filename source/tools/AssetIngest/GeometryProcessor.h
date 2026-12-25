#pragma once

#include "IngestTypes.h"

#include <filesystem>
#include <string>

namespace Aurora::Ingest
{

struct GeometryProcessOutput
{
    AuroraMeshData meshData;
    AssetMetrics metrics;
    ColliderProxy collider;
    std::vector<AssetLodInfo> lodInfos;
    std::vector<std::string> warnings;
};

// Normalizes pivot, repairs normals/tangents, builds optimized LOD chain with meshoptimizer,
// computes physical & bottom-open metrics, and builds collider proxy (convex_hull / capsule / box).
bool ProcessSourceGeometry(const SourceAsset& source, const IngestOptions& options,
    GeometryProcessOutput& out, std::string& error);

// Builds a watertight 3D convex hull (capped at maxVertices, falling back to box if coplanar/degenerate).
ColliderProxy BuildConvexHullCollider(const std::vector<GltfStaticVertex>& vertices,
    const AABB& bounds, std::uint32_t maxVertices);

// Serializes ColliderProxy to collider.json.
bool SaveColliderJson(const std::filesystem::path& path, const ColliderProxy& collider, std::string& error);

} // namespace Aurora::Ingest
