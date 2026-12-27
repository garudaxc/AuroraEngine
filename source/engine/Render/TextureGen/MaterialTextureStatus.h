#pragma once

#include "tinygltf/json.hpp"
#include <cstddef>
#include <string>

namespace Aurora
{
// Built once per cached GPU material set. Render snapshots share this immutable value,
// never the underlying GPU resources or potentially large graph definitions.
struct MaterialTextureStatus
{
    nlohmann::json slots = nlohmann::json::array();
    std::size_t channels = 0, bound = 0;
    std::size_t failed = 0;
    std::size_t cacheHits = 0;
    std::size_t dispatches = 0;
    std::string firstError;
};
}
