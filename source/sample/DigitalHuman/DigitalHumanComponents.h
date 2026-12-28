#pragma once

#include "Core/Reflection.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponent.h"
#include "Scene/SceneComponents.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace DigitalHuman
{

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

class DigitalHumanMaterialComponent final : public Aurora::SceneComponent
{
public:
    const Aurora::TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const Aurora::TypeDesc& StaticTypeDesc()
    {
        static const Aurora::TypeDesc desc = Aurora::TypeBuilder<DigitalHumanMaterialComponent>(
            "DigitalHumanMaterial", "Skin SSS, eye refraction, hair shading, and portrait focus")
            .Field("enabled", &DigitalHumanMaterialComponent::enabled_).Summary().Default(true)
            .EnumField("debug_view", &DigitalHumanMaterialComponent::debugView_, &GetDigitalHumanDebugViewEnum())
                .Summary().Default(DebugViewMode::Lit)
            .Field("studio_shot", &DigitalHumanMaterialComponent::studioShot_).Range(0, 64).Summary().Default(0)
                .OnChanged([](DigitalHumanMaterialComponent& c) {
                    if (c.onShot) c.onShot(c.studioShot_);
                })
            .Field("lock_lights", &DigitalHumanMaterialComponent::lockLights_).Default(false)
            .Field("auto_focus", &DigitalHumanMaterialComponent::autoFocus_).Summary().Default(true)
            .Field("tracking", &DigitalHumanMaterialComponent::tracking_).ReadOnly().Summary()
            .Field("focus_distance", &DigitalHumanMaterialComponent::focusDistance_).Summary()
                .Range(0.01, 20.0).Unit("meters").Default(1.0f)
            .Field("focus_offset", &DigitalHumanMaterialComponent::focusOffset_)
                .Range(-0.1, 0.1).Unit("meters").Default(0.0f)
            .Field("blur_scale", &DigitalHumanMaterialComponent::blurScale_).Range(0.0, 2.0).Default(1.0f)
            .Field("exposure_offset", &DigitalHumanMaterialComponent::exposureOffset_)
                .Range(-3.0, 3.0).Unit("EV").Default(0.0f)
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
            .Build();
        return desc;
    }

    std::unique_ptr<Aurora::SceneComponent> Clone() const override
    {
        auto copy = std::make_unique<DigitalHumanMaterialComponent>(*this);
        copy->onShot = {};
        return copy;
    }

    DebugViewMode debugView_ = DebugViewMode::Lit;

    int studioShot_ = 0;
    bool lockLights_ = false;
    std::function<void(int)> onShot;

    bool autoFocus_ = true;
    bool tracking_ = false;
    float focusDistance_ = 1.0f;
    float focusOffset_ = 0.0f;
    float blurScale_ = 1.0f;
    float exposureOffset_ = 0.0f;

    void ResetLens()
    {
        autoFocus_ = true;
        tracking_ = false;
        focusOffset_ = exposureOffset_ = 0.0f;
        blurScale_ = 1.0f;
    }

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
};

} // namespace DigitalHuman
