#pragma once

#include "Math/Vector.h"

#include <cstdint>

namespace Aurora::MeshGen
{

// Cross-platform bit-exact deterministic noise built on SplitMix64 hashing.
float ValueNoise2D(const Vector2f& p, std::uint64_t seed = 0, int periodX = 0, int periodY = 0);
float ValueNoise3D(const Vector3f& p, std::uint64_t seed = 0);

float Fbm2D(const Vector2f& p, int octaves = 5, float lacunarity = 2.0f, float gain = 0.5f,
    std::uint64_t seed = 0, int period = 0);
float Fbm3D(const Vector3f& p, int octaves = 4, float lacunarity = 2.0f, float gain = 0.5f,
    std::uint64_t seed = 0);

float Ridged2D(const Vector2f& p, int octaves = 5, float lacunarity = 2.0f, float gain = 0.5f,
    std::uint64_t seed = 0, int period = 0);
float Ridged3D(const Vector3f& p, int octaves = 4, float lacunarity = 2.0f, float gain = 0.5f,
    std::uint64_t seed = 0);

// Returns F1 distance when edges=false, or (F2 - F1) ridge distance when edges=true.
float Voronoi2D(const Vector2f& p, float jitter = 1.0f, bool edges = false,
    std::uint64_t seed = 0, int period = 0);
float Voronoi3D(const Vector3f& p, float jitter = 1.0f, bool edges = false,
    std::uint64_t seed = 0);

// Minimal-surface Gyroid implicit distance approximation.
float Gyroid3D(const Vector3f& p, float frequency = 2.0f, float thickness = 0.12f);

} // namespace Aurora::MeshGen
