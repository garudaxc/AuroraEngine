#pragma once

#include <string>

namespace Aurora
{

class CGeometry;

CGeometry* LoadGltfMesh(const std::string& resolvedPath, std::string* err);

}  // namespace Aurora
