#pragma once

#include "PortraitCamera.h"
#include "Render/BloomPass.h"
#include "Render/LightRig.h"

namespace DigitalHuman
{

enum class EnvironmentMode
{
    Hdri = 0,
    Studio,
    Outdoor,
};

enum class DebugViewMode
{
    Lit = 0,
    Albedo = 1,
    Normal = 2,
    Roughness = 3,
    AoCavity = 4,
    Thickness = 5,
    DiffuseSss = 6,
    Specular = 7,
    Shadow = 8,
};

struct DigitalHumanSettings
{
    Aurora::PortraitLightPreset lightPreset = Aurora::PortraitLightPreset::Rembrandt;
    EnvironmentMode envMode = EnvironmentMode::Hdri;
    CameraPreset cameraPreset = CameraPreset::Bust;
    DebugViewMode debugView = DebugViewMode::Lit;

    bool shadowsEnabled = true;
    bool bloomEnabled = true;
    bool fxaaEnabled = true;
    bool showInspector = true;
    float exposureEv = -0.35f;
    float focalLengthMm = 65.0f;

    // Live skin tuning multipliers
    float sssStrength = 1.0f;
    float oilLobeWeight = 0.24f;
    float transmissionStrength = 1.15f;
    float sheenStrength = 0.38f;
    float detailNormalScale = 0.22f;
    float roughnessMultiplier = 1.0f;

    // Live eye tuning
    float refractionDepth = 0.055f;
    float pupilScale = 1.0f;
    float causticsStrength = 1.4f;
    float corneaCatchlight = 1.45f;

    // Live hair tuning
    float hairAlphaCutoff = 0.72f;
    float hairSpecular = 0.95f;
    float hairTransmission = 0.85f;
    bool hairFringeTwoPass = true;

    Aurora::BloomSettings bloom{};
};

} // namespace DigitalHuman
