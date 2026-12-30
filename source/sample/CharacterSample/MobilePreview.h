#pragma once

#include "tinygltf/json.hpp"
#include <filesystem>
#include <string>

namespace CharacterSample
{
// Windows-only launcher. A mobile publication is isolated from the desktop
// asset search path and verified before registering a renderer.
nlohmann::json CheckMobilePublication(const std::filesystem::path& root);
bool RestartWithProfile(const std::filesystem::path& exe, const std::wstring& arguments, std::string& error);
}
