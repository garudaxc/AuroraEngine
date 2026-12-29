#pragma once
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include <filesystem>
#include <string_view>
#include <vector>

namespace CharacterSample
{
enum class DemoLayout { Character, Station, Daylight, Inspection, Ridge, Depot, Particles, Night, Ocean };

struct DemoMode
{
    const char* id; // Stable CLI, agent and checkpoint identifier.
    const char* mode;
    const char* label;
    DemoLayout layout;
};

struct DemoGroup
{
    const char* id;
    const char* label;
    std::vector<DemoMode> modes; // First mode is the default when switching groups.
};

struct DemoView
{
    std::string name;
    Aurora::Vector3f eye;
    Aurora::Vector3f target;
    float fov;
};

struct DemoSession
{
    static const std::vector<DemoGroup>& Groups();
    static const DemoMode* Find(std::string_view id, const DemoGroup** group = nullptr);
    const DemoGroup& Group() const { return *group_; }
    const DemoMode& Mode() const { return *mode_; }
    bool IsOcean() const { return Mode().layout == DemoLayout::Ocean; }
    static bool Load(const std::filesystem::path& directory, const std::string& name,
        const nlohmann::json& baseline, Aurora::Scene& scene, DemoSession& result, std::string& error);

    nlohmann::json Capture() const;
    bool Restore(const nlohmann::json& data, std::string& error);
    void ApplyView(Aurora::CameraComponent& camera, size_t index);
    Aurora::Vector3f spawn = Aurora::Vector3f::ZERO;
    float yaw = -Aurora::Mathf::HALF_PI;
    std::vector<DemoView> views;
    size_t view = 0; // zero follows the character

private:
    // Both point into the immutable catalogue, including after a checkpoint restore.
    const DemoGroup* group_ = nullptr;
    const DemoMode* mode_ = Find("baseline", &group_);
};
} // namespace CharacterSample
