#include "Scene/SceneComponent.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include "Scene/SceneNode.h"

namespace Aurora
{

nlohmann::json SceneComponent::Serialize(AgentDetailLevel detail) const
{
    SerializeOptions opt;
    opt.detail = detail;
    opt.includeReadOnly = true;
    opt.includeHidden = false;
    return SerializeJson(this, GetTypeDesc(), opt);
}

bool SceneComponent::Deserialize(const nlohmann::json& data, std::string& error)
{
    if (!DeserializeJson(this, GetTypeDesc(), data, error))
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
    if (!ApplyPatchJson(this, GetTypeDesc(), patch, opt, error))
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
    return action->invoke(this, params, ok, error);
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
        scene->BumpRevision(reason);
}

SceneComponentRegistry& SceneComponentRegistry::Get()
{
    static SceneComponentRegistry instance;
    static bool builtinsRegistered = false;
    if (!builtinsRegistered)
    {
        builtinsRegistered = true;
        RegisterBuiltinSceneComponents();
    }
    return instance;
}

void SceneComponentRegistry::Register(std::string typeName, const TypeDesc* desc, FactoryFn factory)
{
    if (typeName.empty() || !factory)
        return;
    entries_[std::move(typeName)] = Entry{desc, std::move(factory)};
}

std::unique_ptr<SceneComponent> SceneComponentRegistry::Create(std::string_view typeName) const
{
    const auto it = entries_.find(typeName);
    if (it == entries_.end() || !it->second.factory)
        return nullptr;
    return it->second.factory();
}

bool SceneComponentRegistry::Has(std::string_view typeName) const
{
    return entries_.find(typeName) != entries_.end();
}

const TypeDesc* SceneComponentRegistry::FindTypeDesc(std::string_view typeName) const
{
    const auto it = entries_.find(typeName);
    return it == entries_.end() ? nullptr : it->second.desc;
}

std::vector<std::string> SceneComponentRegistry::TypeNames() const
{
    std::vector<std::string> result;
    result.reserve(entries_.size());
    for (const auto& [name, _] : entries_)
        result.push_back(name);
    return result;
}

nlohmann::json SceneComponentRegistry::DescribeAllSchemas(std::string_view filterType, AgentDetailLevel detail) const
{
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

void RegisterBuiltinSceneComponents()
{
    static bool registered = false;
    if (registered)
        return;
    registered = true;

    TypeRegistry::Get().Register(&Transform::StaticTypeDesc());
    TypeRegistry::Get().Register(&GetBloomSettingsTypeDesc());
    TypeRegistry::Get().Register(&GetFogSettingsTypeDesc());
    TypeRegistry::Get().Register(&GetEnvironmentSettingsTypeDesc());
    TypeRegistry::Get().Register(&GetInfiniteGroundSettingsTypeDesc());
    TypeRegistry::Get().Register(&GetRtaoSettingsTypeDesc());
    TypeRegistry::Get().Register(&GetRtShadowSettingsTypeDesc());

    RegisterSceneComponent<CameraComponent>();
    RegisterSceneComponent<LightComponent>();
    RegisterSceneComponent<ModelComponent>();
    RegisterSceneComponent<EnvironmentComponent>();
    RegisterSceneComponent<PostProcessComponent>();
    RegisterSceneComponent<ParticleSystemComponent>();
}

} // namespace Aurora
