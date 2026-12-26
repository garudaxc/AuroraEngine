#pragma once

#include <cstdint>

namespace Aurora
{
enum class ShaderValueType : std::uint8_t
{
    Float,
    Float2,
    Float3,
    Float4,
    Matrix4x4,
    Texture2D,
    Sampler,
    TextureCube,
    Texture2DArray,
};

constexpr unsigned ShaderFloatCount(ShaderValueType type)
{
    switch (type)
    {
    case ShaderValueType::Float: return 1;
    case ShaderValueType::Float2: return 2;
    case ShaderValueType::Float3: return 3;
    case ShaderValueType::Float4: return 4;
    case ShaderValueType::Matrix4x4: return 16;
    default: return 0;
    }
}
}
