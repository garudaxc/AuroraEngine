#include "Scene/LODGroupComponent.h"
#include "Scene/Scene.h"
#include "Scene/SceneNode.h"

#include <algorithm>
#include <cmath>

namespace Aurora
{
namespace
{

using nlohmann::json;

bool ParseEntriesJson(const json& arr, std::vector<LodGroupEntry>& out, std::string& error)
{
    if (!arr.is_array())
    {
        error = "LODGroup.entries must be an array.";
        return false;
    }
    if (arr.size() > 8)
    {
        error = "LODGroup.entries supports at most 8 entries.";
        return false;
    }
    std::vector<LodGroupEntry> parsed;
    parsed.reserve(arr.size());
    for (std::size_t i = 0; i < arr.size(); ++i)
    {
        const auto& item = arr[i];
        if (!item.is_object())
        {
            error = "LODGroup.entries[" + std::to_string(i) + "] must be an object.";
            return false;
        }
        LodGroupEntry entry;
        if (item.contains("level"))
        {
            if (!item["level"].is_number_integer() || item["level"].get<int>() < 0 || item["level"].get<int>() > 3)
            {
                error = "LODGroup.entries[" + std::to_string(i) + "].level must be an integer in [0, 3].";
                return false;
            }
            entry.level = static_cast<std::uint32_t>(item["level"].get<int>());
        }
        if (item.contains("asset_path"))
        {
            if (!item["asset_path"].is_string())
            {
                error = "LODGroup.entries[" + std::to_string(i) + "].asset_path must be a string.";
                return false;
            }
            entry.assetPath = item["asset_path"].get<std::string>();
        }
        else if (item.contains("asset"))
        {
            if (!item["asset"].is_string())
            {
                error = "LODGroup.entries[" + std::to_string(i) + "].asset must be a string.";
                return false;
            }
            const std::string raw = item["asset"].get<std::string>();
            entry.assetPath = raw.rfind("asset://", 0) == 0 ? raw : ("asset://" + raw);
        }
        if (item.contains("screen_size"))
        {
            if (!item["screen_size"].is_number())
            {
                error = "LODGroup.entries[" + std::to_string(i) + "].screen_size must be a number.";
                return false;
            }
            const float v = item["screen_size"].get<float>();
            if (!std::isfinite(v) || v < 0.0f || v > 10.0f)
            {
                error = "LODGroup.entries[" + std::to_string(i) + "].screen_size out of range.";
                return false;
            }
            entry.screenSizeThreshold = v;
        }
        parsed.push_back(std::move(entry));
    }
    out = std::move(parsed);
    return true;
}

json SerializeEntriesJson(const std::vector<LodGroupEntry>& entries)
{
    json arr = json::array();
    for (const auto& e : entries)
    {
        json row{
            {"level", e.level},
            {"screen_size", e.screenSizeThreshold},
        };
        if (!e.assetPath.empty())
            row["asset_path"] = e.assetPath;
        arr.push_back(std::move(row));
    }
    return arr;
}

} // namespace

const EnumDesc& GetOccluderRoleEnum()
{
    static const EnumDesc desc{
        "OccluderRole",
        {
            {"Auto", 0},
            {"ForceOccluder", 1},
            {"NeverOccluder", 2},
        },
    };
    return desc;
}

const EnumDesc& GetLodFadeModeEnum()
{
    static const EnumDesc desc{
        "LodFadeMode",
        {
            {"None", 0},
            {"CrossFadeDither", 1},
        },
    };
    return desc;
}

const TypeDesc& LODGroupComponent::StaticTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<LODGroupComponent>(
        "LODGroup", "Per-node and GPU-driven LOD thresholds, culling distance and Hi-Z occluder role")
        .Field("enabled", &LODGroupComponent::enabled_).Summary().Default(true)
            .Help("Enable LODGroup overrides")
        .Field("lod_bias", &LODGroupComponent::lodBias_).Summary().Range(0.05, 16.0).Default(1.0f)
            .Help("Multiplier on projected screen size (>1 keeps higher detail farther)")
        .Field("cull_distance_m", &LODGroupComponent::cullDistanceM_).Summary().Range(0.0, 100000.0).Unit("meters").Default(0.0f)
            .Help("Hard distance cull limit in meters (<=0 disables)")
        .Field("min_screen_size", &LODGroupComponent::minScreenSize_).Summary().Range(0.0, 2.0).Default(0.006f)
            .Help("Minimum projected screen height ratio before culling (<=0 disables)")
        .Field("forced_lod", &LODGroupComponent::forcedLod_).Summary().Range(-1.0, 3.0).Default(-1)
            .Help("Lock LOD level (-1=auto, 0..3)")
        .Field("threshold_overrides", &LODGroupComponent::thresholdOverrides_)
            .Default(Vector4f(0.0f, 0.0f, 0.0f, 0.0f))
            .Help("Optional per-LOD [lod0, lod1, lod2, lod3] screen-size thresholds (0=inherit)")
        .EnumField("occluder_role", &LODGroupComponent::occluderRole_, &GetOccluderRoleEnum())
            .Summary().Default(OccluderRole::Auto)
            .Help("Participation in Depth Pre-pass / Hi-Z occlusion")
        .EnumField("fade_mode", &LODGroupComponent::fadeMode_, &GetLodFadeModeEnum())
            .Default(LodFadeMode::None)
            .Help("LOD transition mode (CrossFadeDither reserved for foliage)")
        .JsonProperty("entries",
            [](const LODGroupComponent& c, AgentDetailLevel) -> nlohmann::json {
                return SerializeEntriesJson(c.entries_);
            },
            [](LODGroupComponent& c, const nlohmann::json& val, std::string& err) -> bool {
                std::vector<LodGroupEntry> parsed;
                if (!ParseEntriesJson(val, parsed, err))
                    return false;
                c.entries_ = std::move(parsed);
                return true;
            },
            [](const nlohmann::json& val, std::string& err) -> bool {
                std::vector<LodGroupEntry> parsed;
                return ParseEntriesJson(val, parsed, err);
            })
            .Help("Optional per-LOD level/asset_path/screen_size override list")
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> LODGroupComponent::Clone() const
{
    auto copy = std::make_unique<LODGroupComponent>();
    copy->enabled_ = enabled_;
    copy->lodBias_ = lodBias_;
    copy->cullDistanceM_ = cullDistanceM_;
    copy->minScreenSize_ = minScreenSize_;
    copy->forcedLod_ = forcedLod_;
    copy->thresholdOverrides_ = thresholdOverrides_;
    copy->occluderRole_ = occluderRole_;
    copy->fadeMode_ = fadeMode_;
    copy->entries_ = entries_;
    return copy;
}

nlohmann::json LODGroupComponent::Serialize(AgentDetailLevel detail) const
{
    json out = SceneComponent::Serialize(detail);
    if (detail == AgentDetailLevel::Full || !entries_.empty())
        out["entries"] = SerializeEntriesJson(entries_);
    return out;
}

bool LODGroupComponent::Deserialize(const nlohmann::json& data, std::string& error)
{
    if (!data.is_object())
    {
        error = "Expected JSON object for LODGroup.";
        return false;
    }
    json stripped = data;
    std::vector<LodGroupEntry> parsedEntries;
    bool hasEntries = false;
    if (stripped.contains("entries"))
    {
        if (!ParseEntriesJson(stripped["entries"], parsedEntries, error))
            return false;
        stripped.erase("entries");
        hasEntries = true;
    }
    if (!SceneComponent::Deserialize(stripped, error))
        return false;
    if (hasEntries)
        entries_ = std::move(parsedEntries);
    else
        entries_.clear();
    return true;
}

bool LODGroupComponent::ApplyPatch(const nlohmann::json& patch, bool dryRun, std::string& error)
{
    if (!patch.is_object())
    {
        error = "Expected JSON object patch for LODGroup.";
        return false;
    }
    json stripped = patch;
    std::vector<LodGroupEntry> parsedEntries;
    bool hasEntries = false;
    if (stripped.contains("entries"))
    {
        if (!ParseEntriesJson(stripped["entries"], parsedEntries, error))
            return false;
        stripped.erase("entries");
        hasEntries = true;
    }
    if (!stripped.empty() && !SceneComponent::ApplyPatch(stripped, dryRun, error))
        return false;
    if (!dryRun && hasEntries)
    {
        entries_ = std::move(parsedEntries);
        MarkSceneDirty("lod_group.entries");
    }
    return true;
}

void LODGroupComponent::ResolveThresholds(const std::vector<float>& meshDefaults, float outThresholds[4]) const
{
    static constexpr float kDefaultFallback[4] = {1.0f, 0.25f, 0.10f, 0.03f};
    const float overrides[4] = {
        thresholdOverrides_.x, thresholdOverrides_.y, thresholdOverrides_.z, thresholdOverrides_.w};
    for (int i = 0; i < 4; ++i)
    {
        if (overrides[i] > 0.0f)
        {
            outThresholds[i] = overrides[i];
        }
        else if (static_cast<std::size_t>(i) < meshDefaults.size() && meshDefaults[static_cast<std::size_t>(i)] > 0.0f)
        {
            outThresholds[i] = meshDefaults[static_cast<std::size_t>(i)];
        }
        else
        {
            outThresholds[i] = kDefaultFallback[i];
        }
    }
    for (const auto& entry : entries_)
    {
        if (entry.level < 4u && entry.screenSizeThreshold > 0.0f)
            outThresholds[entry.level] = entry.screenSizeThreshold;
    }
    for (int i = 1; i < 4; ++i)
        outThresholds[i] = (std::min)(outThresholds[i], outThresholds[i - 1]);
}

} // namespace Aurora
