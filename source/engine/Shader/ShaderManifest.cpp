#include "Shader/ShaderManifest.h"
#include "Resource/FileSystem.h"
#include "tinygltf/json.hpp"

#include <algorithm>
#include <stdexcept>

namespace Aurora
{

bool IsShaderAssetId(const std::string& id)
{
    return !id.empty() && id.size() <= 64 && std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

void ValidateShaderAssetIdentity(const std::string& id, const std::string& pass)
{
    if (!IsShaderAssetId(id))
        throw std::runtime_error("invalid Shader ID '" + id + "'");
    if (pass != "Forward" && pass != "Overlay" && pass != ShadowCasterPass &&
        pass != HdrForwardPass && pass != FullscreenPass && pass != ComputePass)
        throw std::runtime_error("unknown pass '" + pass + "'");
}

ShaderManifest ParseShaderManifest(const std::vector<uint8_t>& bytes, const std::filesystem::path& virtualPath)
{
    try
    {
        const auto source = nlohmann::json::parse(bytes);
        const auto stage = [&](const char* key) {
            const auto& item = source.at(key);
            return ShaderStageSource{
                virtualPath.parent_path() / std::filesystem::u8path(item.at("file").get<std::string>()),
                item.value("entry", std::string("Main"))};
        };
        ShaderManifest result{source.at("id"), source.at("pass"), virtualPath, {}, {}, {}, {}};
        ValidateShaderAssetIdentity(result.id, result.pass);
        if (result.pass == ComputePass)
        {
            if (source.contains("vertex") || source.contains("pixel") || source.contains("defaults"))
                throw std::runtime_error("Compute pass requires only a compute stage");
            result.compute = stage("compute");
        }
        else
        {
            if (source.contains("compute"))
                throw std::runtime_error("graphics pass cannot declare a compute stage");
            result.vertex = stage("vertex");
            if (result.pass != ShadowCasterPass || source.contains("pixel"))
                result.pixel = stage("pixel");
            if (source.contains("defaults"))
                result.defaults = source.at("defaults").get<decltype(result.defaults)>();
        }
        return result;
    }
    catch (const std::exception& e)
    {
        throw std::runtime_error(virtualPath.u8string() + ": " + e.what());
    }
}

ShaderManifest ReadShaderManifest(const std::filesystem::path& path)
{
    return ParseShaderManifest(FileSystem::ReadLocalBytes(path, 16 * 1024 * 1024), path);
}

} // namespace Aurora
