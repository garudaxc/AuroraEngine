#pragma once

#include "Render/Terrain/TerrainGenerator.h"

namespace Aurora
{
struct TerrainPath
{
    size_t featureIndex = 0;
    std::vector<Vector2f> pointsXY;
    float scale = 1.0f;
};

// Multiply the profile's reference width and depth by the scale at each station.
std::vector<float> RiverSectionScales(const TerrainCpuField& field, const TerrainProfile& profile);

bool ApplyTerrainHydrology(const TerrainRecipe& recipe, TerrainCpuField& field, std::vector<float>& h,
    std::vector<TerrainPath>& rivers, std::atomic<bool>* cancelFlag, std::string& error);
bool ApplyTerrainFeatures(const TerrainRecipe& recipe, TerrainCpuField& field, std::vector<float>& h,
    std::atomic<bool>* cancelFlag, std::string& error);
bool PaintTerrainFeatures(const TerrainRecipe& recipe, const TerrainCpuField& field, uint32 res,
    std::vector<uint8_t>& weights, std::atomic<bool>* cancelFlag, std::string& error);
} // namespace Aurora
