#pragma once
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include <filesystem>

namespace CharacterSample
{
struct DemoView
{
    std::string name;
    Aurora::Vector3f eye;
    Aurora::Vector3f target;
    float fov;
};

struct DemoSession
{
    static constexpr const char* Names[] = {"baseline", "station", "particles", "ridge", "depot", "rt-flat", "inspection", "outdoor-lighting"};
    static bool IsKnown(std::string_view name);
    static bool Load(const std::filesystem::path& directory, const std::string& name,
        const nlohmann::json& baseline, Aurora::Scene& scene, DemoSession& result, std::string& error);

    nlohmann::json Capture() const;
    bool Restore(const nlohmann::json& data, std::string& error);
    void ApplyView(Aurora::CameraComponent& camera, size_t index);
    std::string id = "baseline";
    Aurora::Vector3f spawn = Aurora::Vector3f::ZERO;
    float yaw = -Aurora::Mathf::HALF_PI;
    std::vector<DemoView> views;
    size_t view = 0; // zero follows the character
};
} // namespace CharacterSample
