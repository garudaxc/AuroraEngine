#pragma once

#include "Render/Particles/GPUParticleSystem.h"
#include "Scene/SceneTypes.h"
#include "tinygltf/json.hpp"
#include <filesystem>

namespace Aurora
{
struct ExtractedRenderScene;
class TextureGenerator;

// Only simulation updates enqueue time. Re-rendering or retrying a view cannot
// consume even a full step of retained catch-up time without another update.
class ParticleSimulationSteps
{
public:
    static constexpr float FixedStep = 1.0f / 60.0f;
    void Update(float dt);
    unsigned Consume(float scale, bool paused);
    void Reset() { pending_ = remainder_ = 0.0f; }

private:
    float pending_ = 0.0f;
    float remainder_ = 0.0f;
};

struct ParticleFrameStats
{
    NodeId node = InvalidNodeId;
    unsigned systems = 0;
    unsigned count = 0;
    unsigned steps = 0;
    unsigned draws = 0;
    float time = 0;
    bool initialized = false;
    bool appearanceUpdated = false;
    uint64 bytes = 0;
    uint64 generation = 0;
    nlohmann::json ToJson() const;
};

// Owns the device resources of one active ParticleSystem. Does not own a
// component or retain any borrowed scene data between Prepare and Draw.
class SceneParticlePass
{
public:
    void Update(float dt) { steps_.Update(dt); }
    bool Prepare(const ExtractedRenderScene& scene, IShaderAssetLibrary& assets,
        TextureGenerator* textures, const std::filesystem::path& densityGraph, std::string& error);
    bool Draw(std::string& error, const ParticleAtmosphere& air = {});
    void Reset();
    const ParticleFrameStats& Stats() const { return stats_; }
    const GPUParticleSystem& System() const { return system_; }

private:
    ParticleSimulationSteps steps_;
    ParticleFrameStats stats_;
    GPUParticleSystem system_;
    ParticleRenderer renderer_;
    ParticleCamera camera_;
    std::shared_ptr<Texture> density_;
    unsigned densitySeed_ = 0;
    unsigned gasCount_ = 0;
    float opacity_ = 0.0f;
    NodeId owner_ = InvalidNodeId;
    unsigned capacity_ = 0;
    uint64 generation_ = 0;
};
} // namespace Aurora
