#pragma once

#include "DigitalHumanComponents.h"
#include "Render/PostProcess/ImageSettings.h"
#include <filesystem>
#include <vector>

namespace DigitalHuman
{
// All authored data is relative to the selected local portrait pack. Positions
// are in metres, +Z is up, and cones use half angles in degrees.
class PortraitStudio
{
public:
    bool Load(const std::filesystem::path& path, std::string& error);
    bool Active() const { return !shots_.empty(); }
    int Count() const { return static_cast<int>(shots_.size()); }
    const char* Name(int i) const
    {
        const auto* shot = ResolveShot(i);
        return shot ? shot->name.c_str() : "";
    }
    int DefaultShot() const { return initial_; }
    std::filesystem::path CostumePath() const { return std::filesystem::u8path(costume_); }
    void Mount(Aurora::Scene& scene, DigitalHumanMaterialComponent& mat) const;
    void Select(Aurora::Scene& scene, int number, bool lockLights) const;
    Aurora::ImageSettings Image(int number) const
    {
        const auto* shot = ResolveShot(number);
        return shot ? shot->image : Aurora::ImageSettings{};
    }

private:
    struct Lamp
    {
        Aurora::Vector3f position, direction, up, color;
        float intensity, radius, range, width, height, inner, outer, bias;
        unsigned mask;
        bool castsShadow;
    };
    struct Shot
    {
        std::string name;
        Aurora::Vector3f eye, forward, up;
        float fov, nearPlane, distance;
        Aurora::ImageSettings image;
        std::vector<Lamp> lights;
    };
    // Restoring older scenes can leave studio_shot unset or from another pack.
    const Shot* ResolveShot(int number) const
    {
        if (!Active()) return nullptr;
        return &shots_[(number >= 1 && number <= Count() ? number : initial_) - 1];
    }
    static Lamp ParseLight(const nlohmann::json& data);
    std::vector<Shot> shots_;
    int initial_ = 1;
    unsigned shadowSize_ = 0, layers_ = 0xffff;
    std::string costume_, diffuse_, backdrop_;
    unsigned backdropMask_ = 0xffff;
    Aurora::Vector3f background_, backdropColor_ = Aurora::Vector3f::ZERO;
    bool tintBackdrop_ = false;
    float diffuseGain_ = 1, specularGain_ = 1, exposure_ = 0, bloom_ = 0, threshold_ = 1;
    nlohmann::json material_;
};
} // namespace DigitalHuman
