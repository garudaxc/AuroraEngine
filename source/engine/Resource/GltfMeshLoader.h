#pragma once

#include <string>

namespace Aurora
{

class CGeometry;

#if defined(__ANDROID__)
struct AAssetManager;
void SetGltfAndroidAssetManager(AAssetManager* mgr);
#endif

CGeometry* LoadGltfMesh(const std::string& resolvedPath, std::string* err);

}  // namespace Aurora
