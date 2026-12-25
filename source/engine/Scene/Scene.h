#pragma once

#include "Scene/ProceduralAssetLibrary.h"
#include "Scene/SceneNode.h"
#include "Scene/SceneTypes.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Aurora
{

class CameraComponent;

class Scene
{
public:
    Scene();
    ~Scene();

    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    SceneNode& Root() { return *root_; }
    const SceneNode& Root() const { return *root_; }

    SceneNode& CreateNode(std::string name, SceneNode* parent = nullptr,
        SceneNodeFlags flags = SceneNodeFlags::None);
    bool DeleteNode(NodeId id, bool force, std::string& error);
    SceneNode* DuplicateNode(NodeId id, SceneNode* newParent, std::string& error);
    bool ReparentNode(NodeId id, NodeId newParentId, bool keepWorldTransform, std::string& error);
    void Clear(bool keepLocked = false);

    // Lookups
    SceneNode* FindById(NodeId id);
    const SceneNode* FindById(NodeId id) const;
    SceneNode* FindByPath(std::string_view path);
    const SceneNode* FindByPath(std::string_view path) const;
    SceneNode* FindFirstByName(std::string_view name);
    const SceneNode* FindFirstByName(std::string_view name) const;
    SceneNode* ResolveNode(const nlohmann::json& idOrPath, std::string& error);
    const SceneNode* ResolveNode(const nlohmann::json& idOrPath, std::string& error) const;

    std::vector<SceneNode*> QueryNodes(const SceneQueryFilter& filter);
    std::vector<const SceneNode*> QueryNodes(const SceneQueryFilter& filter) const;

    std::size_t NodeCount() const { return nodes_.size() + 1; } // +1 for root

    CameraComponent* FindPrimaryCamera();
    const CameraComponent* FindPrimaryCamera() const;

    template <typename T>
    T* FindFirstComponent(bool activeOnly = true)
    {
        T* found = nullptr;
        VisitPreOrder([&](SceneNode& node) {
            if (found)
                return;
            if (activeOnly && !node.IsActiveInHierarchy())
                return;
            if (T* comp = node.GetComponent<T>())
            {
                if (!activeOnly || comp->IsEnabled())
                    found = comp;
            }
        });
        return found;
    }

    template <typename T>
    const T* FindFirstComponent(bool activeOnly = true) const
    {
        const T* found = nullptr;
        VisitPreOrder([&](const SceneNode& node) {
            if (found)
                return;
            if (activeOnly && !node.IsActiveInHierarchy())
                return;
            if (const T* comp = node.GetComponent<T>())
            {
                if (!activeOnly || comp->IsEnabled())
                    found = comp;
            }
        });
        return found;
    }

    template <typename T>
    std::vector<T*> FindComponents(bool activeOnly = true)
    {
        std::vector<T*> out;
        VisitPreOrder([&](SceneNode& node) {
            if (activeOnly && !node.IsActiveInHierarchy())
                return;
            if (T* comp = node.GetComponent<T>())
            {
                if (!activeOnly || comp->IsEnabled())
                    out.push_back(comp);
            }
        });
        return out;
    }

    template <typename T>
    std::vector<const T*> FindComponents(bool activeOnly = true) const
    {
        std::vector<const T*> out;
        VisitPreOrder([&](const SceneNode& node) {
            if (activeOnly && !node.IsActiveInHierarchy())
                return;
            if (const T* comp = node.GetComponent<T>())
            {
                if (!activeOnly || comp->IsEnabled())
                    out.push_back(comp);
            }
        });
        return out;
    }

    void VisitPreOrder(const std::function<void(SceneNode&)>& fn);
    void VisitPreOrder(const std::function<void(const SceneNode&)>& fn) const;

    AABB ComputeSceneBounds(bool activeOnly = true) const;

    ProceduralAssetLibrary& ProceduralAssets() { return proceduralAssets_; }
    const ProceduralAssetLibrary& ProceduralAssets() const { return proceduralAssets_; }

    // Revision & change hooks
    std::uint64_t Revision() const { return revision_; }
    std::uint64_t BumpRevision(std::string_view reason = {});
    void SetOnChangedCallback(std::function<void(std::string_view reason)> callback);
    void SetOnRestoredCallback(std::function<void(Scene&)> callback);

    // Full scene serialization
    nlohmann::json Serialize(AgentDetailLevel detail = AgentDetailLevel::Full, int maxDepth = -1) const;
    bool Deserialize(const nlohmann::json& doc, std::string& error);

    bool SaveToFile(const std::string& utf8Path, std::string& error) const;
    bool LoadFromFile(const std::string& utf8Path, std::string& error);

private:
    SceneNode* CreateNodeWithId(NodeId id, std::string name, SceneNode* parent, SceneNodeFlags flags, std::string* error = nullptr);
    void DetachAndDestroyAllNodes();
    bool DeserializeNodeBody(SceneNode& node, const nlohmann::json& entry, std::string& error);
    void CollectSubtreeIds(const SceneNode& node, std::vector<NodeId>& out) const;
    SceneNode* DuplicateSubtree(const SceneNode& source, SceneNode& destParent, const std::string* nameOverride);
    bool DeserializeChildren(SceneNode& parent, const nlohmann::json& childrenJson, std::string& error);
    void NotifyRestored();

    std::unique_ptr<SceneNode> root_;
    std::unordered_map<NodeId, std::unique_ptr<SceneNode>> nodes_;
    ProceduralAssetLibrary proceduralAssets_;
    NodeId nextNodeId_ = 2;
    std::uint64_t revision_ = 1;
    bool suppressNotify_ = false;
    std::function<void(std::string_view)> onChanged_;
    std::function<void(Scene&)> onRestored_;
};

} // namespace Aurora
