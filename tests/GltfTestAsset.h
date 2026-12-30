#pragma once

#include "Render/MeshGen/GlbExporter.h"
#include "Render/MeshGen/ProceduralMesh.h"

#include <utility>

namespace Aurora::Tests
{
// Exercise the same tangent, primitive and LOD paths with or without local sample packs.
inline bool WriteMultiMaterialGlb(const std::filesystem::path& path, std::string& error)
{
    auto mesh = GenerateProceduralMesh(PrimitiveKind::Sphere, {1.2f, 1.6f, 1.0f}, 64);
    MeshGen::ProceduralModelData model;
    model.vertices = std::move(mesh.vertices);
    model.indices = std::move(mesh.indices);
    model.bounds = mesh.bounds;
    constexpr std::uint32_t bands = 8;
    const auto triangles = static_cast<std::uint32_t>(model.indices.size() / 3);
    for (std::uint32_t band = 0; band < bands; ++band)
    {
        const auto first = (triangles * band / bands) * 3;
        const auto end = (triangles * (band + 1) / bands) * 3;
        model.subMeshes.push_back({"band_" + std::to_string(band), first, end - first, mesh.bounds});
    }
    return MeshGen::ExportProceduralGlb(path, model, nullptr, nullptr, error);
}
} // namespace Aurora::Tests
