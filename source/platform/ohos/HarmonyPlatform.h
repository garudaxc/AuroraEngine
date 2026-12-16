#pragma once

#include <filesystem>

struct NativeResourceManager;

namespace Aurora
{
void SetHarmonyResources(NativeResourceManager* resources);
bool CopyHarmonyAsset(const char* name, const std::filesystem::path& destination);
}
