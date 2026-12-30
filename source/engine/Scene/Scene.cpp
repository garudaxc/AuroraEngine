#include "Scene/Scene.h"
#include "Scene/InstanceComponent.h"
#include "Scene/Procedural/ProceduralBuild.h"
#include "Scene/Procedural/SceneGeneration.h"
#include "Motion/Motion.h"
#include "Scene/Procedural/ProceduralPrefab.h"
#include "Scene/SceneComponents.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace Aurora
{
namespace
{

using nlohmann::json;

bool WildcardMatch(std::string_view pattern, std::string_view text)
{
    if (pattern.empty())
        return true;
    // Simple glob supporting '*' and '?' (case-sensitive).
    std::size_t pi = 0, ti = 0;
    std::size_t starIdx = std::string_view::npos;
    std::size_t matchIdx = 0;
    while (ti < text.size())
    {
        if (pi < pattern.size() && (pattern[pi] == '?' || pattern[pi] == text[ti]))
        {
            ++pi;
            ++ti;
        }
        else if (pi < pattern.size() && pattern[pi] == '*')
        {
            starIdx = pi++;
            matchIdx = ti;
        }
        else if (starIdx != std::string_view::npos)
        {
            pi = starIdx + 1;
            ti = ++matchIdx;
        }
        else
        {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == '*')
        ++pi;
    return pi == pattern.size();
}

bool AabbIntersects(const AABB& a, const AABB& b)
{
    if (a.vMin.x > a.vMax.x || b.vMin.x > b.vMax.x)
        return false;
    return a.vMin.x <= b.vMax.x && a.vMax.x >= b.vMin.x &&
           a.vMin.y <= b.vMax.y && a.vMax.y >= b.vMin.y &&
           a.vMin.z <= b.vMax.z && a.vMax.z >= b.vMin.z;
}

bool MatchesFilter(const SceneNode& node, const SceneQueryFilter& filter)
{
    if (filter.activeOnly && !node.IsActiveInHierarchy())
        return false;
    if (!filter.namePattern.empty())
    {
        if (filter.namePattern.find('*') != std::string::npos ||
            filter.namePattern.find('?') != std::string::npos)
        {
            if (!WildcardMatch(filter.namePattern, node.Name()))
                return false;
        }
        else if (node.Name().find(filter.namePattern) == std::string::npos)
        {
            return false;
        }
    }
    if (!filter.pathPrefix.empty())
    {
        const std::string path = node.Path();
        if (path.rfind(filter.pathPrefix, 0) != 0)
            return false;
    }
    for (const auto& tag : filter.requiredTags)
    {
        if (!node.HasTag(tag))
            return false;
    }
    for (const auto& comp : filter.requiredComponents)
    {
        if (!node.HasComponentByType(comp))
            return false;
    }
    if (filter.boundsContainsPoint)
    {
        const AABB wb = node.WorldBounds(false);
        if (wb.vMin.x > wb.vMax.x || !wb.IsInside(*filter.boundsContainsPoint))
            return false;
    }
    if (filter.boundsIntersects)
    {
        if (!AabbIntersects(node.WorldBounds(false), *filter.boundsIntersects))
            return false;
    }
    return true;
}

} // namespace

Scene::Scene()
{
    // Ensure built-in types and components are registered.
    (void)SceneComponentRegistry::Get();
    root_ = std::make_unique<SceneNode>(*this, 1, "Root", SceneNodeFlags::Locked);
}

Scene::~Scene()
{
    DetachAndDestroyAllNodes();
    root_.reset();
}

void Scene::DetachAndDestroyAllNodes()
{
    // Detach components bottom-up while parent/child pointers are still valid,
    // then break links before releasing node storage in arbitrary hash order.
    std::vector<NodeId> postOrder;
    postOrder.reserve(nodes_.size());
    if (root_)
    {
        std::function<void(const SceneNode&)> collect = [&](const SceneNode& n) {
            for (const SceneNode* c : n.children_)
            {
                if (c)
                    collect(*c);
            }
            if (n.Id() != root_->Id())
                postOrder.push_back(n.Id());
        };
        collect(*root_);
    }
    for (NodeId id : postOrder)
    {
        const auto it = nodes_.find(id);
        if (it == nodes_.end() || !it->second)
            continue;
        SceneNode& node = *it->second;
        while (!node.components_.empty())
        {
            auto comp = std::move(node.components_.back());
            node.components_.pop_back();
            if (comp)
                comp->OnDetach();
        }
        if (node.parent_)
            node.parent_->RemoveChildRaw(&node);
        node.parent_ = nullptr;
        node.children_.clear();
    }
    for (auto& [_, ptr] : nodes_)
    {
        if (!ptr)
            continue;
        while (!ptr->components_.empty())
        {
            auto comp = std::move(ptr->components_.back());
            ptr->components_.pop_back();
            if (comp)
                comp->OnDetach();
        }
        ptr->parent_ = nullptr;
        ptr->children_.clear();
    }
    if (root_)
    {
        while (!root_->components_.empty())
        {
            auto comp = std::move(root_->components_.back());
            root_->components_.pop_back();
            if (comp)
                comp->OnDetach();
        }
        root_->children_.clear();
    }
    nodes_.clear();
    spatialIndex_.Clear();
    ClearComponentRegistries();
}

std::vector<NodeId>* Scene::FindComponentRegistryList(std::string_view typeName)
{
    if (typeName == "Camera") return &cameraNodes_;
    if (typeName == "Light") return &lightNodes_;
    if (typeName == "Environment") return &environmentNodes_;
    if (typeName == "Ocean") return &oceanNodes_;
    if (typeName == "PostProcess") return &postProcessNodes_;
    if (typeName == "Terrain") return &terrainNodes_;
    if (typeName == "ParticleSystem") return &particleNodes_;
    if (typeName == "ParticleEffect") return &particleEffectNodes_;
    if (typeName == "Motion") return &motionNodes_;
    if (typeName == "AudioSource") return &audioNodes_;
    return nullptr;
}

const std::vector<NodeId>* Scene::FindComponentRegistryList(std::string_view typeName) const
{
    return const_cast<Scene*>(this)->FindComponentRegistryList(typeName);
}

void Scene::ClearComponentRegistries()
{
    cameraNodes_.clear();
    lightNodes_.clear();
    environmentNodes_.clear();
    oceanNodes_.clear();
    postProcessNodes_.clear();
    terrainNodes_.clear();
    particleNodes_.clear();
    particleEffectNodes_.clear();
    motionNodes_.clear();
    audioNodes_.clear();
}

const std::vector<NodeId>* Scene::ComponentNodes(std::string_view typeName) const
{
    return FindComponentRegistryList(typeName);
}

void Scene::RegisterComponentNode(std::string_view typeName, NodeId id)
{
    if (auto* list = FindComponentRegistryList(typeName))
    {
        if (std::find(list->begin(), list->end(), id) == list->end())
            list->push_back(id);
    }
}

void Scene::UnregisterComponentNode(std::string_view typeName, NodeId id)
{
    if (auto* list = FindComponentRegistryList(typeName))
    {
        const auto it = std::find(list->begin(), list->end(), id);
        if (it != list->end())
            list->erase(it);
    }
}

SceneNode* Scene::CreateNodeWithId(NodeId id, std::string name, SceneNode* parent, SceneNodeFlags flags, std::string* error)
{
    if (id == InvalidNodeId || id == root_->Id() || id == (std::numeric_limits<NodeId>::max)())
    {
        if (error)
            *error = "Invalid reserved node id: " + std::to_string(id);
        return nullptr;
    }
    if (nodes_.find(id) != nodes_.end())
    {
        if (error)
            *error = "Duplicate node id: " + std::to_string(id);
        return nullptr;
    }
    if (!parent || parent->OwnerScene() != this)
        parent = root_.get();
    auto node = std::make_unique<SceneNode>(*this, id, std::move(name), flags);
    SceneNode* ptr = node.get();
    auto [it, inserted] = nodes_.emplace(id, std::move(node));
    if (!inserted)
    {
        if (error)
            *error = "Failed to insert node id: " + std::to_string(id);
        return nullptr;
    }
    ptr->parent_ = parent;
    parent->AddChildRaw(ptr);
    if (id >= nextNodeId_)
        nextNodeId_ = id + 1;
    ptr->MarkTransformDirty();
    return ptr;
}

SceneNode& Scene::CreateNode(std::string name, SceneNode* parent, SceneNodeFlags flags)
{
    while (nextNodeId_ <= root_->Id() || nodes_.find(nextNodeId_) != nodes_.end())
        ++nextNodeId_;
    const NodeId id = nextNodeId_++;
    SceneNode* node = CreateNodeWithId(id, std::move(name), parent, flags);
    BumpRevision("scene.create_node");
    return *node;
}

void Scene::CollectSubtreeIds(const SceneNode& node, std::vector<NodeId>& out) const
{
    for (const SceneNode* child : node.Children())
    {
        if (child)
            CollectSubtreeIds(*child, out);
    }
    out.push_back(node.Id());
}

bool Scene::DeleteNode(NodeId id, bool force, std::string& error)
{
    if (id == root_->Id())
    {
        error = "Cannot delete scene Root node.";
        return false;
    }
    SceneNode* target = FindById(id);
    if (!target)
    {
        error = "Node not found: " + std::to_string(id);
        return false;
    }

    if (!force && target->IsPrefabDerived())
    {
        error = "Delete the prefab root instead of a generated part.";
        return false;
    }
    std::vector<NodeId> toDelete;
    CollectSubtreeIds(*target, toDelete);
    if (!force)
    {
        for (NodeId subId : toDelete)
        {
            const SceneNode* sub = FindById(subId);
            if (sub && sub->IsLocked())
            {
                error = "Node '" + sub->Path() + "' is locked; pass force=true to delete.";
                return false;
            }
        }
    }

    if (target->Parent())
        target->Parent()->RemoveChildRaw(target);

    for (NodeId subId : toDelete)
    {
        const auto it = nodes_.find(subId);
        if (it == nodes_.end() || !it->second)
            continue;
        SceneNode& sub = *it->second;
        while (!sub.components_.empty())
        {
            auto comp = std::move(sub.components_.back());
            sub.components_.pop_back();
            if (comp)
            {
                UnregisterComponentNode(comp->TypeName(), subId);
                comp->OnDetach();
            }
        }
        spatialIndex_.MarkNodeRemoved(subId);
        if (sub.parent_)
            sub.parent_->RemoveChildRaw(&sub);
        sub.parent_ = nullptr;
        sub.children_.clear();
    }
    for (NodeId subId : toDelete)
    {
        const auto it = nodes_.find(subId);
        if (it != nodes_.end())
            nodes_.erase(it);
    }
    BumpRevision("scene.delete_node");
    return true;
}

SceneNode* Scene::DuplicateSubtree(const SceneNode& source, SceneNode& destParent, const std::string* nameOverride)
{
    const std::string name = nameOverride ? *nameOverride : source.Name();
    while (nextNodeId_ <= root_->Id() || nodes_.find(nextNodeId_) != nodes_.end())
        ++nextNodeId_;
    SceneNode* copy = CreateNodeWithId(nextNodeId_++, name, &destParent, source.Flags() & (~SceneNodeFlags::Locked));
    if (!copy)
        return nullptr;
    copy->prefabDerived_ = source.prefabDerived_;
    copy->active_ = source.active_;
    copy->tags_ = source.tags_;
    copy->localTransform_ = source.localTransform_;
    copy->MarkTransformDirty();

    for (const auto& comp : source.components_)
    {
        if (!comp)
            continue;
        auto cloned = comp->Clone();
        if (cloned)
        {
            SceneComponent* ptr = cloned.get();
            copy->components_.push_back(std::move(cloned));
            ptr->OnAttach(*copy);
            RegisterComponentNode(ptr->TypeName(), copy->Id());
        }
    }
    MarkSpatialDirty(copy->Id());

    for (const SceneNode* child : source.children_)
    {
        if (child && !child->IsPrefabDerived())
            DuplicateSubtree(*child, *copy, nullptr);
    }
    return copy;
}

SceneNode* Scene::DuplicateNode(NodeId id, SceneNode* newParent, std::string& error)
{
    const SceneNode* source = FindById(id);
    if (!source || id == root_->Id())
    {
        error = "Source node not found or is Root.";
        return nullptr;
    }
    if (source->IsPrefabDerived() || (newParent && newParent->IsPrefabDerived()))
    {
        error = "Duplicate the prefab root instead of a generated part.";
        return nullptr;
    }
    SceneNode* targetParent = newParent ? newParent : source->Parent();
    if (!targetParent)
        targetParent = root_.get();
    if (targetParent->OwnerScene() != this)
    {
        error = "Duplicate target parent belongs to another scene.";
        return nullptr;
    }
    // Attaching inside the source would add the copy to the subtree being traversed.
    if (source == targetParent || source->IsAncestorOf(*targetParent))
    {
        error = "Cannot duplicate a node under itself or one of its descendants.";
        return nullptr;
    }

    const std::string copyName = source->Name() + "_Copy";
    SceneNode* copy = DuplicateSubtree(*source, *targetParent, &copyName);
    if (!copy) {error="Failed to duplicate subtree"; return nullptr;}
    for (auto* instance:FindComponents<PrefabInstance>(false))
    {
        if (instance->Owner()!=copy && !copy->IsAncestorOf(*instance->Owner())) continue;
        if (instance->Rebuild(error)) continue;
        std::string cleanupError;
        DeleteNode(copy->Id(),true,cleanupError);
        return nullptr;
    }
    BumpRevision("scene.duplicate_node");
    return copy;
}

bool Scene::ReparentNode(NodeId id, NodeId newParentId, bool keepWorldTransform, std::string& error)
{
    if (id == root_->Id())
    {
        error = "Cannot reparent Root node.";
        return false;
    }
    SceneNode* node = FindById(id);
    if (!node)
    {
        error = "Node not found: " + std::to_string(id);
        return false;
    }
    SceneNode* newParent = FindById(newParentId);
    if (!newParent)
    {
        error = "New parent node not found: " + std::to_string(newParentId);
        return false;
    }
    if (node->IsPrefabDerived() || newParent->IsPrefabDerived())
    {
        error = "Cannot reparent generated prefab parts.";
        return false;
    }
    if (node == newParent || node->IsAncestorOf(*newParent))
    {
        error = "Cannot reparent node onto itself or one of its descendants.";
        return false;
    }
    if (node->Parent() == newParent)
        return true;

    const Transform worldBefore = node->WorldTransform();
    if (node->Parent())
        node->Parent()->RemoveChildRaw(node);
    node->parent_ = newParent;
    newParent->AddChildRaw(node);
    node->MarkTransformDirty();

    if (keepWorldTransform)
    {
        const bool prevSuppress = suppressNotify_;
        suppressNotify_ = true;
        node->SetWorldTransform(worldBefore);
        suppressNotify_ = prevSuppress;
    }
    BumpRevision("scene.reparent_node");
    return true;
}

void Scene::Clear(bool keepLocked)
{
    if (!keepLocked)
    {
        DetachAndDestroyAllNodes();
        if (root_)
        {
            root_->tags_.clear();
            root_->localTransform_ = Transform();
            root_->active_ = true;
            root_->name_ = "Root";
            root_->flags_ = SceneNodeFlags::Locked;
            root_->MarkTransformDirty();
        }
        proceduralAssets_.Clear();
        motions_.clear();
        nextNodeId_ = 2;
        BumpRevision("scene.clear");
        return;
    }

    std::vector<NodeId> toDelete;
    for (const auto& [id, node] : nodes_)
    {
        if (node && !node->IsLocked())
            toDelete.push_back(id);
    }
    for (NodeId id : toDelete)
    {
        std::string ignored;
        DeleteNode(id, false, ignored);
    }
}

SceneNode* Scene::FindById(NodeId id)
{
    if (id == root_->Id())
        return root_.get();
    const auto it = nodes_.find(id);
    return it == nodes_.end() ? nullptr : it->second.get();
}

const SceneNode* Scene::FindById(NodeId id) const
{
    if (id == root_->Id())
        return root_.get();
    const auto it = nodes_.find(id);
    return it == nodes_.end() ? nullptr : it->second.get();
}

SceneNode* Scene::FindByPath(std::string_view path)
{
    return const_cast<SceneNode*>(static_cast<const Scene*>(this)->FindByPath(path));
}

const SceneNode* Scene::FindByPath(std::string_view path) const
{
    if (path.empty() || path == "/" || path == "Root" || path == "/Root")
        return root_.get();

    // Trim leading/trailing '/'
    while (!path.empty() && path.front() == '/')
        path.remove_prefix(1);
    while (!path.empty() && path.back() == '/')
        path.remove_suffix(1);
    if (path.empty())
        return root_.get();

    const SceneNode* cursor = root_.get();
    while (!path.empty())
    {
        const std::size_t slash = path.find('/');
        const std::string_view segment = slash == std::string_view::npos ? path : path.substr(0, slash);
        path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
        if (segment.empty())
            continue;
        const SceneNode* next = nullptr;
        for (const SceneNode* child : cursor->Children())
        {
            if (child && child->Name() == segment)
            {
                next = child;
                break;
            }
        }
        if (!next)
            return nullptr;
        cursor = next;
    }
    return cursor;
}

SceneNode* Scene::FindFirstByName(std::string_view name)
{
    return const_cast<SceneNode*>(static_cast<const Scene*>(this)->FindFirstByName(name));
}

const SceneNode* Scene::FindFirstByName(std::string_view name) const
{
    const SceneNode* found = nullptr;
    VisitPreOrder([&](const SceneNode& node) {
        if (!found && node.Name() == name)
            found = &node;
    });
    return found;
}

SceneNode* Scene::ResolveNode(const json& idOrPath, std::string& error)
{
    return const_cast<SceneNode*>(static_cast<const Scene*>(this)->ResolveNode(idOrPath, error));
}

const SceneNode* Scene::ResolveNode(const json& idOrPath, std::string& error) const
{
    if (idOrPath.is_number_unsigned() || idOrPath.is_number_integer())
    {
        std::uint64_t raw = 0;
        if (idOrPath.is_number_unsigned())
        {
            raw = idOrPath.get<std::uint64_t>();
        }
        else
        {
            const std::int64_t s = idOrPath.get<std::int64_t>();
            if (s <= 0)
            {
                error = "Invalid node id.";
                return nullptr;
            }
            raw = static_cast<std::uint64_t>(s);
        }
        if (raw == InvalidNodeId)
        {
            error = "Invalid node id.";
            return nullptr;
        }
        const SceneNode* node = FindById(static_cast<NodeId>(raw));
        if (!node)
            error = "Node id not found: " + std::to_string(raw);
        return node;
    }
    if (idOrPath.is_string())
    {
        const std::string& token = idOrPath.get_ref<const std::string&>();
        if (const SceneNode* byPath = FindByPath(token))
            return byPath;
        if (const SceneNode* byName = FindFirstByName(token))
            return byName;
        error = "Node not found: '" + token + "'.";
        return nullptr;
    }
    error = "Expected node id (uint) or path/name (string).";
    return nullptr;
}

std::vector<SceneNode*> Scene::QueryNodes(const SceneQueryFilter& filter)
{
    std::vector<SceneNode*> out;
    VisitPreOrder([&](SceneNode& node) {
        if (filter.limit > 0 && out.size() >= filter.limit)
            return;
        if (MatchesFilter(node, filter))
            out.push_back(&node);
    });
    return out;
}

std::vector<const SceneNode*> Scene::QueryNodes(const SceneQueryFilter& filter) const
{
    std::vector<const SceneNode*> out;
    VisitPreOrder([&](const SceneNode& node) {
        if (filter.limit > 0 && out.size() >= filter.limit)
            return;
        if (MatchesFilter(node, filter))
            out.push_back(&node);
    });
    return out;
}

CameraComponent* Scene::FindPrimaryCamera()
{
    return const_cast<CameraComponent*>(static_cast<const Scene*>(this)->FindPrimaryCamera());
}

const CameraComponent* Scene::FindPrimaryCamera() const
{
    const CameraComponent* fallback = nullptr;
    const CameraComponent* primary = nullptr;
    for (NodeId id : cameraNodes_)
    {
        const SceneNode* node = FindById(id);
        if (!node || !node->IsActiveInHierarchy())
            continue;
        const CameraComponent* cam = node->GetComponent<CameraComponent>();
        if (!cam || !cam->IsEnabled())
            continue;
        if (cam->isPrimary_)
        {
            primary = cam;
            break;
        }
        if (!fallback)
            fallback = cam;
    }
    return primary ? primary : fallback;
}

void Scene::VisitPreOrder(const std::function<void(SceneNode&)>& fn)
{
    if (!fn || !root_)
        return;
    std::function<void(SceneNode&)> walk = [&](SceneNode& n) {
        fn(n);
        for (SceneNode* c : n.children_)
        {
            if (c)
                walk(*c);
        }
    };
    walk(*root_);
}

void Scene::VisitPreOrder(const std::function<void(const SceneNode&)>& fn) const
{
    if (!fn || !root_)
        return;
    std::function<void(const SceneNode&)> walk = [&](const SceneNode& n) {
        fn(n);
        for (const SceneNode* c : n.children_)
        {
            if (c)
                walk(*c);
        }
    };
    walk(*root_);
}

AABB Scene::ComputeSceneBounds(bool activeOnly) const
{
    if (activeOnly)
    {
        spatialIndex_.FlushDirty(*this);
        AABB bounds = spatialIndex_.GlobalBounds(SPATIAL_MODEL | SPATIAL_INSTANCED | SPATIAL_TERRAIN);
        for (NodeId pendingId : spatialIndex_.PendingBoundsNodes())
        {
            if (const SceneNode* node = FindById(pendingId))
            {
                if (node->IsActiveInHierarchy())
                    bounds.Merge(node->WorldBounds(false));
            }
        }
        return bounds;
    }
    AABB bounds;
    VisitPreOrder([&](const SceneNode& node) {
        bounds.Merge(node.WorldBounds(false));
    });
    return bounds;
}

std::uint64_t Scene::BumpRevision(std::string_view reason)
{
    ++revision_;
    if (!suppressNotify_ && onChanged_)
    {
        const auto cb = onChanged_;
        cb(reason);
    }
    return revision_;
}

void Scene::SetOnChangedCallback(std::function<void(std::string_view)> callback)
{
    onChanged_ = std::move(callback);
}

void Scene::SetOnRestoredCallback(std::function<void(Scene&)> callback)
{
    onRestored_ = std::move(callback);
}

void Scene::NotifyRestored()
{
    if (onRestored_)
    {
        const auto cb = onRestored_;
        cb(*this);
    }
}

json Scene::Serialize(AgentDetailLevel detail, int maxDepth) const
{
    json out{
        {"schema_version", 1},
        {"coordinate_system", "right_handed_z_up"},
        {"unit", "meter"},
        {"revision", revision_},
        {"next_node_id", nextNodeId_},
        {"root", root_->SerializeNode(detail, true, maxDepth, true)},
    };
    if (!motions_.empty()) out["motions"] = motions_;
    if (!proceduralAssets_.Empty())
        out["procedural_assets"] = proceduralAssets_.Serialize();
    return out;
}

bool Scene::DeserializeNodeBody(SceneNode& node, const json& entry, std::string& error)
{
    if (const auto it = entry.find("active"); it != entry.end())
    {
        if (!it->is_boolean())
        {
            error = "Node field 'active' must be a boolean.";
            return false;
        }
        node.active_ = it->get<bool>();
    }
    else
    {
        node.active_ = true;
    }

    node.tags_.clear();
    if (const auto it = entry.find("tags"); it != entry.end())
    {
        if (!it->is_array())
        {
            error = "Node field 'tags' must be an array of strings.";
            return false;
        }
        for (const auto& t : *it)
        {
            if (!t.is_string())
            {
                error = "Node field 'tags' must contain only strings.";
                return false;
            }
            node.tags_.push_back(t.get<std::string>());
        }
    }

    if (const auto it = entry.find("transform"); it != entry.end())
    {
        if (!it->is_object())
        {
            error = "Node field 'transform' must be an object.";
            return false;
        }
        if (!DeserializeJson(&node.localTransform_, Transform::StaticTypeDesc(), *it, error))
            return false;
        node.MarkTransformDirty();
    }

    while (!node.components_.empty())
    {
        auto comp = std::move(node.components_.back());
        node.components_.pop_back();
        if (comp)
        {
            UnregisterComponentNode(comp->TypeName(), node.Id());
            comp->OnDetach();
        }
    }
    if (const auto it = entry.find("components"); it != entry.end())
    {
        if (!it->is_object())
        {
            error = "Node field 'components' must be an object.";
            return false;
        }
        for (auto cit = it->begin(); cit != it->end(); ++cit)
        {
            SceneComponent* comp = node.AddComponentByType(cit.key(), error);
            if (!comp)
                return false;
            if (!comp->Deserialize(cit.value(), error))
                return false;
        }
    }
    MarkSpatialDirty(node.Id());
    return true;
}

bool Scene::DeserializeChildren(SceneNode& parent, const json& childrenJson, std::string& error)
{
    if (!childrenJson.is_array())
    {
        error = "Expected 'children' array.";
        return false;
    }

    for (const auto& entry : childrenJson)
    {
        if (!entry.is_object())
        {
            error = "Expected node object in 'children'.";
            return false;
        }
        NodeId id = nextNodeId_;
        if (const auto it = entry.find("id"); it != entry.end())
        {
            if (!ReflectionDetail::ParseUInt64(*it, id, std::nullopt, std::nullopt, error))
            {
                error = "Invalid node 'id': " + error;
                return false;
            }
        }
        std::string name = "Node";
        if (const auto it = entry.find("name"); it != entry.end())
        {
            if (!it->is_string())
            {
                error = "Node field 'name' must be a string.";
                return false;
            }
            name = it->get<std::string>();
        }
        SceneNodeFlags flags = SceneNodeFlags::None;
        if (const auto it = entry.find("flags"); it != entry.end())
        {
            std::uint64_t rawFlags = 0;
            if (!ReflectionDetail::ParseUInt64(*it, rawFlags, 0.0, static_cast<double>((std::numeric_limits<std::uint32_t>::max)()), error))
            {
                error = "Invalid node 'flags': " + error;
                return false;
            }
            flags = static_cast<SceneNodeFlags>(static_cast<std::uint32_t>(rawFlags));
        }
        SceneNode* node = CreateNodeWithId(id, std::move(name), &parent, flags, &error);
        if (!node)
            return false;
        if (!DeserializeNodeBody(*node, entry, error))
            return false;
        if (const auto it = entry.find("children"); it != entry.end())
        {
            if (!DeserializeChildren(*node, *it, error))
                return false;
        }
    }
    return true;
}

bool Scene::Deserialize(const json& doc, std::string& error)
{
    if (!doc.is_object() || !doc.contains("root") || !doc["root"].is_object())
    {
        error = "Expected scene JSON object with 'root'.";
        return false;
    }

    // Never tear down the live graph until components, assets and prefab links
    // have all been validated. The old scene need not itself be reloadable.
    Scene loaded;
    loaded.proceduralAssets_.revision_ = proceduralAssets_.Revision() + 1;
    try
    {
        if (!loaded.LoadDocument(doc, error))
            return false;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return false;
    }

    AdoptContents(std::move(loaded));
    NotifyRestored();
    BumpRevision("scene.deserialize");
    return true;
}

bool Scene::LoadDocument(const json& doc, std::string& error, ProceduralBuild* build)
{
    const auto& srcRoot = doc.at("root");
    if (const auto it = srcRoot.find("name"); it != srcRoot.end())
    {
        if (!it->is_string())
        {
            error = "Root field 'name' must be a string.";
            return false;
        }
        root_->name_ = it->get<std::string>();
    }
    if (!DeserializeNodeBody(*root_, srcRoot, error))
        return false;
    if (const auto it = srcRoot.find("children"); it != srcRoot.end())
    {
        if (!DeserializeChildren(*root_, *it, error))
            return false;
    }
    if (const auto it = doc.find("procedural_assets"); it != doc.end())
    {
        if (!proceduralAssets_.Deserialize(*it, error))
            return false;
    }
    motions_ = doc.value("motions", json::object());
    if (const auto it = doc.find("next_node_id"); it != doc.end())
    {
        std::uint64_t savedNext = nextNodeId_;
        if (!ReflectionDetail::ParseUInt64(*it, savedNext, 2.0, std::nullopt, error))
        {
            error = "Invalid 'next_node_id': " + error;
            return false;
        }
        nextNodeId_ = (std::max)(nextNodeId_, savedNext);
    }
    if (build && !build->Prepare(*this, error)) return false;
    if (!RestoreSurfaceDistributions(*this, error, build)) return false;
    if (build) build->PrepareInstances(*this, false);
    for (auto* prefab : FindComponents<PrefabInstance>(false))
        if ((build && build->Cancelled()) || !prefab->Rebuild(error, build))
            return false;
    if (build) build->PrepareInstances(*this, true);
    if (!Motion::ValidateScene(*this, error)) return false;
    for (const auto* effect : FindComponents<ParticleEffectComponent>(false))
        if (!proceduralAssets_.CheckEffect(effect->effect_, effect->solo_, effect->mute_, error))
        {
            error = effect->Owner()->Path() + ": " + error;
            return false;
        }
    for (auto* model : FindComponents<ModelComponent>(false))
        if (!model->prefabGeometry_ && !CheckModelInputs(*model, proceduralAssets_, error))
            return false;
    return true;
}

void Scene::AdoptContents(Scene&& loaded)
{
    // Host callbacks and the live revision belong to this Scene, not the document.
    DetachAndDestroyAllNodes();
    root_ = std::move(loaded.root_);
    nodes_ = std::move(loaded.nodes_);
    spatialIndex_ = std::move(loaded.spatialIndex_);
    cameraNodes_ = std::move(loaded.cameraNodes_);
    lightNodes_ = std::move(loaded.lightNodes_);
    environmentNodes_ = std::move(loaded.environmentNodes_);
    oceanNodes_ = std::move(loaded.oceanNodes_);
    postProcessNodes_ = std::move(loaded.postProcessNodes_);
    terrainNodes_ = std::move(loaded.terrainNodes_);
    particleNodes_ = std::move(loaded.particleNodes_);
    particleEffectNodes_ = std::move(loaded.particleEffectNodes_);
    motionNodes_ = std::move(loaded.motionNodes_);
    audioNodes_ = std::move(loaded.audioNodes_);
    proceduralAssets_ = std::move(loaded.proceduralAssets_);
    motions_ = std::move(loaded.motions_);
    nextNodeId_ = loaded.nextNodeId_;

    root_->scene_ = this;
    for (auto& [_, node] : nodes_)
        node->scene_ = this;
}

bool Scene::SaveToFile(const std::string& utf8Path, std::string& error) const
{
    return SaveSceneDocument(utf8Path, Serialize(AgentDetailLevel::Full), error);
}

bool SaveSceneDocument(const std::string& utf8Path, const json& document, std::string& error)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path path = fs::u8path(utf8Path);
    if (path.has_parent_path())
        fs::create_directories(path.parent_path(), ec);
    const fs::path tmpPath = fs::u8path(utf8Path + ".tmp");
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            error = "Failed to open file for writing: " + utf8Path;
            return false;
        }
        const std::string payload =
            document.dump(document.contains("scene_recipe") ? -1 : 2, ' ', false, json::error_handler_t::replace) + "\n";
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        out.flush();
        if (!out)
        {
            out.close();
            fs::remove(tmpPath, ec);
            error = "Failed to write scene file: " + utf8Path;
            return false;
        }
    }
    fs::rename(tmpPath, path, ec);
    if (ec)
    {
        fs::remove(path, ec);
        ec.clear();
        fs::rename(tmpPath, path, ec);
        if (ec)
        {
            fs::remove(tmpPath, ec);
            error = "Failed to commit scene file: " + ec.message();
            return false;
        }
    }
    return true;
}

bool Scene::LoadFromFile(const std::string& utf8Path, std::string& error)
{
    namespace fs = std::filesystem;
    const fs::path path = fs::u8path(utf8Path);
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        error = "Failed to open scene file: " + utf8Path;
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    json doc;
    try
    {
        doc = json::parse(ss.str());
    }
    catch (const std::exception& e)
    {
        error = std::string("Invalid JSON in scene file: ") + e.what();
        return false;
    }
    return Deserialize(doc, error);
}

} // namespace Aurora
