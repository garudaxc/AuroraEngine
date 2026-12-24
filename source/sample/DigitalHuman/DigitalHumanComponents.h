#pragma once

#include "Core/Reflection.h"
#include "Render/LightRig.h"
#include "Scene/AABB.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponent.h"
#include "Scene/SceneComponents.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace DigitalHuman
{

enum class PortraitCameraPreset : std::uint8_t
{
    Bust = 0,
    Front,
    BacklitEar,
    EyeMacro,
    HairHighlight,
};

enum class DebugViewMode : std::uint8_t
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

inline const Aurora::EnumDesc& GetPortraitCameraPresetEnum()
{
    static const Aurora::EnumDesc desc{"PortraitCameraPreset", {
        {"bust", static_cast<std::int64_t>(PortraitCameraPreset::Bust)},
        {"front", static_cast<std::int64_t>(PortraitCameraPreset::Front)},
        {"ear", static_cast<std::int64_t>(PortraitCameraPreset::BacklitEar)},
        {"eye", static_cast<std::int64_t>(PortraitCameraPreset::EyeMacro)},
        {"hair", static_cast<std::int64_t>(PortraitCameraPreset::HairHighlight)},
    }};
    return desc;
}

inline const Aurora::EnumDesc& GetPortraitLightPresetEnum()
{
    static const Aurora::EnumDesc desc{"PortraitLightPreset", {
        {"rembrandt", static_cast<std::int64_t>(Aurora::PortraitLightPreset::Rembrandt)},
        {"beauty", static_cast<std::int64_t>(Aurora::PortraitLightPreset::SoftBeauty)},
        {"rim", static_cast<std::int64_t>(Aurora::PortraitLightPreset::DramaticRim)},
        {"outdoor", static_cast<std::int64_t>(Aurora::PortraitLightPreset::OutdoorDaylight)},
    }};
    return desc;
}

inline const Aurora::EnumDesc& GetDigitalHumanDebugViewEnum()
{
    static const Aurora::EnumDesc desc{"DigitalHumanDebugView", {
        {"lit", static_cast<std::int64_t>(DebugViewMode::Lit)},
        {"albedo", static_cast<std::int64_t>(DebugViewMode::Albedo)},
        {"normal", static_cast<std::int64_t>(DebugViewMode::Normal)},
        {"roughness", static_cast<std::int64_t>(DebugViewMode::Roughness)},
        {"ao", static_cast<std::int64_t>(DebugViewMode::AoCavity)},
        {"thickness", static_cast<std::int64_t>(DebugViewMode::Thickness)},
        {"sss", static_cast<std::int64_t>(DebugViewMode::DiffuseSss)},
        {"specular", static_cast<std::int64_t>(DebugViewMode::Specular)},
        {"shadow", static_cast<std::int64_t>(DebugViewMode::Shadow)},
    }};
    return desc;
}

inline void ApplyPortraitCameraPreset(Aurora::CameraComponent& cam, const Aurora::AABB& bounds,
    PortraitCameraPreset preset, bool snap = true)
{
    Aurora::Vector3f center(0.0f, 0.0f, 0.0f);
    float height = 0.36f;
    if (bounds.vMin.x <= bounds.vMax.x && bounds.vMin.y <= bounds.vMax.y && bounds.vMin.z <= bounds.vMax.z)
    {
        center = (bounds.vMin + bounds.vMax) * 0.5f;
        height = (std::max)(0.05f, bounds.vMax.z - bounds.vMin.z);
    }

    Aurora::Vector3f target = center;
    float distance = height * 1.6f;
    float yaw = 1.25f;
    float pitch = 0.06f;

    switch (preset)
    {
    case PortraitCameraPreset::Front:
        target = center + Aurora::Vector3f(0.0f, 0.0f, height * 0.08f);
        distance = height * 1.25f;
        yaw = Aurora::Mathf::HALF_PI;
        pitch = 0.02f;
        break;
    case PortraitCameraPreset::BacklitEar:
        target = center + Aurora::Vector3f(height * 0.16f, 0.0f, height * 0.06f);
        distance = height * 0.85f;
        yaw = 0.15f;
        pitch = 0.04f;
        break;
    case PortraitCameraPreset::EyeMacro:
        target = center + Aurora::Vector3f(0.0f, -height * 0.14f, height * 0.14f);
        distance = height * 0.52f;
        yaw = 1.42f;
        pitch = 0.02f;
        break;
    case PortraitCameraPreset::HairHighlight:
        target = center + Aurora::Vector3f(0.0f, 0.0f, height * 0.22f);
        distance = height * 1.3f;
        yaw = 0.85f;
        pitch = 0.28f;
        break;
    case PortraitCameraPreset::Bust:
    default:
        target = center + Aurora::Vector3f(0.0f, 0.0f, height * 0.03f);
        distance = height * 1.55f;
        yaw = 1.15f;
        pitch = 0.06f;
        break;
    }

    cam.rigMode_ = Aurora::CameraRigMode::Orbit;
    cam.minPitch_ = -1.2f;
    cam.maxPitch_ = 1.2f;
    cam.minDistance_ = 0.05f;
    cam.maxDistance_ = 5.0f;
    cam.nearPlane_ = 0.01f;
    cam.farPlane_ = 25.0f;
    cam.orbitGoalTarget_ = target;
    cam.orbitTargetDistance_ = distance;
    cam.orbitGoalYaw_ = yaw;
    cam.orbitGoalPitch_ = pitch;
    if (snap || cam.smoothRate_ <= 0.0f)
    {
        cam.orbitTarget_ = target;
        cam.orbitDistance_ = distance;
        cam.orbitYaw_ = yaw;
        cam.orbitPitch_ = pitch;
        cam.SyncNodeFromRig();
    }
}

inline void ApplyPortraitLightPreset(Aurora::Scene& scene, Aurora::PortraitLightPreset preset)
{
    static constexpr const char* kLightNames[4] = {"KeyLight", "FillLight", "RimLight", "KickerLight"};
    const Aurora::LightRig rig = Aurora::LightRig::MakePortraitPreset(preset);

    Aurora::SceneNode* lightsGroup = scene.FindByPath("/Lights");
    if (!lightsGroup)
        lightsGroup = &scene.CreateNode("Lights", &scene.Root(), Aurora::SceneNodeFlags::Locked);

    for (std::size_t i = 0; i < Aurora::LightRig::MaxLights; ++i)
    {
        const Aurora::AnalyticLight& src = rig.GetLight(i);
        const std::string path = std::string("/Lights/") + kLightNames[i];
        Aurora::SceneNode* lightNode = scene.FindByPath(path);
        if (!lightNode)
            lightNode = &scene.CreateNode(kLightNames[i], lightsGroup, Aurora::SceneNodeFlags::Locked);

        auto& comp = lightNode->AddComponent<Aurora::LightComponent>();
        comp.SetEnabled(i < rig.Count());
        comp.lightType_ = src.type;
        comp.color_ = src.color;
        comp.intensity_ = src.intensity;
        comp.sourceRadius_ = src.radius;
        comp.range_ = src.range;
        comp.castShadows_ = (i == 0);
        comp.priority_ = static_cast<int>(100 - i * 10);
        std::string err;
        comp.SetDirectionToLight(src.directionToLight, err);
    }
    scene.BumpRevision("digitalhuman.light_preset");
}

class DigitalHumanMaterialComponent final : public Aurora::SceneComponent
{
public:
    const Aurora::TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const Aurora::TypeDesc& StaticTypeDesc()
    {
        static const Aurora::TypeDesc desc = Aurora::TypeBuilder<DigitalHumanMaterialComponent>(
            "DigitalHumanMaterial", "Skin SSS, eye refraction, hair shading, and portrait presets")
            .Field("enabled", &DigitalHumanMaterialComponent::enabled_).Summary().Default(true)
            .EnumField("debug_view", &DigitalHumanMaterialComponent::debugView_, &GetDigitalHumanDebugViewEnum())
                .Summary().Default(DebugViewMode::Lit)
            .EnumField("camera_preset", &DigitalHumanMaterialComponent::cameraPreset_, &GetPortraitCameraPresetEnum())
                .Summary().Default(PortraitCameraPreset::Bust)
                .OnChanged([](DigitalHumanMaterialComponent& c) {
                    if (c.onApplyCameraPreset) c.onApplyCameraPreset(c.cameraPreset_);
                })
            .EnumField("light_preset", &DigitalHumanMaterialComponent::lightPreset_, &GetPortraitLightPresetEnum())
                .Summary().Default(Aurora::PortraitLightPreset::Rembrandt)
                .OnChanged([](DigitalHumanMaterialComponent& c) {
                    if (c.onApplyLightPreset) c.onApplyLightPreset(c.lightPreset_);
                })
            // Skin tuning
            .Field("sss_strength", &DigitalHumanMaterialComponent::sssStrength_).Range(0.0, 2.0).Default(1.0f)
            .Field("oil_lobe_weight", &DigitalHumanMaterialComponent::oilLobeWeight_).Range(0.0, 1.0).Default(0.24f)
            .Field("transmission_strength", &DigitalHumanMaterialComponent::transmissionStrength_).Range(0.0, 3.0).Default(1.15f)
            .Field("sheen_strength", &DigitalHumanMaterialComponent::sheenStrength_).Range(0.0, 1.5).Default(0.38f)
            .Field("detail_normal_scale", &DigitalHumanMaterialComponent::detailNormalScale_).Range(0.0, 1.5).Default(0.22f)
            .Field("roughness_multiplier", &DigitalHumanMaterialComponent::roughnessMultiplier_).Range(0.3, 1.8).Default(1.0f)
            // Eye tuning
            .Field("refraction_depth", &DigitalHumanMaterialComponent::refractionDepth_).Range(0.0, 0.14).Default(0.055f)
            .Field("pupil_scale", &DigitalHumanMaterialComponent::pupilScale_).Range(0.55, 1.75).Default(1.0f)
            .Field("caustics_strength", &DigitalHumanMaterialComponent::causticsStrength_).Range(0.0, 3.0).Default(1.4f)
            .Field("cornea_catchlight", &DigitalHumanMaterialComponent::corneaCatchlight_).Range(0.0, 3.0).Default(1.45f)
            // Hair tuning
            .Field("hair_alpha_cutoff", &DigitalHumanMaterialComponent::hairAlphaCutoff_).Range(0.2, 0.95).Default(0.72f)
            .Field("hair_specular", &DigitalHumanMaterialComponent::hairSpecular_).Range(0.0, 2.5).Default(0.95f)
            .Field("hair_transmission", &DigitalHumanMaterialComponent::hairTransmission_).Range(0.0, 2.5).Default(0.85f)
            .Field("hair_fringe_two_pass", &DigitalHumanMaterialComponent::hairFringeTwoPass_).Default(true)
            .Action("apply_camera_preset", "Move PortraitCamera to a preset framing.",
                nlohmann::json{{"type", "object"}, {"required", nlohmann::json::array({"preset"})},
                    {"properties", nlohmann::json{{"preset", nlohmann::json{{"type", "string"}}}}}},
                Aurora::AgentPermission::RuntimeMutate,
                [](DigitalHumanMaterialComponent& c, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                    if (!args.contains("preset") || !args["preset"].is_string())
                    {
                        ok = false;
                        err = "Expected string 'preset'.";
                        return nlohmann::json::object();
                    }
                    std::int64_t val = 0;
                    if (!GetPortraitCameraPresetEnum().ValueOf(args["preset"].get_ref<const std::string&>(), val))
                    {
                        ok = false;
                        err = "Unknown camera preset.";
                        return nlohmann::json::object();
                    }
                    c.cameraPreset_ = static_cast<PortraitCameraPreset>(val);
                    if (c.onApplyCameraPreset)
                        c.onApplyCameraPreset(c.cameraPreset_);
                    ok = true;
                    return c.Serialize(Aurora::AgentDetailLevel::Summary);
                })
            .Action("apply_light_preset", "Update /Lights nodes to a portrait lighting preset.",
                nlohmann::json{{"type", "object"}, {"required", nlohmann::json::array({"preset"})},
                    {"properties", nlohmann::json{{"preset", nlohmann::json{{"type", "string"}}}}}},
                Aurora::AgentPermission::RuntimeMutate,
                [](DigitalHumanMaterialComponent& c, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                    if (!args.contains("preset") || !args["preset"].is_string())
                    {
                        ok = false;
                        err = "Expected string 'preset'.";
                        return nlohmann::json::object();
                    }
                    std::int64_t val = 0;
                    if (!GetPortraitLightPresetEnum().ValueOf(args["preset"].get_ref<const std::string&>(), val))
                    {
                        ok = false;
                        err = "Unknown light preset.";
                        return nlohmann::json::object();
                    }
                    c.lightPreset_ = static_cast<Aurora::PortraitLightPreset>(val);
                    if (c.onApplyLightPreset)
                        c.onApplyLightPreset(c.lightPreset_);
                    ok = true;
                    return c.Serialize(Aurora::AgentDetailLevel::Summary);
                })
            .Build();
        return desc;
    }

    std::unique_ptr<Aurora::SceneComponent> Clone() const override
    {
        auto copy = std::make_unique<DigitalHumanMaterialComponent>(*this);
        copy->onApplyCameraPreset = {};
        copy->onApplyLightPreset = {};
        return copy;
    }

    PortraitCameraPreset cameraPreset_ = PortraitCameraPreset::Bust;
    Aurora::PortraitLightPreset lightPreset_ = Aurora::PortraitLightPreset::Rembrandt;
    DebugViewMode debugView_ = DebugViewMode::Lit;

    // Live skin tuning multipliers
    float sssStrength_ = 1.0f;
    float oilLobeWeight_ = 0.24f;
    float transmissionStrength_ = 1.15f;
    float sheenStrength_ = 0.38f;
    float detailNormalScale_ = 0.22f;
    float roughnessMultiplier_ = 1.0f;

    // Live eye tuning
    float refractionDepth_ = 0.055f;
    float pupilScale_ = 1.0f;
    float causticsStrength_ = 1.4f;
    float corneaCatchlight_ = 1.45f;

    // Live hair tuning
    float hairAlphaCutoff_ = 0.72f;
    float hairSpecular_ = 0.95f;
    float hairTransmission_ = 0.85f;
    bool hairFringeTwoPass_ = true;

    std::function<void(PortraitCameraPreset)> onApplyCameraPreset;
    std::function<void(Aurora::PortraitLightPreset)> onApplyLightPreset;
};

} // namespace DigitalHuman
