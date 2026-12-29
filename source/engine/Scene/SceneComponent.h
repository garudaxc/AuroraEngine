#pragma once

#include "Core/Reflection.h"
#include "Core/Serialization.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Aurora
{

class Scene;
class SceneNode;

class SceneComponent
{
public:
    SceneComponent() = default;
    SceneComponent(const SceneComponent& other) : enabled_(other.enabled_), owner_(nullptr) {}
    SceneComponent& operator=(const SceneComponent& other)
    {
        if (this != &other)
            enabled_ = other.enabled_;
        return *this;
    }
    virtual ~SceneComponent() = default;

    virtual const TypeDesc& GetTypeDesc() const = 0;
    virtual void* ReflectedPtr() { return this; }
    virtual const void* ReflectedPtr() const { return this; }
    std::string_view TypeName() const { return GetTypeDesc().name; }

    virtual nlohmann::json Serialize(AgentDetailLevel detail) const;
    // Scene documents can omit derived properties that are useful in diagnostics.
    virtual nlohmann::json SerializeSource() const { return Serialize(AgentDetailLevel::Full); }
    virtual bool Deserialize(const nlohmann::json& data, std::string& error);
    virtual bool ApplyPatch(const nlohmann::json& patch, bool dryRun, std::string& error);
    virtual nlohmann::json InvokeAction(std::string_view actionName, const nlohmann::json& params,
        bool& ok, std::string& error);
    virtual std::unique_ptr<SceneComponent> Clone() const = 0;

    virtual void OnAttach(SceneNode& node) { owner_ = &node; }
    virtual void OnDetach() { owner_ = nullptr; }

    bool IsEnabled() const { return enabled_; }
    void SetEnabled(bool enabled);

    SceneNode* Owner() const { return owner_; }
    Scene* OwnerScene() const;

    bool enabled_ = true;

protected:
    void MarkSceneDirty(std::string_view reason = {});

    SceneNode* owner_ = nullptr;
};

class SceneComponentRegistry
{
public:
    using FactoryFn = std::function<std::unique_ptr<SceneComponent>()>;

    static SceneComponentRegistry& Get();

    void Register(std::string typeName, const TypeDesc* desc, FactoryFn factory);
    std::unique_ptr<SceneComponent> Create(std::string_view typeName) const;
    bool Has(std::string_view typeName) const;
    const TypeDesc* FindTypeDesc(std::string_view typeName) const;
    std::vector<std::string> TypeNames() const;
    nlohmann::json DescribeAllSchemas(std::string_view filterType = {},
        AgentDetailLevel detail = AgentDetailLevel::Full) const;

private:
    struct Entry
    {
        const TypeDesc* desc = nullptr;
        FactoryFn factory;
    };

    mutable std::mutex mutex_;
    std::map<std::string, Entry, std::less<>> entries_;
};

template <typename ComponentT>
void RegisterSceneComponent(SceneComponentRegistry* registry = nullptr)
{
    const TypeDesc& desc = ComponentT::StaticTypeDesc();
    TypeRegistry::Get().Register(&desc);
    SceneComponentRegistry& target = registry ? *registry : SceneComponentRegistry::Get();
    target.Register(desc.name, &desc, []() -> std::unique_ptr<SceneComponent> {
        return std::make_unique<ComponentT>();
    });
}

void RegisterBuiltinSceneComponents(SceneComponentRegistry* registry = nullptr);

} // namespace Aurora
