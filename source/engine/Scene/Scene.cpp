#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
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
    nodes_.clear();
    root_.reset();
}

SceneNode& Scene::CreateNodeWithId(NodeId id, std::string name, SceneNode* parent, SceneNodeFlags flags)
{
    if (!parent)
        parent = root_.get();
    auto node = std::make_unique<SceneNode>(*this, id, std::move(name), flags);
    SceneNode* ptr = node.get();
    ptr->parent_ = parent;
    parent->AddChildRaw(ptr);
    nodes_.emplace(id, std::move(node));
    if (id >= nextNodeId_)
        nextNodeId_ = id + 1;
    ptr->MarkTransformDirty();
    return *ptr;
}

SceneNode& Scene::CreateNode(std::string name, SceneNode* parent, SceneNodeFlags flags)
{
    const NodeId id = nextNodeId_++;
    SceneNode& node = CreateNodeWithId(id, std::move(name), parent, flags);
    BumpRevision("scene.create_node");
    return node;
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
        if (it != nodes_.end())
            nodes_.erase(it);
    }
    BumpRevision("scene.delete_node");
    return true;
}

SceneNode* Scene::DuplicateSubtree(const SceneNode& source, SceneNode& destParent, const std::string* nameOverride)
{
    const std::string name = nameOverride ? *nameOverride : source.Name();
    SceneNode& copy = CreateNodeWithId(nextNodeId_++, name, &destParent, source.Flags() & (~SceneNodeFlags::Locked));
    copy.active_ = source.active_;
    copy.tags_ = source.tags_;
    copy.localTransform_ = source.localTransform_;
    copy.MarkTransformDirty();

    for (const auto& comp : source.components_)
    {
        if (!comp)
            continue;
        auto cloned = comp->Clone();
        if (cloned)
        {
            SceneComponent* ptr = cloned.get();
            copy.components_.push_back(std::move(cloned));
            ptr->OnAttach(copy);
        }
    }

    for (const SceneNode* child : source.children_)
    {
        if (child)
            DuplicateSubtree(*child, copy, nullptr);
    }
    return &copy;
}

SceneNode* Scene::DuplicateNode(NodeId id, SceneNode* newParent, std::string& error)
{
    const SceneNode* source = FindById(id);
    if (!source || id == root_->Id())
    {
        error = "Source node not found or is Root.";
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
        root_->children_.clear();
        nodes_.clear();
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
        const std::int64_t raw = idOrPath.get<std::int64_t>();
        if (raw <= 0)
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
    VisitPreOrder([&](const SceneNode& node) {
        if (primary || !node.IsActiveInHierarchy())
            return;
        const CameraComponent* cam = node.GetComponent<CameraComponent>();
        if (!cam || !cam->IsEnabled())
            return;
        if (cam->isPrimary_)
            primary = cam;
        else if (!fallback)
            fallback = cam;
    });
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
    AABB bounds;
    VisitPreOrder([&](const SceneNode& node) {
        if (activeOnly && !node.IsActiveInHierarchy())
            return;
        bounds.Merge(node.WorldBounds(false));
    });
    return bounds;
}

std::uint64_t Scene::BumpRevision(std::string_view reason)
{
    ++revision_;
    if (!suppressNotify_ && onChanged_)
        onChanged_(reason);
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
        onRestored_(*this);
}

json Scene::Serialize(AgentDetailLevel detail, int maxDepth) const
{
    return json{
        {"schema_version", 1},
        {"coordinate_system", "right_handed_z_up"},
        {"unit", "meter"},
        {"revision", revision_},
        {"next_node_id", nextNodeId_},
        {"root", root_->SerializeNode(detail, true, maxDepth)},
    };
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
        const NodeId id = entry.value("id", nextNodeId_);
        const std::string name = entry.value("name", std::string("Node"));
        const auto flags = static_cast<SceneNodeFlags>(entry.value("flags", 0u));
        SceneNode& node = CreateNodeWithId(id, name, &parent, flags);
        node.active_ = entry.value("active", true);
        if (const auto it = entry.find("tags"); it != entry.end() && it->is_array())
        {
            node.tags_.clear();
            for (const auto& t : *it)
            {
                if (t.is_string())
                    node.tags_.push_back(t.get<std::string>());
            }
        }
        if (const auto it = entry.find("transform"); it != entry.end() && it->is_object())
        {
            if (!DeserializeJson(&node.localTransform_, Transform::StaticTypeDesc(), *it, error))
                return false;
            node.MarkTransformDirty();
        }
        if (const auto it = entry.find("components"); it != entry.end() && it->is_object())
        {
            for (auto cit = it->begin(); cit != it->end(); ++cit)
            {
                SceneComponent* comp = node.AddComponentByType(cit.key(), error);
                if (!comp)
                    return false;
                if (!comp->Deserialize(cit.value(), error))
                    return false;
            }
        }
        if (const auto it = entry.find("children"); it != entry.end())
        {
            if (!DeserializeChildren(node, *it, error))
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

    const bool prevSuppress = suppressNotify_;
    suppressNotify_ = true;

    const json prevBackup = Serialize(AgentDetailLevel::Full);
    const json& rootJson = doc["root"];

    root_->children_.clear();
    nodes_.clear();
    nextNodeId_ = 2;
    root_->active_ = rootJson.value("active", true);
    root_->name_ = rootJson.value("name", std::string("Root"));

    bool ok = true;
    if (const auto it = rootJson.find("children"); it != rootJson.end())
        ok = DeserializeChildren(*root_, *it, error);

    if (ok)
    {
        const NodeId savedNext = doc.value("next_node_id", nextNodeId_);
        nextNodeId_ = (std::max)(nextNodeId_, savedNext);
        suppressNotify_ = prevSuppress;
        NotifyRestored();
        BumpRevision("scene.deserialize");
        return true;
    }

    // Rollback on failure
    const std::string originalError = error;
    root_->children_.clear();
    nodes_.clear();
    nextNodeId_ = 2;
    std::string rollbackErr;
    if (const auto it = prevBackup["root"].find("children"); it != prevBackup["root"].end())
        DeserializeChildren(*root_, *it, rollbackErr);
    nextNodeId_ = (std::max)(nextNodeId_, prevBackup.value("next_node_id", nextNodeId_));
    suppressNotify_ = prevSuppress;
    NotifyRestored();
    error = originalError;
    return false;
}

bool Scene::SaveToFile(const std::string& utf8Path, std::string& error) const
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
        const std::string payload = Serialize(AgentDetailLevel::Full).dump(2) + "\n";
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        out.flush();
        if (!out)
        {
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
