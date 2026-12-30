#include "Scene/SceneComponent.h"
#include "Motion/Motion.h"
#include "Scene/AudioSource.h"
#include "Scene/ColliderComponent.h"
#include "Scene/Procedural/ProceduralPrefab.h"
#include "Scene/InstanceComponent.h"
#include "Scene/LODGroupComponent.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include "Scene/SceneNode.h"
#include "Scene/TerrainComponent.h"

namespace Aurora
{

nlohmann::json SceneComponent::Serialize(AgentDetailLevel detail) const
{
    SerializeOptions opt;
    opt.detail = detail;
    opt.includeReadOnly = true;
    opt.includeHidden = false;
    return SerializeJson(ReflectedPtr(), GetTypeDesc(), opt);
}

bool SceneComponent::Deserialize(const nlohmann::json& data, std::string& error)
{
    if (!DeserializeJson(ReflectedPtr(), GetTypeDesc(), data, error))
        return false;
    MarkSceneDirty("component.deserialize");
    return true;
}

bool SceneComponent::ApplyPatch(const nlohmann::json& patch, bool dryRun, std::string& error)
{
    PatchOptions opt;
    opt.dryRun = dryRun;
    opt.rejectUnknownFields = true;
    opt.allowReadOnly = false;
    if (!ApplyPatchJson(ReflectedPtr(), GetTypeDesc(), patch, opt, error))
        return false;
    if (!dryRun)
        MarkSceneDirty("component.patch");
    return true;
}

nlohmann::json SceneComponent::InvokeAction(std::string_view actionName, const nlohmann::json& params,
    bool& ok, std::string& error)
{
    const ActionDesc* action = GetTypeDesc().FindAction(actionName);
    if (!action || !action->invoke)
    {
        ok = false;
        error = "Unknown action '" + std::string(actionName) + "' on component '" + std::string(TypeName()) + "'.";
        return nlohmann::json::object();
    }
    return action->invoke(ReflectedPtr(), params, ok, error);
}

void SceneComponent::SetEnabled(bool enabled)
{
    if (enabled_ == enabled)
        return;
    enabled_ = enabled;
    MarkSceneDirty("component.enabled");
}

Scene* SceneComponent::OwnerScene() const
{
    return owner_ ? owner_->OwnerScene() : nullptr;
}

void SceneComponent::MarkSceneDirty(std::string_view reason)
{
    if (Scene* scene = OwnerScene())
    {
        if (owner_)
            scene->MarkSpatialDirty(owner_->Id());
        scene->BumpRevision(reason);
    }
}

SceneComponentRegistry& SceneComponentRegistry::Get()
{
    static SceneComponentRegistry instance;
    static std::once_flag initFlag;
    std::call_once(initFlag, []() {
        RegisterBuiltinSceneComponents(&instance);
    });
    return instance;
}

void SceneComponentRegistry::Register(std::string typeName, const TypeDesc* desc, FactoryFn factory)
{
    if (typeName.empty() || !factory)
        return;
    std::lock_guard<std::mutex> lock(mutex_);
    entries_[std::move(typeName)] = Entry{desc, std::move(factory)};
}

std::unique_ptr<SceneComponent> SceneComponentRegistry::Create(std::string_view typeName) const
{
    FactoryFn factory;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(typeName);
        if (it == entries_.end() || !it->second.factory)
            return nullptr;
        factory = it->second.factory;
    }
    return factory();
}

bool SceneComponentRegistry::Has(std::string_view typeName) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.find(typeName) != entries_.end();
}

const TypeDesc* SceneComponentRegistry::FindTypeDesc(std::string_view typeName) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(typeName);
    return it == entries_.end() ? nullptr : it->second.desc;
}

std::vector<std::string> SceneComponentRegistry::TypeNames() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> result;
    result.reserve(entries_.size());
    for (const auto& [name, _] : entries_)
        result.push_back(name);
    return result;
}

nlohmann::json SceneComponentRegistry::DescribeAllSchemas(std::string_view filterType, AgentDetailLevel detail) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    nlohmann::json schemas = nlohmann::json::object();
    for (const auto& [name, entry] : entries_)
    {
        if (!filterType.empty() && name != filterType)
            continue;
        if (!entry.desc)
            continue;
        if (detail == AgentDetailLevel::Full)
        {
            schemas[name] = BuildJsonSchema(*entry.desc);
            continue;
        }
        // Avoid building the recursive schemas (including defaults and enum lists) for discovery.
        nlohmann::json fields = nlohmann::json::array();
        for (const auto& field : entry.desc->fields)
        {
            if (!field.IsHidden() && field.IsSummary())
                fields.push_back({{"name", field.name}, {"type", FieldTypeName(field.type)},
                    {"read_only", field.IsReadOnly()}});
        }
        nlohmann::json actions = nlohmann::json::array();
        for (const auto& action : entry.desc->actions)
            actions.push_back({{"name", action.name}, {"summary", action.summary},
                {"permission", AgentPermissionName(action.permission)}});
        schemas[name] = {{"name", name}, {"description", entry.desc->description},
            {"field_count", entry.desc->fields.size()}, {"fields", std::move(fields)}, {"actions", std::move(actions)}};
    }
    return schemas;
}

void RegisterBuiltinSceneComponents(SceneComponentRegistry* registry)
{
    static std::once_flag regFlag;
    std::call_once(regFlag, [registry]() {
        SceneComponentRegistry& target = registry ? *registry : SceneComponentRegistry::Get();
        TypeRegistry::Get().Register(&Transform::StaticTypeDesc());
        TypeRegistry::Get().Register(&GetBloomSettingsTypeDesc());
        TypeRegistry::Get().Register(&GetFogSettingsTypeDesc());
        TypeRegistry::Get().Register(&GetEnvironmentSettingsTypeDesc());
        TypeRegistry::Get().Register(&GetInfiniteGroundSettingsTypeDesc());
        TypeRegistry::Get().Register(&GetRtaoSettingsTypeDesc());
        TypeRegistry::Get().Register(&GetRtShadowSettingsTypeDesc());

        RegisterSceneComponent<CameraComponent>(&target);
        RegisterSceneComponent<LightComponent>(&target);
        RegisterSceneComponent<PrefabInstance>(&target);
        RegisterSceneComponent<Motion::Binding>(&target);
        RegisterSceneComponent<AudioSource>(&target);
        RegisterSceneComponent<ModelComponent>(&target);
        RegisterSceneComponent<EnvironmentComponent>(&target);
        RegisterSceneComponent<OceanComponent>(&target);
        RegisterSceneComponent<PostProcessComponent>(&target);
        RegisterSceneComponent<ParticleSystemComponent>(&target);
        RegisterSceneComponent<ParticleEffectComponent>(&target);
        RegisterSceneComponent<InstanceComponent>(&target);
        RegisterSceneComponent<LODGroupComponent>(&target);
        RegisterSceneComponent<TerrainComponent>(&target);
        RegisterSceneComponent<ColliderComponent>(&target);
    });
}

} // namespace Aurora
