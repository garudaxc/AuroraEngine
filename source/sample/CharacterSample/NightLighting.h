#pragma once

#include "tinygltf/json.hpp"

namespace CharacterSample
{
inline constexpr int NightColumns = 16, NightRows = 8;
inline constexpr char NightLightPrefix[] = "NightLight";

void AddNightLighting(nlohmann::json& children, const nlohmann::json& rig);
}
