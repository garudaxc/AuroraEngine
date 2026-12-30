#pragma once

#include "tinygltf/json.hpp"
#include <filesystem>
#include <memory>
#include <string>

namespace Aurora
{
class IShaderAssetLibrary;
class StudioEnvironment;
class Texture;
struct ExtractedRenderScene;

void RegisterOceanCVars();

class OceanRenderer
{
public:
    OceanRenderer();
    ~OceanRenderer();
    static bool Enabled();
    bool SkipBloom() const;
    bool Prepare(IShaderAssetLibrary&, const ExtractedRenderScene&, const std::filesystem::path& detail,
        double time, std::string& error);
    bool Draw(const ExtractedRenderScene&, const StudioEnvironment&, Texture* clouds, std::string& error);
    nlohmann::json Stats() const;
    void Reset();
private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace Aurora
