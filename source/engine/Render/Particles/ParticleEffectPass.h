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
class Scene;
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
    // Strict check for candidate loading and finalization. Includes layers
    // with no current births and never replays or modifies the prepared frame.
    bool CheckReady(const Scene& scene, std::string& error) const;
    bool Draw(std::string& error, const ParticleAtmosphere& air);
    nlohmann::json Stats() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace Aurora
