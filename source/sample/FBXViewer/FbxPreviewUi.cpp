#include "FbxPreviewUi.h"
#include "FbxPreviewUiTheme.h"

#include "Core/CmdSystem.h"
#include "Render/RHI/Gui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string_view>

namespace FbxViewer
{
namespace
{

using namespace Aurora;

struct PreviewCVars
{
    CVar<float> fontSize{"fbxviewer.FontSize", 18.0f, CVarFlags::Application, {12.0f, 32.0f},
        "FBXViewer UI font size at 100% display scaling. Applies on the next frame."};
    CVar<float> fontCoverage{"fbxviewer.FontRasterizerMultiply", 1.10f, CVarFlags::Application, {0.5f, 2.0f},
        "FBXViewer UI font rasterizer coverage multiplier. Applies on the next frame."};
    CVar<bool> fxaa{"fbxviewer.FXAA", true, CVarFlags::Application,
        "Enable FXAA in the 3D preview and PNG output. Read at startup."};
    CVar<bool> bloom{"fbxviewer.Bloom", true, CVarFlags::Application,
        "Enable HDR bloom in the 3D preview and PNG output. Read at startup."};
};

const PreviewCVars& GetPreviewCVars()
{
    static const PreviewCVars variables;
    return variables;
}

const char* NodeName(const SceneNode& node)
{
    return node.name.empty() ? "(unnamed)" : node.name.c_str();
}

void DrawDirectionAvailability(const char* label, const CornerDirections& directions, std::size_t cornerCount)
{
    if (directions.validCount == 0)
        UiKit::PropertyText(label, "missing");
    else if (directions.validCount < cornerCount)
        UiKit::PropertyText(label, "missing %zu / %zu", cornerCount - directions.validCount, cornerCount);
}

void DrawReferenceGizmos(ImDrawList& draw, const GizmoViewport& viewport, const Matrix4f& view,
    const Vector3f& lightDirection)
{
    const float dpiScale = viewport.dpiScale;
    const float margin = 12.0f * dpiScale;
    const float size = (std::min)({92.0f * dpiScale, viewport.width - 2 * margin,
        viewport.height - 2 * margin});
    if (size < 36.0f * dpiScale)
        return;

    const float x = viewport.x + viewport.width - size - margin;
    const float top = viewport.y + margin;
    DrawOrientationGizmo(draw, {x, top, size, size, dpiScale}, view);
    const float lightTop = top + size + 6.0f * dpiScale;
    const float lightHeight = 36.0f * dpiScale;
    if (lightTop + lightHeight <= viewport.y + viewport.height - margin)
        DrawLightDirectionGizmo(draw, {x, lightTop, size, lightHeight, dpiScale}, view, lightDirection);
}

void DrawNode(const PreviewModel& model, std::size_t index, std::optional<std::uint32_t>& selection)
{
    const auto& node = model.scene.nodes[index];
    const auto& children = model.children[index];
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (selection == node.id)
        flags |= ImGuiTreeNodeFlags_Selected;
    if (children.empty())
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;

    ImGui::PushID(static_cast<int>(node.id));
    const bool expanded = ImGui::TreeNodeEx("node", flags, "%s", NodeName(node));
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
        selection = node.id;
    if (expanded && !children.empty())
    {
        for (const auto child : children)
            DrawNode(model, child, selection);
        ImGui::TreePop();
    }
    ImGui::PopID();
}

std::optional<std::size_t> SelectedNodeIndex(const PreviewModel& model, const PreviewSession& session)
{
    if (session.selectedNode)
        return model.nodeIndices.at(*session.selectedNode);
    return {};
}

void DrawSkeleton(const PreviewModel& model, const PreviewSession& session, const PreviewDrawView& frame,
    ImDrawList& draw, const GizmoViewport& viewport)
{
    GizmoDraw gizmos(draw, viewport, frame.viewProjection);
    const auto selected = SelectedNodeIndex(model, session);
    constexpr auto boneColor = IM_COL32(203, 221, 239, 220);
    constexpr auto selectedColor = IM_COL32(255, 188, 76, 255);
    const auto position = [&](std::size_t node)
    {
        return Vector3f(model.displayedBoneTransforms[node].m + 12) * frame.world;
    };
    for (const auto& bone : model.skeleton)
        if (bone.parent && bone.parent != selected)
            gizmos.Bone(position(*bone.parent), position(bone.node), boneColor);
    if (selected && model.scene.nodes[*selected].isBone)
        for (const auto& bone : model.skeleton)
            if (bone.parent == selected)
                gizmos.Bone(position(*selected), position(bone.node), selectedColor, 2.2f);
    for (const auto& bone : model.skeleton)
        if (bone.node != selected)
            gizmos.Joint(position(bone.node), boneColor);
    if (selected && model.scene.nodes[*selected].isBone)
    {
        gizmos.Joint(position(*selected), selectedColor, 4.0f);
        gizmos.LocalAxes(Matrix4f(model.displayedBoneTransforms[*selected]) * frame.world);
    }
}

void RightAlignSmallButton(const char* label)
{
    const float buttonWidth = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const float nextX = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetStyle().ItemSpacing.x;
    const float maxX = ImGui::GetWindowContentRegionMax().x;
    if (nextX + buttonWidth <= maxX)
        ImGui::SameLine(maxX - buttonWidth);
    else
        ImGui::SameLine();
}

} // namespace

void RegisterPreviewCVars()
{
    GetPreviewCVars();
}

bool PreviewFxaaEnabledAtStartup()
{
    return GetPreviewCVars().fxaa.Get();
}

bool PreviewBloomEnabledAtStartup()
{
    return GetPreviewCVars().bloom.Get();
}

std::size_t ChosenUvIndex(const PreviewUiState& state, const SceneNode& node)
{
    const auto choice = state.uvChoices.find(node.id);
    return choice == state.uvChoices.end() ? 0 : choice->second;
}

void PreviewUi::Reset()
{
    dpiScale_ = 0.0f;
    fontPixels_ = 0.0f;
    fontCoverage_ = 0.0f;
}

void PreviewUi::UpdateDisplayScale(float dpiScale)
{
    const float clampedScale = dpiScale > 0.0f ? dpiScale : 1.0f;
    const auto& variables = GetPreviewCVars();
    float pixels = std::round(variables.fontSize.Get() * clampedScale);
#if defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
    pixels = std::clamp(pixels, 16.0f, 40.0f);
#endif
    const float coverage = variables.fontCoverage.Get();
    if (std::abs(clampedScale - dpiScale_) < 1e-4f && pixels == fontPixels_ && coverage == fontCoverage_)
        return;
    if (std::abs(clampedScale - dpiScale_) >= 1e-4f)
    {
        dpiScale_ = clampedScale;
        ApplyPreviewTheme(ImGui::GetStyle(), DpiScale());
    }
    InvalidateGuiDeviceObjects();
    LoadInspectorFont(pixels, coverage);
    fontPixels_ = pixels;
    fontCoverage_ = coverage;
}

int PreviewUi::SidebarWidth(uint viewportWidth, float dpiScale, bool collapsed) const
{
    if (collapsed || viewportWidth == 0)
        return 0;
    const float scale = dpiScale > 0.0f ? dpiScale : 1.0f;
    const int preferredWidth = static_cast<int>(std::lround(336.0f * scale));
    return (std::min)(preferredWidth, static_cast<int>(viewportWidth) * 2 / 5);
}

PreviewUiActions PreviewUi::DrawFrame(uint width, uint height, float dpiScale, PreviewSession& session,
    PreviewStyle& style, PreviewShaders& settings, const PreviewRenderer& renderer, bool& shadowsEnabled,
    PreviewUiState& state, int& outSidebar, uint& outViewHeight)
{
    PreviewUiActions actions;
#if defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
    const float effectiveScale = std::clamp(dpiScale, 1.0f, 2.25f);
#else
    const float effectiveScale = dpiScale > 0.0f ? dpiScale : 1.0f;
#endif
    outSidebar = SidebarWidth(width, effectiveScale, state.collapsibleSidebar && state.sidebarCollapsed);
    outViewHeight = height;
    state.scrubbingAnimation = false;

    UpdateDisplayScale(effectiveScale);
    GuiNewFrame();
    state.menuButtonRect = {};
    if (state.collapsibleSidebar && state.sidebarCollapsed)
    {
        DrawCollapsedToggle(state);
    }
    else
    {
        DrawInspector(outSidebar, height, session, style, settings, renderer, shadowsEnabled, state, actions);
    }
    if (state.animationTab && width > static_cast<uint>(outSidebar) && height > 0)
    {
        const auto toolbarHeight = static_cast<uint>(std::ceil(2.0f * ImGui::GetFrameHeightWithSpacing() +
            2.0f * ImGui::GetStyle().WindowPadding.y));
        outViewHeight -= (std::min)(outViewHeight, toolbarHeight);
        DrawPlaybackControls(outSidebar, width, outViewHeight, height - outViewHeight, session, state);
    }
    if (state.uvView && width > static_cast<uint>(outSidebar) && height > 0)
        DrawUvView(outSidebar, width, height, session, state);
    return actions;
}

void PreviewUi::DrawViewportOverlays(const PreviewModel& model, const PreviewSession& session,
    const PreviewDrawView& frame, const Matrix4f& view, const Vector3f& lightDirection,
    const GizmoViewport& viewport, bool showSkeleton, float consoleHeight) const
{
    if (consoleHeight >= viewport.y + viewport.height)
        return;
    auto& draw = *ImGui::GetForegroundDrawList();
    const bool clipConsole = consoleHeight > viewport.y;
    if (clipConsole)
    {
        draw.PushClipRect(ImVec2(viewport.x, consoleHeight),
            ImVec2(viewport.x + viewport.width, viewport.y + viewport.height), true);
    }
    if (showSkeleton)
        DrawSkeleton(model, session, frame, draw, viewport);
    DrawReferenceGizmos(draw, viewport, view, lightDirection);
    if (clipConsole)
        draw.PopClipRect();
}

void PreviewUi::DrawCollapsedToggle(PreviewUiState& state) const
{
    const float scale = DpiScale();
    const float margin = 12.0f * scale;
    ImGui::SetNextWindowPos(ImVec2(margin, margin), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.88f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f * scale, 6.0f * scale));
    constexpr ImGuiWindowFlags menuFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("FBX menu toggle", nullptr, menuFlags))
    {
        if (ImGui::Button("Inspector"))
            state.sidebarCollapsed = false;
        const ImVec2 wMin = ImGui::GetWindowPos();
        const ImVec2 wSize = ImGui::GetWindowSize();
        state.menuButtonRect = {wMin.x, wMin.y, wMin.x + wSize.x, wMin.y + wSize.y};
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

void PreviewUi::DrawInspector(int width, uint height, PreviewSession& session, PreviewStyle& style,
    PreviewShaders& settings, const PreviewRenderer& renderer, bool& shadowsEnabled,
    PreviewUiState& state, PreviewUiActions& actions)
{
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width), static_cast<float>(height)));
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("FBX inspector", nullptr, flags))
    {
        DrawInspectorHeader(session, renderer, state, actions);

        const auto* model = session.Model();
        state.animationTab = false;
        if (ImGui::BeginTabBar("FBX inspector pages", ImGuiTabBarFlags_NoTooltip))
        {
            if (ImGui::BeginTabItem("Scene"))
            {
                DrawSceneTab(model, session, style, state);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Render"))
            {
                DrawRenderTab(session, style, settings, renderer, shadowsEnabled, state, actions);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Animation"))
            {
                state.animationTab = true;
                state.uvView = false;
                DrawAnimationTab(model, session, renderer);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

void PreviewUi::DrawInspectorHeader(PreviewSession& session, const PreviewRenderer& renderer,
    PreviewUiState& state, PreviewUiActions& actions) const
{
    if (state.canOpenFile && ImGui::Button("Open FBX..."))
        actions.openDialog = true;

    if (!state.animationTab)
    {
        ImGui::SameLine();
        if (UiKit::ToggleButton("UV Space", state.uvView))
        {
            state.uvView = !state.uvView;
            actions.endDrag = true;
            state.fitUv = true;
        }
    }

    if (state.collapsibleSidebar)
    {
        RightAlignSmallButton("Hide");
        if (ImGui::Button("Hide"))
            state.sidebarCollapsed = true;
    }

    const auto* currentModel = session.Model();
    if (!state.sampleModels.empty())
    {
        const char* currentLabel = "Select sample...";
        for (const auto& sample : state.sampleModels)
        {
            if (currentModel && currentModel->path == sample.second)
            {
                currentLabel = sample.first.c_str();
                break;
            }
        }
        UiKit::BeginPropertyGrid("header_sample", 0.30f);
        UiKit::BeginControlRow("Sample");
        if (ImGui::BeginCombo("##Sample", currentLabel))
        {
            for (const auto& sample : state.sampleModels)
            {
                const bool selected = currentModel && currentModel->path == sample.second;
                if (ImGui::Selectable(sample.first.c_str(), selected))
                    actions.openSamplePath = sample.second;
            }
            ImGui::EndCombo();
        }
        UiKit::EndControlRow();
        UiKit::EndPropertyGrid();
    }

    if (currentModel)
    {
        const auto filename = currentModel->path.filename().u8string();
        ImGui::TextWrapped("%s", filename.c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", currentModel->path.u8string().c_str());
        ImGui::TextDisabled("%zu tris | %zu meshes | %zu nodes",
            currentModel->scene.indices.size() / 3,
            currentModel->scene.meshCount,
            currentModel->scene.nodes.size());
    }
    else
    {
        ImGui::TextDisabled("No model loaded");
    }

    if (!state.error.empty())
        UiKit::DrawStatusBanner(state.error.c_str(), UiKit::StatusKind::Error, DpiScale());
    if (!state.checkerError.empty())
    {
        const std::string msg = "Checker UV update failed: " + state.checkerError;
        UiKit::DrawStatusBanner(msg.c_str(), UiKit::StatusKind::Error, DpiScale());
    }
    if (!state.uvView && (state.showNormals || state.showTangentSpace) && !renderer.DirectionError().empty())
        UiKit::DrawStatusBanner(renderer.DirectionError().c_str(), UiKit::StatusKind::Error, DpiScale());

    ImGui::Separator();
}

void PreviewUi::DrawSceneTab(const PreviewModel* model, PreviewSession& session, const PreviewStyle& style,
    PreviewUiState& state) const
{
    if (!model)
    {
        ImGui::Spacing();
        UiKit::DrawStatusBanner("Open an FBX file or drop it onto this window.", UiKit::StatusKind::Info, DpiScale());
        return;
    }

    if (UiKit::BeginSection("Model Overview", true))
    {
        const auto size = BoundsSize(model->scene.boundsMin, model->scene.boundsMax);
        UiKit::BeginPropertyGrid("model_overview", 0.40f);
        UiKit::PropertyText("Meshes", "%zu (inst: %zu)", model->scene.meshCount, model->scene.meshInstanceCount);
        UiKit::PropertyText("Triangles", "%zu", model->scene.indices.size() / 3);
        UiKit::PropertyText("Vertices", "%zu", model->scene.sourceVertexCount);
        UiKit::PropertyText("UV sets", "%zu", model->scene.uvSetCount);
        UiKit::PropertyText("Bounds (m)", "%.4g x %.4g x %.4g", size[0], size[1], size[2]);
        UiKit::EndPropertyGrid();
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Hierarchy");
    if (session.selectedNode)
    {
        RightAlignSmallButton("Clear");
        if (ImGui::SmallButton("Clear"))
            session.selectedNode.reset();
    }

    const auto previousNode = session.selectedNode;
    ImGui::PushID(model);
    const float availY = ImGui::GetContentRegionAvail().y;
    const float treeHeight = (std::max)(60.0f * DpiScale(), (std::min)(availY * 0.42f, 240.0f * DpiScale()));
    if (ImGui::BeginChild("nodes", ImVec2(0, treeHeight), true))
    {
        if (std::exchange(state.resetTreeScroll, false))
            ImGui::SetScrollY(0);
        for (const auto root : model->roots)
            DrawNode(*model, root, session.selectedNode);
    }
    ImGui::EndChild();
    ImGui::PopID();
    if (previousNode != session.selectedNode)
        state.fitUv = true;

    if (ImGui::BeginChild("selection_props", ImVec2(0, 0), false))
    {
        if (const auto index = SelectedNodeIndex(*model, session))
            DrawNodeProperties(*model, *index, style, state);
        else
        {
            ImGui::Spacing();
            ImGui::TextDisabled("Select a node to view its properties.");
        }
    }
    ImGui::EndChild();
}

void PreviewUi::DrawNodeProperties(const PreviewModel& model, std::size_t index, const PreviewStyle& style,
    PreviewUiState& state) const
{
    const auto& node = model.scene.nodes[index];
    if (UiKit::BeginSection("Node", true))
    {
        const char* parentName = node.parent
            ? NodeName(model.scene.nodes[model.nodeIndices.at(*node.parent)]) : "(root)";
        const char* mesh = !node.meshId ? "(none)" : node.meshName.empty() ? "(unnamed)" : node.meshName.c_str();

        UiKit::BeginPropertyGrid("node_props", 0.40f);
        UiKit::PropertyText("Name", "%s", NodeName(node));
        UiKit::PropertyText("Parent", "%s", parentName);
        UiKit::PropertyText("Mesh", "%s", mesh);
        UiKit::PropertyText("Triangles", "%zu", node.triangleCount);
        if (node.meshId)
        {
            UiKit::PropertyText("Vertices", "%zu", node.sourceVertexCount);
            UiKit::PropertyText("UV sets", "%zu", node.uvSets.size());
            if (node.triangleCount)
            {
                const auto size = BoundsSize(node.boundsMin, node.boundsMax);
                UiKit::PropertyText("Bounds (m)", "%.4g x %.4g x %.4g", size[0], size[1], size[2]);
            }
            else
            {
                UiKit::PropertyText("Bounds (m)", "no triangles");
            }
        }
        if (style.surface == SurfaceMode::VertexColor && style.wireframe != WireframeMode::Only && node.triangleCount)
            UiKit::PropertyText("Colors", "%zu / %zu", node.validColorCount, node.triangleCount * 3);
        UiKit::EndPropertyGrid();
    }

    DrawNodeUv(node, state);
    DrawNodeMaterialsReadOnly(model, index);
}

void PreviewUi::DrawNodeUv(const SceneNode& node, PreviewUiState& state) const
{
    if (node.uvSets.empty() && !node.meshId)
        return;

    if (!UiKit::BeginSection("UV", true))
        return;

    if (node.uvSets.empty())
    {
        ImGui::TextDisabled("No UV sets.");
        if (!state.uvView && state.showTangentSpace && node.triangleCount)
            ImGui::TextDisabled("Tangent / bitangent: missing");
        return;
    }

    const auto choice = ChosenUvIndex(state, node);
    const auto label = [](const UvSet& set) { return set.name.empty() ? "(unnamed)" : set.name.c_str(); };

    UiKit::BeginPropertyGrid("node_uv", 0.40f);
    UiKit::BeginControlRow("UV set");
    if (ImGui::BeginCombo("##UV set", label(node.uvSets[choice])))
    {
        for (std::size_t i = 0; i < node.uvSets.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(label(node.uvSets[i]), i == choice))
            {
                state.uvChoices[node.id] = i;
                state.fitUv = true;
            }
            if (i == choice)
                ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    UiKit::EndControlRow();

    const auto& set = node.uvSets[ChosenUvIndex(state, node)];
    if (set.validCount != set.corners.size())
        UiKit::PropertyText("Valid", "%zu / %zu", set.validCount, set.corners.size());
    if (set.validCount)
    {
        UiKit::PropertyText("U range", "%.4g .. %.4g", set.min[0], set.max[0]);
        UiKit::PropertyText("V range", "%.4g .. %.4g", set.min[1], set.max[1]);
    }
    if (!state.uvView && state.showTangentSpace && node.triangleCount)
    {
        DrawDirectionAvailability("Tangent", set.tangents, set.corners.size());
        DrawDirectionAvailability("Bitangent", set.bitangents, set.corners.size());
    }
    UiKit::EndPropertyGrid();
}

void PreviewUi::DrawNodeMaterialsReadOnly(const PreviewModel& model, std::size_t index) const
{
    const auto& node = model.scene.nodes[index];
    std::size_t assignedCount = 0;
    for (const auto& matSlot : node.materialSlots)
    {
        if (matSlot)
            ++assignedCount;
    }
    if (assignedCount == 0)
        return;

    char sectionTitle[64];
    std::snprintf(sectionTitle, sizeof(sectionTitle), "Materials (%zu)", assignedCount);
    if (!UiKit::BeginSection(sectionTitle, false))
        return;

    const float scale = DpiScale();
    ImGui::PushID(static_cast<int>(node.id));
    for (std::size_t slot = 0; slot < node.materialSlots.size(); ++slot)
    {
        if (!node.materialSlots[slot])
            continue;
        const auto& material = model.scene.materials[*node.materialSlots[slot]];
        ImGui::PushID(static_cast<int>(slot));
        if (ImGui::TreeNodeEx("slot", ImGuiTreeNodeFlags_SpanAvailWidth, "[%zu] %s", slot,
                material.name.empty() ? "(unnamed)" : material.name.c_str()))
        {
            std::set<std::string_view> uvIssues;
            bool hasUv0 = false;
            bool baseFallback = false;
            bool assigned = false;
            const auto& ranges = model.scene.ranges;
            const auto first = std::lower_bound(ranges.begin(), ranges.end(), index,
                [](const DrawRange& range, std::size_t nodeIdx) { return range.node < nodeIdx; });
            for (auto range = first; range != ranges.end() && range->node == index; ++range)
            {
                if (range->materialSlot != slot)
                    continue;
                assigned = true;
                baseFallback |= !range->materialUv || !material.texture.image;
                hasUv0 |= range->materialUv.has_value();
                if (range->uvIssue)
                    uvIssues.emplace(range->uvIssue);
            }

            const float swatch = ImGui::GetFrameHeight();
            ImGui::ColorButton("##base_swatch",
                ImVec4(material.color[0], material.color[1], material.color[2], 1.0f),
                ImGuiColorEditFlags_NoPicker | ImGuiColorEditFlags_NoDragDrop, ImVec2(swatch, swatch));
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Base %.3f, %.3f, %.3f", material.color[0], material.color[1], material.color[2]);

            bool anyTexture = false;
            UiKit::BeginPropertyGrid("mat_ro", 0.38f);
            const auto showTex = [&](const char* label, const TextureReference& tex)
            {
                if (std::string_view(tex.status) == "none")
                    return;
                anyTexture = true;
                const std::string display = !tex.original.empty()
                    ? tex.original
                    : tex.resolved.filename().u8string();
                UiKit::PropertyText(label, "%s (%s)",
                    display.empty() ? "(embedded)" : display.c_str(), tex.status);
            };
            showTex("Base map", material.texture);
            showTex("Normal map", material.normalMap);
            showTex("Metallic", material.metallic.texture);
            showTex("Roughness", material.roughness.texture);
            if (hasUv0 && !node.uvSets.empty())
            {
                const auto& name = node.uvSets.front().name;
                UiKit::PropertyText("UV0", "%s", name.empty() ? "(unnamed)" : name.c_str());
            }
            UiKit::EndPropertyGrid();

            if (!anyTexture)
                ImGui::TextDisabled("No textures assigned.");
            for (const auto issue : uvIssues)
            {
                const std::string msg = std::string("UV0 issue: ") + issue.data();
                UiKit::DrawStatusBanner(msg.c_str(), UiKit::StatusKind::Warning, scale);
            }
            if (assigned && baseFallback && std::string_view(material.texture.status) != "none")
                ImGui::TextDisabled("Affected faces fall back to base color.");
            if (!assigned)
                ImGui::TextDisabled("No triangles use this slot.");

            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ImGui::PopID();
}

void PreviewUi::DrawRenderTab(PreviewSession& session, PreviewStyle& style, PreviewShaders& settings,
    const PreviewRenderer& renderer, bool& shadowsEnabled, PreviewUiState& state,
    PreviewUiActions& actions) const
{
    if (ImGui::BeginChild("RenderScroll", ImVec2(0, 0), false))
    {
        if (UiKit::BeginSection("Viewport & Shading", true))
        {
            UiKit::BeginPropertyGrid("render_shading", 0.40f);
            UiKit::BeginControlRow("Surface");
            const char* surfaces[] = {"Material", "Solid", "UV Checker", "Vertex Color"};
            int surface = static_cast<int>(style.surface);
            if (ImGui::Combo("##Surface", &surface, surfaces, IM_ARRAYSIZE(surfaces)))
            {
                style.surface = static_cast<SurfaceMode>(surface);
                state.checkerError.clear();
            }
            UiKit::EndControlRow();

            if (!state.uvView && style.surface == SurfaceMode::Material && settings.materialShader.empty())
            {
                UiKit::BeginControlRow("Shading");
                int preset = renderer.MaterialPreset();
                if (ImGui::Combo("##MaterialPreset", &preset, MaterialPresetNames, IM_ARRAYSIZE(MaterialPresetNames)))
                    actions.materialPreset = preset;
                UiKit::EndControlRow();
            }

            UiKit::BeginControlRow("Wireframe");
            if (renderer.SupportsWireframe())
            {
                const char* wireframes[] = {"Off", "Overlay", "Only"};
                int wireframe = static_cast<int>(style.wireframe);
                if (ImGui::Combo("##Wireframe", &wireframe, wireframes, IM_ARRAYSIZE(wireframes)))
                    actions.wireframe = static_cast<WireframeMode>(wireframe);
            }
            else
            {
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("Unsupported on GPU");
            }
            UiKit::EndControlRow();
            UiKit::EndPropertyGrid();

            if (!state.uvView && style.surface == SurfaceMode::Material && renderer.SupportsNormalMaps())
                ImGui::Checkbox("Normal maps", &state.normalMapsEnabled);
        }

        if (state.uvView)
        {
            ImGui::Spacing();
            UiKit::DrawStatusBanner("3D lighting, overlays, and post-processing apply when UV Space is off.",
                UiKit::StatusKind::Info, DpiScale());
        }
        else
        {
            if (const auto* model = session.Model())
            {
                if (UiKit::BeginSection("Debug Overlays", true))
                {
                    if (!model->skeleton.empty() && ImGui::Checkbox("Skeleton", &state.showSkeleton))
                        state.fitSkeleton = state.showSkeleton;
                    ImGui::Checkbox("Vertex normals", &state.showNormals);
                    ImGui::Checkbox("Tangent space", &state.showTangentSpace);
                    if (state.showTangentSpace)
                    {
                        ImGui::Indent();
                        ImGui::TextColored(ImVec4(0.45f, 0.72f, 1.00f, 1.0f), "N");
                        ImGui::SameLine(0.0f, 4.0f * DpiScale());
                        ImGui::TextDisabled("Normal");
                        ImGui::SameLine();
                        ImGui::TextColored(ImVec4(1.00f, 0.45f, 0.45f, 1.0f), "T");
                        ImGui::SameLine(0.0f, 4.0f * DpiScale());
                        ImGui::TextDisabled("Tangent");
                        ImGui::SameLine();
                        ImGui::TextColored(ImVec4(0.45f, 0.90f, 0.55f, 1.0f), "B");
                        ImGui::SameLine(0.0f, 4.0f * DpiScale());
                        ImGui::TextDisabled("Bitangent");
                        ImGui::Unindent();
                    }
                }
            }

            if (UiKit::BeginSection("Directional Light", true))
            {
                UiKit::BeginPropertyGrid("render_light", 0.40f);
                UiKit::BeginControlRow("Direction");
                ImGui::DragFloat3("##LightDirection", settings.lightDirection.data(), 0.02f, -1.0f, 1.0f);
                UiKit::EndControlRow();

                UiKit::BeginControlRow("Color");
                ImGui::ColorEdit3("##LightColor", settings.lightColor.data(),
                    ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
                for (auto& channel : settings.lightColor)
                    channel = (std::max)(0.0f, channel);
                UiKit::EndControlRow();

                UiKit::BeginControlRow("Intensity");
                auto intensity = settings.lightIntensity.value_or(1.0f);
                if (ImGui::DragFloat("##LightIntensity", &intensity, 0.02f, 0.0f, 64.0f, "%.2f") && std::isfinite(intensity))
                    settings.lightIntensity = (std::max)(0.0f, intensity);
                UiKit::EndControlRow();
                UiKit::EndPropertyGrid();

                ImGui::Checkbox("Shadows", &shadowsEnabled);
                if (shadowsEnabled && !renderer.ShadowError().empty())
                    UiKit::DrawStatusBanner("Shadows unavailable. See GaEngine.log.",
                        UiKit::StatusKind::Warning, DpiScale());
            }

            if (UiKit::BeginSection("Environment & Post-FX", true))
            {
                if (renderer.HasHdrScene())
                {
                    ImGui::Checkbox("Studio sky", &settings.showSky);
                    UiKit::BeginPropertyGrid("render_env", 0.40f);
                    UiKit::BeginControlRow("Exposure");
                    ImGui::SliderFloat("##Exposure", &settings.exposureEv, -8.0f, 8.0f, "%.1f EV");
                    settings.exposureEv = std::clamp(settings.exposureEv, -8.0f, 8.0f);
                    UiKit::EndControlRow();
                    UiKit::EndPropertyGrid();
                }

                ImGui::Checkbox("FXAA", &settings.fxaa);
                if (settings.fxaa && !renderer.FxaaError().empty())
                    UiKit::DrawStatusBanner("FXAA unavailable. See GaEngine.log.",
                        UiKit::StatusKind::Warning, DpiScale());

                if (renderer.HasHdrScene())
                {
                    ImGui::Checkbox("Bloom", &settings.bloom.enabled);
                    if (settings.bloom.enabled)
                    {
                        ImGui::Indent();
                        UiKit::BeginPropertyGrid("render_bloom", 0.40f);
                        UiKit::BeginControlRow("Intensity");
                        ImGui::SliderFloat("##BloomIntensity", &settings.bloom.intensity, 0.0f, 2.0f, "%.2f");
                        settings.bloom.intensity = std::clamp(settings.bloom.intensity, 0.0f, 16.0f);
                        UiKit::EndControlRow();

                        UiKit::BeginControlRow("Threshold");
                        ImGui::SliderFloat("##BloomThreshold", &settings.bloom.threshold, 0.0f, 8.0f, "%.2f");
                        settings.bloom.threshold = (std::max)(0.0f, settings.bloom.threshold);
                        UiKit::EndControlRow();

                        UiKit::BeginControlRow("Scatter");
                        ImGui::SliderFloat("##BloomScatter", &settings.bloom.scatter, 0.05f, 0.95f, "%.2f");
                        settings.bloom.scatter = std::clamp(settings.bloom.scatter, 0.05f, 0.95f);
                        UiKit::EndControlRow();
                        UiKit::EndPropertyGrid();
                        ImGui::Unindent();
                    }
                }
            }
        }
    }
    ImGui::EndChild();
}

void PreviewUi::DrawAnimationTab(const PreviewModel* model, PreviewSession& session,
    const PreviewRenderer& renderer) const
{
    const float scale = DpiScale();
    if (!model)
    {
        ImGui::Spacing();
        UiKit::DrawStatusBanner("Open an FBX model to find compatible clips beside it and in animations/.",
            UiKit::StatusKind::Info, scale);
        return;
    }
    if (!model->scene.rig)
    {
        ImGui::Spacing();
        UiKit::DrawStatusBanner("This model has no supported skin binding.", UiKit::StatusKind::Info, scale);
        for (const auto& warning : model->scene.warnings)
            UiKit::DrawStatusBanner(warning.c_str(), UiKit::StatusKind::Warning, scale);
        return;
    }
    const auto& catalog = session.Animations();
    if (!catalog.error.empty())
        UiKit::DrawStatusBanner(catalog.error.c_str(), UiKit::StatusKind::Error, scale);
    if (session.ScanningAnimations())
        UiKit::DrawStatusBanner("Scanning for FBX animations...", UiKit::StatusKind::Info, scale);
    else if (catalog.clips.empty())
        UiKit::DrawStatusBanner("No compatible FBX animation clips found.", UiKit::StatusKind::Info, scale);
    if (catalog.clips.empty())
        return;

    const float listHeight = (std::max)(80.0f * scale, ImGui::GetContentRegionAvail().y * 0.54f);
    if (ImGui::BeginChild("Animation list", ImVec2(0, listHeight), true))
    {
        for (std::size_t i = 0; i < catalog.clips.size(); ++i)
        {
            const auto& clip = catalog.clips[i];
            const auto label = (clip.name.empty() ? "(unnamed)" : clip.name) + " - " +
                clip.file.filename().u8string();
            const bool selected = session.SelectedAnimation() == i;
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick))
            {
                session.SelectAnimation(i);
                if (selected && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    session.TogglePlayback();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s (stack %zu)", clip.file.u8string().c_str(), clip.stack + 1);
            ImGui::PopID();
        }
    }
    ImGui::EndChild();

    if (const auto selected = session.SelectedAnimation())
    {
        const auto& clip = catalog.clips[*selected];
        ImGui::Spacing();
        UiKit::BeginPropertyGrid("anim_meta", 0.34f);
        UiKit::PropertyText("Clip", "%s", clip.name.empty() ? "(unnamed)" : clip.name.c_str());
        UiKit::PropertyText("Source", "%s", clip.file.filename().u8string().c_str());
        UiKit::PropertyText("Stack", "%zu", clip.stack + 1);
        const auto duration = session.AnimationReady() ? session.AnimationDuration() : clip.duration;
        UiKit::PropertyText("Duration", "%.3f s", duration);
        UiKit::PropertyText("Time", "%.3f s", session.AnimationTime());
        UiKit::EndPropertyGrid();

        if (session.LoadingAnimation())
            UiKit::DrawStatusBanner("Loading animation...", UiKit::StatusKind::Info, scale);
        if (!session.AnimationError().empty())
            UiKit::DrawStatusBanner(session.AnimationError().c_str(), UiKit::StatusKind::Error, scale);
        if (!renderer.SkinningError().empty())
            UiKit::DrawStatusBanner(renderer.SkinningError().c_str(), UiKit::StatusKind::Error, scale);
    }
}

void PreviewUi::DrawPlaybackControls(int sidebar, uint width, uint top, uint height, PreviewSession& session,
    PreviewUiState& state) const
{
    ImGui::SetNextWindowPos(ImVec2(static_cast<float>(sidebar), static_cast<float>(top)));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width - sidebar), static_cast<float>(height)));
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("Animation playback", nullptr, flags))
    {
        const bool ready = session.AnimationReady();
        {
            UiKit::DisabledScope disabled(!ready);
            if (ImGui::Button(session.AnimationPlaying() ? "Pause" : "Play") && ready)
                session.TogglePlayback();
            ImGui::SameLine();
            if (ImGui::Button("Restart") && ready)
                session.RestartAnimation();
            ImGui::SameLine();
            auto loop = session.AnimationLoop();
            if (ImGui::Checkbox("Loop", &loop) && ready)
                session.SetAnimationLoop(loop);
        }

        auto time = session.AnimationTime();
        const auto duration = session.AnimationDuration();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        if (ready)
            ImGui::Text("%.2f / %.2f s", time, duration);
        else
            ImGui::TextDisabled("%s", session.LoadingAnimation() ? "Loading animation..." : "Select an animation");

        constexpr double start = 0.0;
        const bool seekable = ready && duration > start;
        UiKit::DisabledScope seekDisabled(!seekable);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderScalar("##Animation time", ImGuiDataType_Double, &time, &start, &duration, "") && seekable)
            session.SeekAnimation(time);
        state.scrubbingAnimation = seekable && ImGui::IsItemActive();
    }
    ImGui::End();
}

void PreviewUi::DrawUvView(int sidebar, uint width, uint height, const PreviewSession& session,
    PreviewUiState& state) const
{
    ImGui::SetNextWindowPos(ImVec2(static_cast<float>(sidebar), 0));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width - sidebar), static_cast<float>(height)));
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("UV Space", nullptr, flags))
    {
        const auto* model = session.Model();
        const auto index = model ? SelectedNodeIndex(*model, session) : std::nullopt;
        if (!index)
        {
            UiKit::DrawStatusBanner("Select a mesh node with UVs.", UiKit::StatusKind::Info, DpiScale());
        }
        else
        {
            const auto& node = model->scene.nodes[*index];
            if (node.uvSets.empty())
            {
                const std::string msg = std::string(NodeName(node)) + " has no UV sets.";
                UiKit::DrawStatusBanner(msg.c_str(), UiKit::StatusKind::Info, DpiScale());
            }
            else
            {
                const auto& set = node.uvSets[ChosenUvIndex(state, node)];
                if (ImGui::Button("Fit UV"))
                    state.fitUv = true;
                ImGui::SameLine();
                ImGui::AlignTextToFramePadding();
                ImGui::TextWrapped("%s / %s", NodeName(node), set.name.empty() ? "(unnamed)" : set.name.c_str());
                if (set.validCount)
                    DrawUvCanvas(set, state);
                else
                    UiKit::DrawStatusBanner("This UV set has no valid coordinates.", UiKit::StatusKind::Info, DpiScale());
            }
        }
    }
    ImGui::End();
}

void PreviewUi::DrawUvCanvas(const UvSet& set, PreviewUiState& state) const
{
    const auto size = ImGui::GetContentRegionAvail();
    const float dpiScale = DpiScale();
    if (size.x < 8.0f * dpiScale || size.y < 8.0f * dpiScale)
        return;
    const auto origin = ImGui::GetCursorScreenPos();
    const ImVec2 end(origin.x + size.x, origin.y + size.y);
    const ImVec2 midpoint(origin.x + size.x * 0.5f, origin.y + size.y * 0.5f);
    ImGui::InvisibleButton("UV canvas", size);
    if (state.fitUv || size.x != state.uvCanvasSize.x || size.y != state.uvCanvasSize.y)
    {
        const double left = (std::min)(static_cast<double>(set.min[0]), 0.0);
        const double bottom = (std::min)(static_cast<double>(set.min[1]), 0.0);
        const double right = (std::max)(static_cast<double>(set.max[0]), 1.0);
        const double top = (std::max)(static_cast<double>(set.max[1]), 1.0);
        state.uvCenter = {(left + right) * 0.5, (bottom + top) * 0.5};
        state.uvScale = state.uvFitScale = 0.85 * (std::min)(size.x / (right - left), size.y / (top - bottom));
        state.uvCanvasSize = size;
        state.fitUv = false;
    }
    const auto& mouse = ImGui::GetIO();
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0))
    {
        state.uvCenter[0] -= mouse.MouseDelta.x / state.uvScale;
        state.uvCenter[1] += mouse.MouseDelta.y / state.uvScale;
    }
    if (ImGui::IsItemHovered() && mouse.MouseWheel != 0.0f)
    {
        const double old = state.uvScale;
        state.uvScale = std::clamp(old * std::pow(1.22, mouse.MouseWheel),
            state.uvFitScale * 0.05, state.uvFitScale * 256.0);
        const double shift = 1.0 / old - 1.0 / state.uvScale;
        state.uvCenter[0] += (mouse.MousePos.x - midpoint.x) * shift;
        state.uvCenter[1] -= (mouse.MousePos.y - midpoint.y) * shift;
    }
    const auto point = [&](const Uv& uv)
    {
        return ImVec2(static_cast<float>(midpoint.x + (uv[0] - state.uvCenter[0]) * state.uvScale),
                      static_cast<float>(midpoint.y - (uv[1] - state.uvCenter[1]) * state.uvScale));
    };
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, end, IM_COL32(17, 22, 31, 255));
    draw->PushClipRect(origin, end, true);
    const auto zero = point({0.0f, 0.0f});
    const auto one = point({1.0f, 1.0f});
    draw->AddLine(ImVec2(origin.x, zero.y), ImVec2(end.x, zero.y), IM_COL32(163, 94, 94, 255), dpiScale);
    draw->AddLine(ImVec2(zero.x, origin.y), ImVec2(zero.x, end.y), IM_COL32(87, 149, 110, 255), dpiScale);
    draw->AddRect(ImVec2(zero.x, one.y), ImVec2(one.x, zero.y), IM_COL32(148, 153, 165, 255), 0.0f, 0, dpiScale);
    const ImVec2 labelOffset(5.0f * dpiScale, 2.0f * dpiScale);
    draw->AddText(ImVec2(zero.x + labelOffset.x, zero.y + labelOffset.y), IM_COL32(193, 198, 210, 255), "(0, 0)");
    draw->AddText(ImVec2(one.x + labelOffset.x, one.y + labelOffset.y), IM_COL32(193, 198, 210, 255), "(1, 1)");
    draw->AddText(ImVec2(end.x - 19.0f * dpiScale, zero.y + labelOffset.y), IM_COL32(213, 141, 141, 255), "U");
    draw->AddText(ImVec2(zero.x + labelOffset.x, origin.y + labelOffset.y), IM_COL32(135, 199, 150, 255), "V");

    for (std::size_t i = 0; i + 2 < set.corners.size(); i += 3)
    {
        if (!set.corners[i] || !set.corners[i + 1] || !set.corners[i + 2])
            continue;
        const auto a = point(*set.corners[i]);
        const auto b = point(*set.corners[i + 1]);
        const auto c = point(*set.corners[i + 2]);
        if ((std::max)({a.x, b.x, c.x}) < origin.x || (std::min)({a.x, b.x, c.x}) > end.x ||
            (std::max)({a.y, b.y, c.y}) < origin.y || (std::min)({a.y, b.y, c.y}) > end.y)
            continue;
        constexpr auto color = IM_COL32(94, 211, 249, 230);
        draw->AddLine(a, b, color, 1.5f * dpiScale);
        draw->AddLine(b, c, color, 1.5f * dpiScale);
        draw->AddLine(c, a, color, 1.5f * dpiScale);
    }
    draw->PopClipRect();
}

} // namespace FbxViewer
