#pragma once

#include <filesystem>
#include <string>

namespace Aurora
{
// Published programs keep packs beside the executable. Development/test
// layouts can share the same packs from the parent directory.
inline std::filesystem::path FindShaderPack(const std::filesystem::path& directory,
    const std::string& name, bool vulkan)
{
    if (directory.empty()) return {};
    const auto file = name + (vulkan ? ".vulkan.shaderpack" : ".shaderpack");
    for (const auto& dir : {directory, directory.parent_path()})
    {
        std::error_code error;
        if (!dir.empty() && std::filesystem::is_regular_file(dir / file, error))
            return dir / file;
    }
    return {};
}
} // namespace Aurora
