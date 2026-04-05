#pragma once

#include "Core/stdheader.h"

namespace Aurora
{

/// Reserved for future SubShader / Pass (phase 2).
struct AuroraSubShaderPlaceholder
{
};

enum class AuroraShaderApi
{
    GLSL,
    HLSL,
};

enum class AuroraPropertyType
{
    Float,
    Float2,
    Float3,
    Float4,
    Matrix4x4,
};

struct AuroraShaderProperty
{
    AuroraPropertyType type = AuroraPropertyType::Float;
    String name;
    /// Up to 16 floats (matrix uses 16).
    float defaultValue[16]{};
    int defaultComponentCount = 1;
};

struct AuroraShaderStageSource
{
    AuroraShaderApi api = AuroraShaderApi::GLSL;
    String source;
};

struct AuroraShaderDocument
{
    String shaderName;
    vector<AuroraShaderProperty> properties;

    AuroraShaderStageSource vertex;
    AuroraShaderStageSource pixel;
    bool hasVertex = false;
    bool hasPixel = false;

    vector<AuroraSubShaderPlaceholder> subShadersPlaceholder;
};

}  // namespace Aurora
