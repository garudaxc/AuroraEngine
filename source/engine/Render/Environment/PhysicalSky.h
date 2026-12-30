#pragma once

#include "Shader/ShaderProgram.h"
#include "tinygltf/json.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace Aurora
{
struct ExtractedRenderScene;
class ViewTimings;
class IShaderAssetLibrary;
class Texture;
struct AtmosphereLayout;
void RegisterAtmosphereCVars();

// All views of one physical environment are published together, before any
// graphics pass. The sky and aerial LUTs have separate camera dependencies.
class PhysicalSky
{
public:
    PhysicalSky();
    ~PhysicalSky();
    void Invalidate();
    bool Prepare(IShaderAssetLibrary& assets, const ExtractedRenderScene& scene, bool eligible,
        std::string& error, ViewTimings* timing = nullptr);
    bool Draw(const Matrix4f& clipToSky, std::string& error);
    bool Active() const;
    const AtmosphereLayout& Layout() const;
    Texture* Transmittance() const;
    Texture* MultiScattering() const;
    Texture* ReferenceSky() const;
    Texture* SkyView() const;
    Texture* EnvironmentAtlas() const;
    Texture* Aerial() const;
    std::uint64_t LightingRevision() const;
    void SetCloudMap(Texture* map);
    nlohmann::json Stats() const;

    // Shader packs also serve legacy hosts. Those bind valid 2D placeholders
    // and a zero grid so the original b4/t6 environment remains authoritative.
    static bool Bind(const PhysicalSky* sky, Texture* fallback, const ShaderProgram& program,
        ShaderProgram::Parameters& view, ShaderProgram::Parameters& material, std::string& error);

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace Aurora
