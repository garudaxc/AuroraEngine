#pragma once

#include "Core/Reflection.h"
#include "Scene/Scene.h"

#include <functional>
#include <string>
#include <string_view>

namespace Aurora
{

class SceneAgentBridge;

// Generic reflection-driven ImGui property editor for any TypeDesc-backed object.
bool DrawTypeInspectorGui(void* obj, const TypeDesc& desc, const char* idPrefix = nullptr,
    const std::function<void(std::string_view)>& onChanged = {});

class SceneInspectorUi
{
public:
    void SelectNode(NodeId id) { selectedNodeId_ = id; }
    NodeId SelectedNodeId() const { return selectedNodeId_; }

    void DrawContents(Scene& scene, SceneAgentBridge* bridge = nullptr);
    void DrawWindow(const char* title, Scene& scene, SceneAgentBridge* bridge = nullptr, bool* open = nullptr);

private:
    void DrawNodeTree(Scene& scene, SceneNode& node, const std::string& filterLower);
    void DrawSelectedInspector(Scene& scene, SceneAgentBridge* bridge);

    NodeId selectedNodeId_ = InvalidNodeId;
    char searchBuf_[128]{};
    char renameBuf_[128]{};
    NodeId renameNodeId_ = InvalidNodeId;
    nlohmann::json pendingUndoSnapshot_;
    std::string pendingUndoReason_;
    std::string lastStatus_;
};

} // namespace Aurora
