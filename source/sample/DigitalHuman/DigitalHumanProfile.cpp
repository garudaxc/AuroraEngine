#include "DigitalHumanProfile.h"
#include "tinygltf/json.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>

namespace DigitalHuman
{
namespace
{
using nlohmann::json;

std::string ToLower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

MaterialRole ParseRole(const std::string& s)
{
    const std::string lower = ToLower(s);
    if (lower == "skin") return MaterialRole::Skin;
    if (lower == "eye_inner" || lower == "eyeinner") return MaterialRole::EyeInner;
    if (lower == "eye_cornea" || lower == "eyecornea" || lower == "cornea") return MaterialRole::EyeCornea;
    if (lower == "eye_wetness" || lower == "eyewetness" || lower == "wetness") return MaterialRole::EyeWetness;
    if (lower == "teeth" || lower == "oral") return MaterialRole::Teeth;
    if (lower == "hair") return MaterialRole::Hair;
    if (lower == "lashes" || lower == "brows" || lower == "eyelash") return MaterialRole::Lashes;
    return MaterialRole::Unknown;
}

std::string ReadString(const json& obj, const char* key)
{
    const auto it = obj.find(key);
    return (it != obj.end() && it->is_string()) ? it->get<std::string>() : std::string{};
}

void ReadFloat(const json& obj, const char* key, float& out)
{
    const auto it = obj.find(key);
    if (it != obj.end() && it->is_number())
        out = it->get<float>();
}

} // namespace

const MaterialProfileEntry* DigitalHumanProfile::FindMaterial(const std::string& matName) const
{
    const auto it = materials.find(matName);
    return it != materials.end() ? &it->second : nullptr;
}

bool LoadDigitalHumanProfile(const std::filesystem::path& profilePath, DigitalHumanProfile& outProfile, std::string& error)
{
    error.clear();
    outProfile = {};
    std::ifstream file(profilePath);
    if (!file)
    {
        error = "Could not open digital human profile: " + profilePath.u8string();
        return false;
    }
    json doc;
    try
    {
        file >> doc;
    }
    catch (const std::exception& e)
    {
        error = std::string("Invalid JSON in digital human profile: ") + e.what();
        return false;
    }

    outProfile.baseDir = profilePath.parent_path();
    outProfile.name = ReadString(doc, "name");
    const std::string modelRel = ReadString(doc, "model");
    if (!modelRel.empty())
        outProfile.modelPath = outProfile.baseDir / std::filesystem::u8path(modelRel);
    const auto studio = ReadString(doc, "studio");
    if (studio.empty())
    {
        error = "Expected a portrait profile with a 'studio' file: " + profilePath.u8string();
        return false;
    }
    outProfile.studioPath = outProfile.baseDir / std::filesystem::u8path(studio);
    const std::string hdrRel = ReadString(doc, "environmentHdr");
    if (!hdrRel.empty())
        outProfile.environmentHdrPath = outProfile.baseDir / std::filesystem::u8path(hdrRel);

    if (const auto matsIt = doc.find("materials"); matsIt != doc.end() && matsIt->is_object())
    {
        for (const auto& [matName, val] : matsIt->items())
        {
            if (!val.is_object())
                continue;
            MaterialProfileEntry entry;
            entry.packedDetail = val.value("packedDetail", false);
            entry.role = ParseRole(ReadString(val, "role"));
            if (entry.role == MaterialRole::Unknown)
            {
                error = "Unrecognized studio material role for " + matName;
                return false;
            }
            entry.baseColorFile = ReadString(val, "baseColor");
            entry.normalFile = ReadString(val, "normal");
            entry.roughnessFile = ReadString(val, "roughness");
            entry.aoFile = ReadString(val, "ao");
            entry.detailNormalFile = ReadString(val, "detailNormal");
            entry.thicknessFile = ReadString(val, "thickness");
            entry.cavityFile = ReadString(val, "cavity");
            entry.irisHeightFile = ReadString(val, "irisHeight");
            entry.eyelidAoFile = ReadString(val, "eyelidAo");
            entry.hairData0File = ReadString(val, "hairData0");
            entry.hairFlowFile = ReadString(val, "hairFlow");

            if (const auto pIt = val.find("params"); pIt != val.end() && pIt->is_object())
            {
                const auto& p = *pIt;
                ReadFloat(p, "sssStrength", entry.sssStrength);
                ReadFloat(p, "curvatureScale", entry.curvatureScale);
                ReadFloat(p, "oilLobeWeight", entry.oilLobeWeight);
                ReadFloat(p, "oilRoughnessScale", entry.oilRoughnessScale);
                ReadFloat(p, "transmissionStrength", entry.transmissionStrength);
                ReadFloat(p, "sheenStrength", entry.sheenStrength);
                ReadFloat(p, "sheenRoughness", entry.sheenRoughness);
                ReadFloat(p, "detailNormalScale", entry.detailNormalScale);
                ReadFloat(p, "detailTiling", entry.detailTiling);
                ReadFloat(p, "refractionDepth", entry.refractionDepth);
                ReadFloat(p, "pupilScale", entry.pupilScale);
                ReadFloat(p, "irisRadius", entry.irisRadius);
                ReadFloat(p, "causticsStrength", entry.causticsStrength);
                ReadFloat(p, "irisBrightness", entry.irisBrightness);
                ReadFloat(p, "eyelidShadowStrength", entry.eyelidShadowStrength);
                ReadFloat(p, "roughness", entry.roughness);
                ReadFloat(p, "reflectionStrength", entry.reflectionStrength);
                ReadFloat(p, "catchlightStrength", entry.catchlightStrength);
                ReadFloat(p, "opacity", entry.opacity);
                ReadFloat(p, "intensity", entry.intensity);
                ReadFloat(p, "diffusionMip", entry.diffusionMip);
                ReadFloat(p, "coveragePower", entry.coveragePower);
                ReadFloat(p, "alphaCutoff", entry.alphaCutoff);
                ReadFloat(p, "shiftR", entry.shiftR);
                ReadFloat(p, "shiftTRT", entry.shiftTRT);
                ReadFloat(p, "primaryPower", entry.primaryPower);
                ReadFloat(p, "secondaryPower", entry.secondaryPower);
                ReadFloat(p, "specularStrength", entry.specularStrength);
            }
            outProfile.materials.emplace(matName, std::move(entry));
        }
    }

    if (outProfile.modelPath.empty())
    {
        error = "Digital human profile is missing 'model' field.";
        return false;
    }
    return true;
}

} // namespace DigitalHuman
