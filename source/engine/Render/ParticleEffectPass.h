#pragma once

#include "tinygltf/json.hpp"
#include <filesystem>
#include <memory>
#include <string>

namespace Aurora
{
struct ExtractedRenderScene;
class IShaderAssetLibrary;
struct ParticleAtmosphere;
class TextureGenerator;

// Stateless with respect to simulation time. Prepare evaluates all layers at
// their requested ticks. Draw may repeat without emitting or advancing time.
class ParticleEffectPass
{
public:
    ParticleEffectPass();
    ~ParticleEffectPass();
    void Reset();
    bool Prepare(const ExtractedRenderScene& scene, IShaderAssetLibrary& assets,
        TextureGenerator* textures, const std::filesystem::path& directory, std::string& error);
    bool Draw(std::string& error, const ParticleAtmosphere& air);
    nlohmann::json Stats() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace Aurora
