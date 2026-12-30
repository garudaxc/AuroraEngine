#pragma once

#include "Math/Vector.h"
#include "tinygltf/json.hpp"

#include <memory>
#include <string>

namespace Aurora
{
class IShaderAssetLibrary;
class OceanComponent;
class Texture;

// Periodic fields are sampled at worldXY / length + half a texel. One
// simulation instant is shared between all cameras and diagnostic passes.
class OceanWaves
{
public:
    OceanWaves();
    ~OceanWaves();
    void Reset();
    bool Prepare(IShaderAssetLibrary& assets, const OceanComponent& ocean,
        bool performance, double time, std::string& error, float eyeX=0, float eyeY=0);
    Texture* Displacement(unsigned band) const; // Dxy, height, Jacobian
    Texture* Surface(unsigned band) const;      // slope.xy, far whitecap cue, E[|slope|^2]
    Texture* Foam() const;                      // active, residual, drift.xy
    Vector4f FoamWindow() const;                // centre.xy and inverse extent, resolution
    nlohmann::json Stats() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace Aurora
