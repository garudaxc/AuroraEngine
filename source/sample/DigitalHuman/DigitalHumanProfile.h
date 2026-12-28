#pragma once

#include <filesystem>
#include <string>
#include <unordered_map>

namespace DigitalHuman
{

enum class MaterialRole
{
    Skin = 0,
    EyeInner,
    EyeCornea,
    EyeWetness,
    Teeth,
    Hair,
    Lashes,
    Unknown,
};

struct MaterialProfileEntry
{
    MaterialRole role = MaterialRole::Unknown;

    std::string baseColorFile;
    std::string normalFile;
    std::string roughnessFile;
    std::string aoFile;
    std::string detailNormalFile;
    std::string thicknessFile;
    std::string cavityFile;
    std::string irisHeightFile;
    std::string eyelidAoFile;
    std::string hairData0File;
    std::string hairFlowFile;

    // Tuned per-role defaults
    bool packedDetail = false;
    float diffusionMip = 0.0f;
    float coveragePower = 1.0f;
    float sssStrength = 1.0f;
    float curvatureScale = 1.25f;
    float oilLobeWeight = 0.24f;
    float oilRoughnessScale = 0.34f;
    float transmissionStrength = 1.0f;
    float sheenStrength = 0.38f;
    float sheenRoughness = 0.55f;
    float detailNormalScale = 0.55f;
    float detailTiling = 12.0f;

    float refractionDepth = 0.055f;
    float pupilScale = 1.0f;
    float irisRadius = 0.24f;
    float causticsStrength = 1.35f;
    float irisBrightness = 1.15f;
    float eyelidShadowStrength = 0.72f;

    float roughness = 0.02f;
    float reflectionStrength = 1.15f;
    float catchlightStrength = 1.4f;
    float opacity = 0.55f;
    float intensity = 1.3f;

    float alphaCutoff = 0.72f;
    float shiftR = -0.08f;
    float shiftTRT = 0.10f;
    float primaryPower = 72.0f;
    float secondaryPower = 22.0f;
    float specularStrength = 0.95f;
};

struct DigitalHumanProfile
{
    std::string name;
    std::filesystem::path baseDir;
    std::filesystem::path modelPath;
    std::filesystem::path environmentHdrPath;
    std::filesystem::path studioPath;
    std::unordered_map<std::string, MaterialProfileEntry> materials;

    const MaterialProfileEntry* FindMaterial(const std::string& matName) const;
};

bool LoadDigitalHumanProfile(const std::filesystem::path& profilePath, DigitalHumanProfile& outProfile, std::string& error);

} // namespace DigitalHuman
