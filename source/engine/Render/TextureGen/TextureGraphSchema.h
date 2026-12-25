#pragma once

#include "tinygltf/json.hpp"
#include <string>

namespace Aurora
{
// Each detailed entry contains a valid example graph and the decoder's parameter constraints.
nlohmann::json DescribeTextureOperators(bool full, const std::string& op);
}
