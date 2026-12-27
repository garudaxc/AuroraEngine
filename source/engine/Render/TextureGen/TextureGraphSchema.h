#pragma once

#include "tinygltf/json.hpp"
#include <string>
#include <map>

namespace Aurora
{
namespace TextureGen
{
struct Plan;
// Visit all named roots as one DAG. Dead declarations are checked but not scheduled.
Plan CompileGraph(const nlohmann::json& nodes, const std::map<std::string, std::string>& roots, bool tileable,
                  size_t limit = 512, bool strictTypes = false);
}
// Each detailed entry contains a valid example graph and the decoder's parameter constraints.
nlohmann::json DescribeTextureOperators(bool full, const std::string& op);
}
