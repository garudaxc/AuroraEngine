#pragma once

#include <string>

#if defined(__ANDROID__)
#include <android/asset_manager.h>
#endif

namespace Aurora
{

class CGeometry;

#if defined(__ANDROID__)
void SetGltfAndroidAssetManager(::AAssetManager* mgr);
#endif

CGeometry* LoadGltfMesh(const std::string& resolvedPath, std::string* err);

}  // namespace Aurora
