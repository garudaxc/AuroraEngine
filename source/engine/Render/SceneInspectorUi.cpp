#include "Render/SceneInspectorUi.h"
#include "Scene/SceneAgentBridge.h"
#include "Scene/SceneComponents.h"
#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace Aurora
{
namespace
{

std::string ToLower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool NodeOrDescendantMatches(const SceneNode& node, const std::string& filterLower)
{
    if (filterLower.empty())
        return true;
    if (ToLower(node.Name()).find(filterLower) != std::string::npos)
        return true;
    for (const SceneNode* child : node.Children())
    {
        if (child && NodeOrDescendantMatches(*child, filterLower))
            return true;
    }
    return false;
}

std::string FormatFieldLabel(const FieldDesc& field)
{
    std::string label = field.name;
    if (!field.unit.empty())
        label += " (" + field.unit + ")";
    return label;
}

bool DrawFieldGui(void* obj, const FieldDesc& field, const std::string& idSuffix,
    const std::function<void(std::string_view)>& onChanged)
{
    if (field.IsHidden())
        return false;

    const std::string label = FormatFieldLabel(field) + idSuffix;
    bool changed = false;

    if (field.type == FieldType::Struct && field.nestedType)
    {
        void* nested = field.getMutablePtr ? field.getMutablePtr(obj) : nullptr;
        if (!nested)
            return false;
        const std::string header = field.name + idSuffix;
        if (ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
        {
            const bool nestedChanged = DrawTypeInspectorGui(nested, *field.nestedType, header.c_str(), onChanged);
            if (nestedChanged)
            {
                changed = true;
                if (field.onChanged)
                    field.onChanged(obj);
            }
            ImGui::TreePop();
        }
        return changed;
    }

    if (field.IsReadOnly())
    {
        if (field.getJson)
        {
            const nlohmann::json val = field.getJson(obj, AgentDetailLevel::Full);
            ImGui::TextDisabled("%s: %s", field.name.c_str(), val.dump().c_str());
        }
        return false;
    }

    void* ptr = field.getMutablePtr ? field.getMutablePtr(obj) : nullptr;

    switch (field.type)
    {
    case FieldType::Bool:
        if (ptr)
            changed = ImGui::Checkbox(label.c_str(), static_cast<bool*>(ptr));
        break;
    case FieldType::Int32:
        if (ptr)
        {
            int* v = static_cast<int*>(ptr);
            if (field.minValue && field.maxValue)
                changed = ImGui::SliderInt(label.c_str(), v, static_cast<int>(*field.minValue), static_cast<int>(*field.maxValue));
            else
                changed = ImGui::DragInt(label.c_str(), v);
        }
        break;
    case FieldType::UInt32:
        if (ptr)
        {
            unsigned* u = static_cast<unsigned*>(ptr);
            const unsigned minVal = field.minValue ? static_cast<unsigned>((std::max)(0.0, *field.minValue)) : 0u;
            const unsigned maxVal = field.maxValue
                ? static_cast<unsigned>(std::clamp(*field.maxValue, 0.0, static_cast<double>((std::numeric_limits<unsigned>::max)())))
                : (std::numeric_limits<unsigned>::max)();
            if (field.minValue && field.maxValue)
                changed = ImGui::SliderScalar(label.c_str(), ImGuiDataType_U32, u, &minVal, &maxVal, "%u");
            else
                changed = ImGui::DragScalar(label.c_str(), ImGuiDataType_U32, u, 1.0f, &minVal, &maxVal, "%u");
            if (changed)
                *u = std::clamp(*u, minVal, maxVal);
        }
        break;
    case FieldType::Float:
        if (ptr)
        {
            float* v = static_cast<float*>(ptr);
            if (field.minValue && field.maxValue)
                changed = ImGui::SliderFloat(label.c_str(), v, static_cast<float>(*field.minValue),
                    static_cast<float>(*field.maxValue), "%.3f");
            else
            {
                const float lo = field.minValue ? static_cast<float>(*field.minValue) : 0.0f;
                const float hi = field.maxValue ? static_cast<float>(*field.maxValue) : 0.0f;
                changed = ImGui::DragFloat(label.c_str(), v, 0.05f, lo, hi, "%.3f");
            }
            if (changed)
            {
                if (field.minValue && *v < static_cast<float>(*field.minValue))
                    *v = static_cast<float>(*field.minValue);
                if (field.maxValue && *v > static_cast<float>(*field.maxValue))
                    *v = static_cast<float>(*field.maxValue);
            }
        }
        else if (field.getJson && field.setJson)
        {
            const nlohmann::json cur = field.getJson(obj, AgentDetailLevel::Full);
            if (cur.is_number())
            {
                float v = cur.get<float>();
                const bool edited = (field.minValue && field.maxValue)
                    ? ImGui::SliderFloat(label.c_str(), &v, static_cast<float>(*field.minValue),
                        static_cast<float>(*field.maxValue), "%.3f")
                    : ImGui::DragFloat(label.c_str(), &v, 0.05f);
                if (edited)
                {
                    if (field.minValue && v < static_cast<float>(*field.minValue))
                        v = static_cast<float>(*field.minValue);
                    if (field.maxValue && v > static_cast<float>(*field.maxValue))
                        v = static_cast<float>(*field.maxValue);
                    std::string err;
                    changed = field.setJson(obj, field, nlohmann::json(v), err);
                }
            }
        }
        break;
    case FieldType::Double:
        if (ptr)
        {
            double* dv = static_cast<double*>(ptr);
            float tmp = static_cast<float>(*dv);
            const bool edited = (field.minValue && field.maxValue)
                ? ImGui::SliderFloat(label.c_str(), &tmp, static_cast<float>(*field.minValue),
                    static_cast<float>(*field.maxValue), "%.3f")
                : ImGui::DragFloat(label.c_str(), &tmp, 0.05f);
            if (edited)
            {
                if (field.minValue && tmp < static_cast<float>(*field.minValue))
                    tmp = static_cast<float>(*field.minValue);
                if (field.maxValue && tmp > static_cast<float>(*field.maxValue))
                    tmp = static_cast<float>(*field.maxValue);
                *dv = static_cast<double>(tmp);
                changed = true;
            }
        }
        break;
    case FieldType::Vec2:
        if (ptr)
        {
            auto* vec = static_cast<Vector2f*>(ptr);
            changed = ImGui::DragFloat2(label.c_str(), vec->Ptr(), 0.02f);
            if (changed)
            {
                if (field.minValue) { const float lo = static_cast<float>(*field.minValue); vec->x = (std::max)(vec->x, lo); vec->y = (std::max)(vec->y, lo); }
                if (field.maxValue) { const float hi = static_cast<float>(*field.maxValue); vec->x = (std::min)(vec->x, hi); vec->y = (std::min)(vec->y, hi); }
            }
        }
        break;
    case FieldType::Vec3:
        if (ptr)
        {
            auto* vec = static_cast<Vector3f*>(ptr);
            changed = ImGui::DragFloat3(label.c_str(), vec->Ptr(), 0.05f);
            if (changed)
            {
                if (field.minValue) { const float lo = static_cast<float>(*field.minValue); vec->x = (std::max)(vec->x, lo); vec->y = (std::max)(vec->y, lo); vec->z = (std::max)(vec->z, lo); }
                if (field.maxValue) { const float hi = static_cast<float>(*field.maxValue); vec->x = (std::min)(vec->x, hi); vec->y = (std::min)(vec->y, hi); vec->z = (std::min)(vec->z, hi); }
            }
        }
        else if (field.getJson && field.setJson)
        {
            const nlohmann::json cur = field.getJson(obj, AgentDetailLevel::Full);
            if (cur.is_array() && cur.size() == 3)
            {
                float buf[3]{cur[0].get<float>(), cur[1].get<float>(), cur[2].get<float>()};
                if (ImGui::DragFloat3(label.c_str(), buf, 0.05f))
                {
                    std::string err;
                    changed = field.setJson(obj, field, nlohmann::json::array({buf[0], buf[1], buf[2]}), err);
                }
            }
        }
        break;
    case FieldType::Vec4:
        if (ptr)
            changed = ImGui::DragFloat4(label.c_str(), static_cast<Vector4f*>(ptr)->Ptr(), 0.02f);
        break;
    case FieldType::Color3:
        if (ptr)
            changed = ImGui::ColorEdit3(label.c_str(), static_cast<Vector3f*>(ptr)->Ptr(), ImGuiColorEditFlags_Float);
        break;
    case FieldType::Color4:
        if (ptr)
            changed = ImGui::ColorEdit4(label.c_str(), static_cast<Vector4f*>(ptr)->Ptr(), ImGuiColorEditFlags_Float);
        break;
    case FieldType::Quat:
        if (field.getJson)
        {
            const nlohmann::json cur = field.getJson(obj, AgentDetailLevel::Full);
            ImGui::TextDisabled("%s: %s", field.name.c_str(), cur.dump().c_str());
        }
        break;
    case FieldType::Enum:
        if (field.enumDesc && field.getJson && field.setJson)
        {
            const nlohmann::json cur = field.getJson(obj, AgentDetailLevel::Full);
            int curIdx = 0;
            std::vector<const char*> items;
            items.reserve(field.enumDesc->entries.size());
            for (std::size_t i = 0; i < field.enumDesc->entries.size(); ++i)
            {
                items.push_back(field.enumDesc->entries[i].name.c_str());
                if (cur.is_string() && cur.get_ref<const std::string&>() == field.enumDesc->entries[i].name)
                    curIdx = static_cast<int>(i);
            }
            if (!items.empty() && ImGui::Combo(label.c_str(), &curIdx, items.data(), static_cast<int>(items.size())))
            {
                std::string err;
                changed = field.setJson(obj, field, nlohmann::json(items[curIdx]), err);
            }
        }
        break;
    case FieldType::UInt64:
        if (ptr)
        {
            std::uint64_t* u = static_cast<std::uint64_t*>(ptr);
            changed = ImGui::DragScalar(label.c_str(), ImGuiDataType_U64, u, 1.0f);
        }
        break;
    case FieldType::Vec3List:
        if (ptr)
        {
            const auto* pts = static_cast<const std::vector<Vector3f>*>(ptr);
            ImGui::TextDisabled("%s: %zu points", field.name.c_str(), pts->size());
        }
        break;
    case FieldType::Json:
        if (field.getJson)
        {
            const nlohmann::json cur = field.getJson(obj, AgentDetailLevel::Full);
            if (cur.is_array())
                ImGui::TextDisabled("%s: [%zu items]", field.name.c_str(), cur.size());
            else
                ImGui::TextDisabled("%s: %s", field.name.c_str(), cur.type_name());
        }
        break;
    case FieldType::String:
    case FieldType::Path:
        if (ptr)
        {
            std::string* s = static_cast<std::string*>(ptr);
            char buf[512]{};
            const std::size_t n = (std::min)(s->size(), sizeof(buf) - 1);
            std::memcpy(buf, s->data(), n);
            if (ImGui::InputText(label.c_str(), buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue))
            {
                *s = buf;
                changed = true;
            }
        }
        break;
    default:
        break;
    }

    if (!field.help.empty() && ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", field.help.c_str());

    if (changed)
    {
        if (field.onChanged)
            field.onChanged(obj);
        if (onChanged)
            onChanged(field.name);
    }
    return changed;
}

} // namespace

bool DrawTypeInspectorGui(void* obj, const TypeDesc& desc, const char* idPrefix,
    const std::function<void(std::string_view)>& onChanged)
{
    if (!obj)
        return false;
    bool anyChanged = false;
    const std::string suffix = std::string("##") + (idPrefix ? idPrefix : desc.name.c_str());

    for (const auto& field : desc.fields)
        anyChanged |= DrawFieldGui(obj, field, suffix, onChanged);

    if (!desc.actions.empty())
    {
        ImGui::Spacing();
        for (const auto& action : desc.actions)
        {
            // Only auto-render parameterless actions as buttons; parameterized actions are invoked via Agent.
            if (action.permission == AgentPermission::ReadOnly)
                continue;
            const bool hasRequired = action.paramsSchema.is_object() &&
                action.paramsSchema.contains("required") &&
                action.paramsSchema["required"].is_array() &&
                !action.paramsSchema["required"].empty();
            if (hasRequired)
                continue;
            const std::string btn = action.name + suffix;
            if (ImGui::Button(btn.c_str()))
            {
                bool ok = false;
                std::string err;
                action.invoke(obj, nlohmann::json::object(), ok, err);
                anyChanged |= ok;
                if (ok && onChanged)
                    onChanged(action.name);
            }
            if (!action.summary.empty() && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", action.summary.c_str());
            ImGui::SameLine();
        }
        ImGui::NewLine();
    }
    return anyChanged;
}

void SceneInspectorUi::DrawNodeTree(Scene& scene, SceneNode& node, const std::string& filterLower)
{
    if (!NodeOrDescendantMatches(node, filterLower))
        return;

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (node.Children().empty())
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (node.Id() == selectedNodeId_)
        flags |= ImGuiTreeNodeFlags_Selected;
    if (node.Id() == scene.Root().Id())
        flags |= ImGuiTreeNodeFlags_DefaultOpen;

    std::string label = node.Name();
    if (!node.IsActive())
        label += " [off]";
    if (node.IsLocked())
        label += " *";

    const bool open = ImGui::TreeNodeEx(reinterpret_cast<void*>(static_cast<std::uintptr_t>(node.Id())),
        flags, "%s", label.c_str());
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
        selectedNodeId_ = node.Id();

    if (open && !(flags & ImGuiTreeNodeFlags_NoTreePushOnOpen))
    {
        for (SceneNode* child : node.Children())
        {
            if (child)
                DrawNodeTree(scene, *child, filterLower);
        }
        ImGui::TreePop();
    }
}

void SceneInspectorUi::DrawSelectedInspector(Scene& scene, SceneAgentBridge* bridge)
{
    SceneNode* node = scene.FindById(selectedNodeId_);
    if (!node)
    {
        ImGui::TextDisabled("Select a node in the hierarchy.");
        return;
    }

    const std::string nodePushId = "node_" + std::to_string(node->Id());
    ImGui::PushID(nodePushId.c_str());

    auto syncRenameBuf = [&]() {
        std::memset(renameBuf_, 0, sizeof(renameBuf_));
        const std::size_t n = (std::min)(node->Name().size(), sizeof(renameBuf_) - 1);
        std::memcpy(renameBuf_, node->Name().data(), n);
    };
    if (renameNodeId_ != node->Id())
    {
        renameNodeId_ = node->Id();
        syncRenameBuf();
    }

    ImGui::TextDisabled("id=%llu  path=%s", static_cast<unsigned long long>(node->Id()), node->Path().c_str());

    auto commitImmediate = [&](std::string_view reason, const auto& fn) {
        nlohmann::json before = bridge ? bridge->CaptureUndoState() : nlohmann::json();
        fn();
        if (bridge)
            bridge->CommitExternalEdit(std::move(before), reason);
    };

    bool active = node->IsActive();
    if (ImGui::Checkbox("##node_active", &active))
        commitImmediate("ui.node_active", [&]() { node->SetActive(active); });
    ImGui::SameLine();
    const bool renamed = ImGui::InputText("Name", renameBuf_, sizeof(renameBuf_), ImGuiInputTextFlags_EnterReturnsTrue);
    if (!ImGui::IsItemActive() && node->Name() != renameBuf_)
        syncRenameBuf();
    if (renamed && node->Name() != renameBuf_)
        commitImmediate("ui.node_rename", [&]() { node->SetName(renameBuf_); });

    if (!node->IsLocked() && node->Id() != scene.Root().Id())
    {
        if (ImGui::Button("Duplicate"))
        {
            nlohmann::json before = bridge ? bridge->CaptureUndoState() : nlohmann::json();
            std::string err;
            if (SceneNode* dup = scene.DuplicateNode(node->Id(), nullptr, err))
            {
                selectedNodeId_ = dup->Id();
                if (bridge)
                    bridge->CommitExternalEdit(std::move(before), "ui.duplicate_node");
            }
            else
                lastStatus_ = err;
        }
        ImGui::SameLine();
        if (ImGui::Button("Delete"))
        {
            nlohmann::json before = bridge ? bridge->CaptureUndoState() : nlohmann::json();
            std::string err;
            const NodeId id = node->Id();
            if (scene.DeleteNode(id, false, err))
            {
                selectedNodeId_ = scene.Root().Id();
                if (bridge)
                    bridge->CommitExternalEdit(std::move(before), "ui.delete_node");
                ImGui::PopID();
                return;
            }
            lastStatus_ = err;
        }
    }

    auto trackContinuousUndo = [&](bool edited, std::string_view reason) {
        if (!bridge)
            return;
        if (ImGui::IsItemActivated())
        {
            pendingUndoSnapshot_ = bridge->CaptureUndoState();
            pendingUndoReason_ = reason;
        }
        if (edited)
            bridge->NotifyExternalChange(reason);
        if (ImGui::IsItemDeactivatedAfterEdit() && !pendingUndoSnapshot_.is_null())
        {
            bridge->CommitExternalEdit(std::move(pendingUndoSnapshot_), pendingUndoReason_);
            pendingUndoSnapshot_ = nlohmann::json();
            pendingUndoReason_.clear();
        }
    };

    if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen))
    {
        Transform local = node->LocalTransform();
        Vector3f pos = local.GetTranslation();
        Vector3f euler = local.GetEulerDegrees();
        Vector3f scale = local.GetScale();
        const bool posChanged = ImGui::DragFloat3("Position", pos.Ptr(), 0.05f);
        trackContinuousUndo(posChanged, "ui.transform_position");
        const bool rotChanged = ImGui::DragFloat3("Rotation (deg)", euler.Ptr(), 0.5f);
        trackContinuousUndo(rotChanged, "ui.transform_rotation");
        const bool scaleChanged = ImGui::DragFloat3("Scale", scale.Ptr(), 0.02f, 0.001f, 1000.0f);
        trackContinuousUndo(scaleChanged, "ui.transform_scale");
        if (posChanged || rotChanged || scaleChanged)
        {
            if (posChanged)
                local.SetTranslation(pos);
            if (rotChanged)
                local.SetEulerDegrees(euler);
            if (scaleChanged)
                local.SetScale(scale);
            node->SetLocalTransform(local);
        }
    }

    std::string removeType;
    for (const auto& compPtr : node->Components())
    {
        if (!compPtr)
            continue;
        const TypeDesc& desc = compPtr->GetTypeDesc();
        const std::string header = desc.name + "##comp_" + std::to_string(node->Id());
        if (ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
        {
            nlohmann::json beforeComp = bridge ? bridge->CaptureUndoState() : nlohmann::json();
            const bool compChanged = DrawTypeInspectorGui(compPtr->ReflectedPtr(), desc, header.c_str(),
                [&scene, node](std::string_view reason) {
                    scene.MarkSpatialDirty(node->Id());
                    scene.BumpRevision(reason);
                });
            if (compChanged)
            {
                scene.MarkSpatialDirty(node->Id());
                if (bridge)
                    bridge->CommitExternalEdit(std::move(beforeComp), "ui.component_edit");
            }
            if (!node->IsLocked())
            {
                const std::string remBtn = "Remove " + desc.name + "##rem_" + std::to_string(node->Id());
                if (ImGui::SmallButton(remBtn.c_str()))
                    removeType = desc.name;
            }
        }
    }
    if (!removeType.empty())
        commitImmediate("ui.remove_component", [&]() { node->RemoveComponentByType(removeType); });

    // Add component dropdown
    if (ImGui::BeginCombo("##add_comp", "+ Add Component"))
    {
        for (const auto& typeName : SceneComponentRegistry::Get().TypeNames())
        {
            if (node->HasComponentByType(typeName))
                continue;
            if (ImGui::Selectable(typeName.c_str()))
            {
                nlohmann::json before = bridge ? bridge->CaptureUndoState() : nlohmann::json();
                std::string err;
                if (node->AddComponentByType(typeName, err))
                {
                    if (bridge)
                        bridge->CommitExternalEdit(std::move(before), "ui.add_component");
                }
                else
                    lastStatus_ = err;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
}

void SceneInspectorUi::DrawContents(Scene& scene, SceneAgentBridge* bridge)
{
    if (selectedNodeId_ == InvalidNodeId || !scene.FindById(selectedNodeId_))
        selectedNodeId_ = scene.Root().Id();

    // Quick create & undo/redo toolbar
    if (bridge)
    {
        if (ImGui::Button("Undo"))
        {
            std::string err;
            bridge->Undo(err);
        }
        ImGui::SameLine();
        if (ImGui::Button("Redo"))
        {
            std::string err;
            bridge->Redo(err);
        }
        ImGui::SameLine();
    }
    if (ImGui::Button("+Box"))
    {
        nlohmann::json before = bridge ? bridge->CaptureUndoState() : nlohmann::json();
        SceneNode& n = scene.CreateNode("Box");
        auto& m = n.AddComponent<ModelComponent>();
        m.source_ = ModelSource::Primitive;
        m.primitiveKind_ = PrimitiveKind::Box;
        m.baseColor_ = Vector4f(0.85f, 0.35f, 0.25f, 1.0f);
        m.overrideMaterial_ = true;
        selectedNodeId_ = n.Id();
        if (bridge)
            bridge->CommitExternalEdit(std::move(before), "ui.create_box");
    }
    ImGui::SameLine();
    if (ImGui::Button("+Sphere"))
    {
        nlohmann::json before = bridge ? bridge->CaptureUndoState() : nlohmann::json();
        SceneNode& n = scene.CreateNode("Sphere");
        auto& m = n.AddComponent<ModelComponent>();
        m.source_ = ModelSource::Primitive;
        m.primitiveKind_ = PrimitiveKind::Sphere;
        m.baseColor_ = Vector4f(0.25f, 0.65f, 0.90f, 1.0f);
        m.overrideMaterial_ = true;
        selectedNodeId_ = n.Id();
        if (bridge)
            bridge->CommitExternalEdit(std::move(before), "ui.create_sphere");
    }
    ImGui::SameLine();
    if (ImGui::Button("+Light"))
    {
        nlohmann::json before = bridge ? bridge->CaptureUndoState() : nlohmann::json();
        SceneNode& n = scene.CreateNode("PointLight");
        n.SetLocalPosition(Vector3f(1.5f, -1.5f, 2.0f));
        auto& l = n.AddComponent<LightComponent>();
        l.lightType_ = LightType::Point;
        l.intensity_ = 4.0f;
        selectedNodeId_ = n.Id();
        if (bridge)
            bridge->CommitExternalEdit(std::move(before), "ui.create_light");
    }

    ImGui::InputTextWithHint("##scene_search", "Filter nodes...", searchBuf_, sizeof(searchBuf_));
    const std::string filterLower = ToLower(searchBuf_);

    ImGui::BeginChild("##scene_tree", ImVec2(0.0f, 165.0f), true);
    DrawNodeTree(scene, scene.Root(), filterLower);
    ImGui::EndChild();

    ImGui::Separator();
    DrawSelectedInspector(scene, bridge);

    if (!lastStatus_.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f), "%s", lastStatus_.c_str());
}

void SceneInspectorUi::DrawWindow(const char* title, Scene& scene, SceneAgentBridge* bridge, bool* open)
{
    ImGui::SetNextWindowSize(ImVec2(340.0f, 520.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(title ? title : "Scene Inspector", open))
        DrawContents(scene, bridge);
    ImGui::End();
}

} // namespace Aurora
