#pragma once

#include "Math/Vector.h"
#include "Scene/SceneComponent.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

enum class OccluderRole : std::uint8_t
{
    Auto = 0,
    ForceOccluder = 1,
    NeverOccluder = 2,
};

enum class LodFadeMode : std::uint8_t
{
    None = 0,
    CrossFadeDither = 1,
};

struct LodGroupEntry
{
    std::uint32_t level = 0;
    std::string assetPath;
    float screenSizeThreshold = 0.0f;
};

class LODGroupComponent final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;

    nlohmann::json Serialize(AgentDetailLevel detail) const override;
    bool Deserialize(const nlohmann::json& data, std::string& error) override;
    bool ApplyPatch(const nlohmann::json& patch, bool dryRun, std::string& error) override;

    float lodBias_ = 1.0f;
    float cullDistanceM_ = 0.0f;      // <= 0 disables hard distance culling
    float minScreenSize_ = 0.006f;    // <= 0 disables minimum screen-size culling
    int forcedLod_ = -1;              // -1 = automatic, 0..3 = lock LOD level
    // Non-zero components override default .mesh thresholds for LOD0..LOD3.
    Vector4f thresholdOverrides_{0.0f, 0.0f, 0.0f, 0.0f};
    OccluderRole occluderRole_ = OccluderRole::Auto;
    LodFadeMode fadeMode_ = LodFadeMode::None;
    std::vector<LodGroupEntry> entries_;

    // Resolves effective thresholds for up to 4 LOD levels given mesh defaults.
    void ResolveThresholds(const std::vector<float>& meshDefaults, float outThresholds[4]) const;
};

inline int ResolveEffectiveForcedLod(const LODGroupComponent* lodGroup, int modelForcedLod)
{
    if (lodGroup && lodGroup->IsEnabled() && lodGroup->forcedLod_ >= 0)
        return lodGroup->forcedLod_;
    return modelForcedLod;
}

const EnumDesc& GetOccluderRoleEnum();
const EnumDesc& GetLodFadeModeEnum();

} // namespace Aurora
