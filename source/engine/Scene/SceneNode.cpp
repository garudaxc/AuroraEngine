#include "Scene/SceneNode.h"
#include "Scene/InstanceComponent.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include "Scene/TerrainComponent.h"

#include <algorithm>

namespace Aurora
{
namespace
{

AABB TransformAabb(const AABB& local, const Matrix4f& world)
{
    AABB result;
    if (local.vMin.x > local.vMax.x || local.vMin.y > local.vMax.y || local.vMin.z > local.vMax.z)
        return result;
    for (unsigned corner = 0; corner < 8; ++corner)
    {
        const Vector3f p(
            (corner & 1u) ? local.vMax.x : local.vMin.x,
            (corner & 2u) ? local.vMax.y : local.vMin.y,
            (corner & 4u) ? local.vMax.z : local.vMin.z);
        result.Merge(p * world);
    }
    return result;
}

} // namespace

SceneNode::SceneNode(Scene& scene, NodeId id, std::string name, SceneNodeFlags flags)
    : scene_(&scene), id_(id), name_(std::move(name)), flags_(flags)
{
}

SceneNode::~SceneNode()
{
    for (auto& comp : components_)
    {
        if (comp)
            comp->OnDetach();
    }
}

void SceneNode::SetName(std::string name)
{
    if (name_ == name)
        return;
    name_ = std::move(name);
    if (scene_)
        scene_->BumpRevision("node.rename");
}

void SceneNode::SetActive(bool active)
{
    if (active_ == active)
        return;
    active_ = active;
    if (scene_)
    {
        std::function<void(SceneNode&)> markSubtree = [&](SceneNode& n) {
            scene_->MarkSpatialDirty(n.Id());
            for (SceneNode* c : n.children_)
            {
                if (c)
                    markSubtree(*c);
            }
        };
        markSubtree(*this);
        scene_->BumpRevision("node.active");
    }
}

bool SceneNode::IsActiveInHierarchy() const
{
    const SceneNode* cursor = this;
    while (cursor)
    {
        if (!cursor->active_)
            return false;
        cursor = cursor->parent_;
    }
    return true;
}

void SceneNode::SetTags(std::vector<std::string> tags)
{
    tags_ = std::move(tags);
    if (scene_)
        scene_->BumpRevision("node.tags");
}

void SceneNode::AddTag(std::string tag)
{
    if (!HasTag(tag))
    {
        tags_.push_back(std::move(tag));
        if (scene_)
            scene_->BumpRevision("node.tags");
    }
}

bool SceneNode::HasTag(std::string_view tag) const
{
    return std::any_of(tags_.begin(), tags_.end(),
        [tag](const std::string& item) { return item == tag; });
}

bool SceneNode::IsAncestorOf(const SceneNode& candidate) const
{
    const SceneNode* cursor = candidate.parent_;
    while (cursor)
    {
        if (cursor == this)
            return true;
        cursor = cursor->parent_;
    }
    return false;
}

std::string SceneNode::Path() const
{
    if (!parent_)
        return "/";
    std::vector<std::string_view> segments;
    const SceneNode* cursor = this;
    while (cursor && cursor->parent_)
    {
        segments.push_back(cursor->name_);
        cursor = cursor->parent_;
    }
    std::string out;
    for (auto it = segments.rbegin(); it != segments.rend(); ++it)
    {
        out.push_back('/');
        out.append(*it);
    }
    return out;
}

void SceneNode::SetLocalTransform(const Transform& transform)
{
    SetSimulatedLocalTransform(transform);
    if (scene_)
        scene_->BumpRevision("node.transform");
}

void SceneNode::SetSimulatedLocalTransform(const Transform& transform)
{
    localTransform_ = transform;
    MarkTransformDirty();
}

void SceneNode::SetLocalPosition(const Vector3f& position)
{
    localTransform_.SetTranslation(position);
    MarkTransformDirty();
    if (scene_)
        scene_->BumpRevision("node.transform");
}

void SceneNode::SetLocalRotation(const Quaternionf& rotation)
{
    localTransform_.SetRotation(rotation);
    MarkTransformDirty();
    if (scene_)
        scene_->BumpRevision("node.transform");
}

void SceneNode::SetLocalEulerDegrees(const Vector3f& eulerDeg)
{
    localTransform_.SetEulerDegrees(eulerDeg);
    MarkTransformDirty();
    if (scene_)
        scene_->BumpRevision("node.transform");
}

void SceneNode::SetLocalScale(const Vector3f& scale)
{
    localTransform_.SetScale(scale);
    MarkTransformDirty();
    if (scene_)
        scene_->BumpRevision("node.transform");
}

void SceneNode::MarkTransformDirty()
{
    worldDirty_ = true;
    if (scene_)
        scene_->MarkSpatialDirty(id_);
    for (SceneNode* child : children_)
    {
        if (child)
            child->MarkTransformDirty();
    }
}

const Matrix4f& SceneNode::WorldMatrix() const
{
    if (worldDirty_)
    {
        const Matrix4f local = localTransform_.GetMatrix();
        if (parent_)
            MatrixMultiply(worldMatrix_, local, parent_->WorldMatrix());
        else
            worldMatrix_ = local;
        worldDirty_ = false;
    }
    return worldMatrix_;
}

Matrix4f SceneNode::WorldNormalMatrix() const
{
    const Matrix4f& m = WorldMatrix();
    const Matrix3f linear(
        m._11, m._12, m._13,
        m._21, m._22, m._23,
        m._31, m._32, m._33);
    Matrix3f invLinear;
    MatrixInverse(invLinear, linear);
    invLinear.TransposeSelf();
    return Matrix4f(
        invLinear._11, invLinear._12, invLinear._13, 0.0f,
        invLinear._21, invLinear._22, invLinear._23, 0.0f,
        invLinear._31, invLinear._32, invLinear._33, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
}

Transform SceneNode::WorldTransform() const
{
    return Transform::FromMatrix(WorldMatrix());
}

Vector3f SceneNode::WorldPosition() const
{
    const Matrix4f& m = WorldMatrix();
    return Vector3f(m._41, m._42, m._43);
}

Quaternionf SceneNode::WorldRotation() const
{
    return WorldTransform().GetRotation();
}

Vector3f SceneNode::WorldScale() const
{
    return WorldTransform().GetScale();
}

Vector3f SceneNode::WorldForward() const
{
    const Matrix4f& m = WorldMatrix();
    Vector3f dir(m._21, m._22, m._23);
    if (dir.LengthSQ() > 1e-10f)
        dir.Normalize();
    else
        dir = Vector3f::UNIT_Y;
    return dir;
}

Vector3f SceneNode::WorldRight() const
{
    const Matrix4f& m = WorldMatrix();
    Vector3f dir(m._11, m._12, m._13);
    if (dir.LengthSQ() > 1e-10f)
        dir.Normalize();
    else
        dir = Vector3f::UNIT_X;
    return dir;
}

Vector3f SceneNode::WorldUp() const
{
    const Matrix4f& m = WorldMatrix();
    Vector3f dir(m._31, m._32, m._33);
    if (dir.LengthSQ() > 1e-10f)
        dir.Normalize();
    else
        dir = Vector3f::UNIT_Z;
    return dir;
}

namespace
{
bool IsZeroMatrix(const Matrix4f& m)
{
    for (int i = 0; i < 16; ++i)
    {
        if (m.m[i] != 0.0f)
            return false;
    }
    return true;
}
} // namespace

void SceneNode::SetWorldTransform(const Transform& world)
{
    if (!parent_)
    {
        SetLocalTransform(world);
        return;
    }
    Matrix4f invParent = Matrix4f::ZERO;
    MatrixInverse(invParent, parent_->WorldMatrix());
    if (IsZeroMatrix(invParent))
        return;
    Matrix4f local;
    MatrixMultiply(local, world.GetMatrix(), invParent);
    SetLocalTransform(Transform::FromMatrix(local));
}

void SceneNode::SetWorldPosition(const Vector3f& worldPos)
{
    if (!parent_)
    {
        SetLocalPosition(worldPos);
        return;
    }
    Matrix4f invParent = Matrix4f::ZERO;
    MatrixInverse(invParent, parent_->WorldMatrix());
    if (IsZeroMatrix(invParent))
        return;
    SetLocalPosition(worldPos * invParent);
}

void SceneNode::SetWorldRotation(const Quaternionf& worldRot)
{
    if (!parent_)
    {
        SetLocalRotation(worldRot);
        return;
    }
    const Quaternionf parentRotInv = parent_->WorldRotation().Inverse();
    Quaternionf localRot;
    QuaternionMultiply(localRot, parentRotInv, worldRot);
    SetLocalRotation(localRot);
}

void SceneNode::LookAt(const Vector3f& worldTarget, const Vector3f& worldUp)
{
    Transform world = WorldTransform();
    world.LookAt(world.GetTranslation(), worldTarget, worldUp);
    SetWorldRotation(world.GetRotation());
}

AABB SceneNode::LocalBounds() const
{
    AABB bounds;
    if (const auto* model = GetComponent<ModelComponent>())
    {
        if (model->IsEnabled() && model->visible_)
        {
            if (const auto* inst = GetComponent<InstanceComponent>())
            {
                if (inst->IsEnabled())
                {
                    inst->EnsureGenerated(model->LocalBounds());
                    bounds.Merge(inst->LocalBounds());
                }
                else
                {
                    bounds.Merge(model->LocalBounds());
                }
            }
            else
            {
                bounds.Merge(model->LocalBounds());
            }
        }
    }
    if (const auto* terrain = GetComponent<TerrainComponent>())
    {
        if (terrain->IsEnabled() && terrain->visible_)
            bounds.Merge(terrain->LocalBounds());
    }
    return bounds;
}

AABB SceneNode::WorldBounds(bool includeChildren) const
{
    AABB result = TransformAabb(LocalBounds(), WorldMatrix());
    if (includeChildren)
    {
        for (const SceneNode* child : children_)
        {
            if (child && child->IsActive())
                result.Merge(child->WorldBounds(true));
        }
    }
    return result;
}

void SceneNode::AttachComponentInternal(std::unique_ptr<SceneComponent> comp)
{
    SceneComponent* ptr = comp.get();
    components_.push_back(std::move(comp));
    ptr->OnAttach(*this);
    if (scene_)
    {
        scene_->RegisterComponentNode(ptr->TypeName(), id_);
        scene_->MarkSpatialDirty(id_);
        scene_->BumpRevision("component.add");
    }
}

SceneComponent* SceneNode::AddComponentByType(std::string_view typeName, std::string& error)
{
    if (SceneComponent* existing = GetComponentByType(typeName))
        return existing;
    auto comp = SceneComponentRegistry::Get().Create(typeName);
    if (!comp)
    {
        error = "Unknown component type '" + std::string(typeName) + "'.";
        return nullptr;
    }
    SceneComponent* ptr = comp.get();
    AttachComponentInternal(std::move(comp));
    return ptr;
}

SceneComponent* SceneNode::GetComponentByType(std::string_view typeName)
{
    for (const auto& comp : components_)
    {
        if (comp && comp->TypeName() == typeName)
            return comp.get();
    }
    return nullptr;
}

const SceneComponent* SceneNode::GetComponentByType(std::string_view typeName) const
{
    for (const auto& comp : components_)
    {
        if (comp && comp->TypeName() == typeName)
            return comp.get();
    }
    return nullptr;
}

bool SceneNode::RemoveComponentByType(std::string_view typeName)
{
    const auto it = std::find_if(components_.begin(), components_.end(),
        [typeName](const std::unique_ptr<SceneComponent>& comp) {
            return comp && comp->TypeName() == typeName;
        });
    if (it == components_.end())
        return false;
    auto removed = std::move(*it);
    components_.erase(it);
    if (removed)
    {
        if (scene_)
            scene_->UnregisterComponentNode(removed->TypeName(), id_);
        removed->OnDetach();
    }
    if (scene_)
    {
        scene_->MarkSpatialDirty(id_);
        scene_->BumpRevision("component.remove");
    }
    return true;
}

bool SceneNode::HasComponentByType(std::string_view typeName) const
{
    return GetComponentByType(typeName) != nullptr;
}

void SceneNode::AddChildRaw(SceneNode* child)
{
    if (child && std::find(children_.begin(), children_.end(), child) == children_.end())
        children_.push_back(child);
}

void SceneNode::RemoveChildRaw(SceneNode* child)
{
    const auto it = std::find(children_.begin(), children_.end(), child);
    if (it != children_.end())
        children_.erase(it);
}

nlohmann::json SceneNode::SerializeNode(AgentDetailLevel detail, bool includeChildren, int maxDepth,
                                        bool sourceOnly) const
{
    using nlohmann::json;

    json nodeJson{
        {"id", id_},
        {"name", name_},
        {"path", Path()},
        {"parent_id", parent_ ? json(parent_->Id()) : json(nullptr)},
        {"active", active_},
        {"locked", IsLocked()},
    };

    if (!tags_.empty() || detail == AgentDetailLevel::Full)
        nodeJson["tags"] = tags_;

    if (detail == AgentDetailLevel::Full)
    {
        nodeJson["flags"] = static_cast<std::uint32_t>(flags_);
        nodeJson["transform"] = SerializeJson(&localTransform_, Transform::StaticTypeDesc(),
            SerializeOptions{AgentDetailLevel::Full, false, true, false});
        const Vector3f wp = WorldPosition();
        nodeJson["world_position"] = json::array({wp.x, wp.y, wp.z});
        const AABB wb = WorldBounds(false);
        if (wb.vMin.x <= wb.vMax.x && wb.vMin.y <= wb.vMax.y && wb.vMin.z <= wb.vMax.z)
        {
            nodeJson["world_bounds"] = json{
                {"min", json::array({wb.vMin.x, wb.vMin.y, wb.vMin.z})},
                {"max", json::array({wb.vMax.x, wb.vMax.y, wb.vMax.z})},
            };
        }

        json comps = json::object();
        for (const auto& comp : components_)
        {
            if (comp)
                comps[std::string(comp->TypeName())] = sourceOnly
                    ? comp->SerializeSource() : comp->Serialize(AgentDetailLevel::Full);
        }
        nodeJson["components"] = std::move(comps);
    }
    else
    {
        json compNames = json::array();
        for (const auto& comp : components_)
        {
            if (comp)
                compNames.push_back(std::string(comp->TypeName()));
        }
        nodeJson["components"] = std::move(compNames);
    }

    if (includeChildren && (maxDepth < 0 || maxDepth > 0))
    {
        json kids = json::array();
        const int nextDepth = maxDepth < 0 ? -1 : (maxDepth - 1);
        for (const SceneNode* child : children_)
        {
            if (child && !(sourceOnly && child->IsPrefabDerived()))
                kids.push_back(child->SerializeNode(detail, true, nextDepth, sourceOnly));
        }
        nodeJson["children"] = std::move(kids);
    }
    else if (includeChildren && !children_.empty())
    {
        nodeJson["child_count"] = children_.size();
    }

    return nodeJson;
}

} // namespace Aurora
