#pragma once

#include "Core/stdheader.h"
#include <android/asset_manager.h>

namespace Aurora
{

void SetAndroidAssetManager(::AAssetManager* mgr);
::AAssetManager* GetAndroidAssetManager();
void SetAndroidStoragePaths(const String& internalDataPath, const String& cachePath);

}  // namespace Aurora
