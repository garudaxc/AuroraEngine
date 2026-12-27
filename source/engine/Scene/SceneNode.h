#pragma once

#include "Scene/AABB.h"
#include "Scene/SceneComponent.h"
#include "Scene/SceneTypes.h"
#include "Scene/Transform.h"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace Aurora
{

class Scene;

class SceneNode
{
public:
    SceneNode(Scene& scene, NodeId id, std::string name, SceneNodeFlags flags = SceneNodeFlags::None);
    ~SceneNode();

    SceneNode(const SceneNode&) = delete;
    SceneNode& operator=(const SceneNode&) = delete;

    NodeId Id() const { return id_; }
    const std::string& Name() const { return name_; }
    void SetName(std::string name);

    SceneNodeFlags Flags() const { return flags_; }
    void SetFlags(SceneNodeFlags flags) { flags_ = flags; }
    bool IsPrefabDerived() const { return prefabDerived_; }
    bool IsLocked() const { return HasNodeFlag(flags_, SceneNodeFlags::Locked); }

    bool IsActive() const { return active_; }
    void SetActive(bool active);
    bool IsActiveInHierarchy() const;

    const std::vector<std::string>& Tags() const { return tags_; }
    void SetTags(std::vector<std::string> tags);
    void AddTag(std::string tag);
    bool HasTag(std::string_view tag) const;

    Scene* OwnerScene() const { return scene_; }
    SceneNode* Parent() const { return parent_; }
    const std::vector<SceneNode*>& Children() const { return children_; }
    bool IsAncestorOf(const SceneNode& candidate) const;
    std::string Path() const;

    // Local transform
    const Transform& LocalTransform() const { return localTransform_; }
    void SetLocalTransform(const Transform& transform);
    // Simulation output: invalidate cached bounds and transforms, not authoring history.
    void SetSimulatedLocalTransform(const Transform& transform);
    void SetLocalPosition(const Vector3f& position);
    void SetLocalRotation(const Quaternionf& rotation);
    void SetLocalEulerDegrees(const Vector3f& eulerDeg);
    void SetLocalScale(const Vector3f& scale);

    // World transform (cached with lazy dirty propagation)
    const Matrix4f& WorldMatrix() const;
    Matrix4f WorldNormalMatrix() const;
    Transform WorldTransform() const;
    Vector3f WorldPosition() const;
    Quaternionf WorldRotation() const;
    Vector3f WorldScale() const;
    Vector3f WorldForward() const;
    Vector3f WorldRight() const;
    Vector3f WorldUp() const;

    void SetWorldTransform(const Transform& world);
    void SetWorldPosition(const Vector3f& worldPos);
    void SetWorldRotation(const Quaternionf& worldRot);
    void LookAt(const Vector3f& worldTarget, const Vector3f& worldUp = Vector3f::UNIT_Z);

    void MarkTransformDirty();

    // Bounds
    AABB LocalBounds() const;
    AABB WorldBounds(bool includeChildren = true) const;

    // Components
    template <typename T, typename... Args>
    T& AddComponent(Args&&... args)
    {
        static_assert(std::is_base_of_v<SceneComponent, T>, "T must derive from SceneComponent");
        if (T* existing = GetComponent<T>())
            return *existing;
        auto comp = std::make_unique<T>(std::forward<Args>(args)...);
        T* ptr = comp.get();
        AttachComponentInternal(std::move(comp));
        return *ptr;
    }

    template <typename T>
    T* GetComponent()
    {
        static_assert(std::is_base_of_v<SceneComponent, T>, "T must derive from SceneComponent");
        const std::string_view typeName = T::StaticTypeDesc().name;
        return static_cast<T*>(GetComponentByType(typeName));
    }

    template <typename T>
    const T* GetComponent() const
    {
        static_assert(std::is_base_of_v<SceneComponent, T>, "T must derive from SceneComponent");
        const std::string_view typeName = T::StaticTypeDesc().name;
        return static_cast<const T*>(GetComponentByType(typeName));
    }

    template <typename T>
    bool HasComponent() const
    {
        return GetComponent<T>() != nullptr;
    }

    template <typename T>
    bool RemoveComponent()
    {
        return RemoveComponentByType(T::StaticTypeDesc().name);
    }

    SceneComponent* AddComponentByType(std::string_view typeName, std::string& error);
    SceneComponent* GetComponentByType(std::string_view typeName);
    const SceneComponent* GetComponentByType(std::string_view typeName) const;
    bool RemoveComponentByType(std::string_view typeName);
    bool HasComponentByType(std::string_view typeName) const;
    const std::vector<std::unique_ptr<SceneComponent>>& Components() const { return components_; }

    nlohmann::json SerializeNode(AgentDetailLevel detail, bool includeChildren = false, int maxDepth = -1,
                                 bool sourceOnly = false) const;

private:
    friend class Scene;
    friend class PrefabInstance;
    bool prefabDerived_ = false;

    void AttachComponentInternal(std::unique_ptr<SceneComponent> comp);
    void AddChildRaw(SceneNode* child);
    void RemoveChildRaw(SceneNode* child);

    Scene* scene_ = nullptr;
    NodeId id_ = InvalidNodeId;
    std::string name_;
    std::vector<std::string> tags_;
    SceneNodeFlags flags_ = SceneNodeFlags::None;
    bool active_ = true;

    SceneNode* parent_ = nullptr;
    std::vector<SceneNode*> children_;

    Transform localTransform_;
    mutable Matrix4f worldMatrix_ = Matrix4f::IDENTITY;
    mutable bool worldDirty_ = true;

    std::vector<std::unique_ptr<SceneComponent>> components_;
};

} // namespace Aurora
