#include "FbxPreviewUi.h"

#include "Core/CmdSystem.h"
#include "Render/Gui.h"
#include "imgui/imgui_internal.h"

#if defined(_WIN32)
#include <Windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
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
};

const PreviewCVars& GetPreviewCVars()
{
    static const PreviewCVars variables;
    return variables;
}

void LoadInspectorFont(float pixelSize, float coverage)
{
    auto& io = ImGui::GetIO();
    io.FontDefault = nullptr;
    io.Fonts->Clear();
    ImFontConfig config;
    config.SizePixels = pixelSize;
    config.RasterizerMultiply = coverage;
#if defined(_WIN32)
    const auto count = GetWindowsDirectoryW(nullptr, 0);
    if (count)
    {
        std::wstring windows(count, L'\0');
        const auto written = GetWindowsDirectoryW(windows.data(), count);
        if (written && written < count)
        {
            windows.resize(written);
            const auto fonts = std::filesystem::path(windows) / L"Fonts";
            for (const auto* name : {L"msyh.ttc", L"simsun.ttc"})
            {
                const auto path = fonts / name;
                std::error_code error;
                if (std::filesystem::is_regular_file(path, error) &&
                    io.Fonts->AddFontFromFileTTF(path.u8string().c_str(), pixelSize, &config,
                        io.Fonts->GetGlyphRangesChineseSimplifiedCommon()))
                    return;
            }
        }
    }
#elif defined(__ANDROID__)
    for (const char* fontPath : {"/system/fonts/Roboto-Regular.ttf", "/system/fonts/DroidSans.ttf"})
    {
        std::error_code error;
        if (std::filesystem::is_regular_file(fontPath, error) &&
            io.Fonts->AddFontFromFileTTF(fontPath, pixelSize, &config, io.Fonts->GetGlyphRangesDefault()))
            return;
    }
#endif
    config.OversampleH = config.OversampleV = 1;
    config.PixelSnapH = true;
    io.Fonts->AddFontDefault(&config);
}

const char* NodeName(const SceneNode& node)
{
    return node.name.empty() ? "(unnamed)" : node.name.c_str();
}

void DrawBoundsSize(const std::array<double, 3>& min, const std::array<double, 3>& max)
{
    const auto size = BoundsSize(min, max);
    ImGui::TextWrapped("Bounds (m): X %.5g / Y %.5g / Z %.5g", size[0], size[1], size[2]);
}

void DrawDirectionAvailability(const char* label, const CornerDirections& directions, std::size_t cornerCount)
{
    if (directions.validCount == 0)
        ImGui::TextWrapped("%s: missing", label);
    else if (directions.validCount < cornerCount)
        ImGui::TextWrapped("%s: missing on %zu of %zu corners", label, cornerCount - directions.validCount, cornerCount);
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

} // namespace

void RegisterPreviewCVars()
{
    GetPreviewCVars();
}

bool PreviewFxaaEnabledAtStartup()
{
    return GetPreviewCVars().fxaa.Get();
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
#if defined(__ANDROID__)
    pixels = std::clamp(pixels, 16.0f, 40.0f);
#endif
    const float coverage = variables.fontCoverage.Get();
    if (std::abs(clampedScale - dpiScale_) < 1e-4f && pixels == fontPixels_ && coverage == fontCoverage_)
        return;
    if (std::abs(clampedScale - dpiScale_) >= 1e-4f)
    {
        dpiScale_ = clampedScale;
        auto& style = ImGui::GetStyle();
        style = ImGuiStyle{};
        style.ScaleAllSizes(DpiScale());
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
    const int preferredWidth = static_cast<int>(std::lround(320.0f * scale));
    return (std::min)(preferredWidth, static_cast<int>(viewportWidth) * 2 / 5);
}

PreviewUiActions PreviewUi::DrawFrame(uint width, uint height, float dpiScale, PreviewSession& session,
    PreviewStyle& style, PreviewShaders& settings, const PreviewRenderer& renderer, bool& shadowsEnabled,
    PreviewUiState& state, int& outSidebar, uint& outViewHeight)
{
    PreviewUiActions actions;
#if defined(__ANDROID__)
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
        const float margin = 12.0f * DpiScale();
        ImGui::SetNextWindowPos(ImVec2(margin, margin), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.75f);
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

std::optional<TextureTarget> PreviewUi::HitTestTextureTarget(const PreviewUiState& state, float x, float y) const
{
    const auto target = std::find_if(state.textureTargets.begin(), state.textureTargets.end(), [&](const auto& item)
    {
        return x >= item.min.x && x < item.max.x &&
            y >= item.min.y && y < item.max.y;
    });
    if (target == state.textureTargets.end())
        return std::nullopt;
    return *target;
}

void PreviewUi::DrawInspector(int width, uint height, PreviewSession& session, PreviewStyle& style,
    PreviewShaders& settings, const PreviewRenderer& renderer, bool& shadowsEnabled,
    PreviewUiState& state, PreviewUiActions& actions)
{
    state.textureTargets.clear();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width), static_cast<float>(height)));
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("FBX inspector", nullptr, flags))
    {
        if (ImGui::Button("Open FBX..."))
            actions.openDialog = true;
        if (!state.animationTab)
        {
            ImGui::SameLine();
            if (ImGui::Checkbox("UV Space", &state.uvView))
            {
                actions.endDrag = true;
                state.fitUv = true;
            }
        }
        if (state.collapsibleSidebar)
        {
            ImGui::SameLine();
            if (ImGui::Button("Hide"))
                state.sidebarCollapsed = true;
        }
        if (!state.sampleModels.empty())
        {
            const auto* currentModel = session.Model();
            const char* currentLabel = "Select sample...";
            for (const auto& sample : state.sampleModels)
            {
                if (currentModel && currentModel->path == sample.second)
                {
                    currentLabel = sample.first.c_str();
                    break;
                }
            }
            if (ImGui::BeginCombo("Sample", currentLabel))
            {
                for (const auto& sample : state.sampleModels)
                {
                    const bool selected = currentModel && currentModel->path == sample.second;
                    if (ImGui::Selectable(sample.first.c_str(), selected))
                        actions.openSamplePath = sample.second;
                }
                ImGui::EndCombo();
            }
        }
        {
            const char* surfaces[] = {"Material", "Solid", "UV Checker", "Vertex Color"};
            int surface = static_cast<int>(style.surface);
            if (ImGui::Combo("Surface", &surface, surfaces, IM_ARRAYSIZE(surfaces)))
            {
                style.surface = static_cast<SurfaceMode>(surface);
                state.checkerError.clear();
            }
            if (!state.uvView)
            {
                ImGui::Checkbox("FXAA", &settings.fxaa);
                if (settings.fxaa && !renderer.FxaaError().empty())
                    ImGui::TextWrapped("FXAA unavailable. See GaEngine.log.");
                if (style.surface == SurfaceMode::Material && settings.materialShader.empty())
                {
                    int preset = renderer.MaterialPreset();
                    if (ImGui::Combo("Material preset", &preset, MaterialPresetNames, IM_ARRAYSIZE(MaterialPresetNames)))
                        actions.materialPreset = preset;
                }
                if (style.surface == SurfaceMode::Material && renderer.SupportsNormalMaps())
                    ImGui::Checkbox("Normal maps", &state.normalMapsEnabled);
                if (style.surface == SurfaceMode::Material && renderer.SupportsRoutedTextures())
                {
                    const auto current = session.SelectedRoutePreset();
                    if (ImGui::BeginCombo("Texture routing", session.RoutePresetName(current)))
                    {
                        for (std::size_t i = 0; i < session.RoutePresetCount(); ++i)
                        {
                            ImGui::PushID(static_cast<int>(i));
                            if (ImGui::Selectable(session.RoutePresetName(i), i == current))
                                session.SelectRoutePreset(i);
                            ImGui::PopID();
                        }
                        ImGui::EndCombo();
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Drop a texture preset JSON to load it.");
                    if (session.RoutingInProgress())
                        ImGui::TextUnformatted("Generating routed textures...");
                    if (!session.RouteError().empty())
                        ImGui::TextWrapped("%s", session.RouteError().c_str());
                }
                if (renderer.HasHdrScene() && ImGui::CollapsingHeader("Environment"))
                {
                    ImGui::Checkbox("Studio sky", &settings.showSky);
                    ImGui::SliderFloat("Exposure", &settings.exposureEv, -8.0f, 8.0f, "%.1f EV");
                    settings.exposureEv = std::clamp(settings.exposureEv, -8.0f, 8.0f);
                }
                if (ImGui::CollapsingHeader("Directional light"))
                {
                    ImGui::DragFloat3("Direction", settings.lightDirection.data(), 0.02f, -1.0f, 1.0f);
                    ImGui::ColorEdit3("Light color", settings.lightColor.data(),
                        ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
                    for (auto& channel : settings.lightColor)
                        channel = (std::max)(0.0f, channel);
                    auto intensity = settings.lightIntensity.value_or(1.0f);
                    if (ImGui::DragFloat("Intensity", &intensity, 0.02f, 0.0f, 64.0f, "%.2f") && std::isfinite(intensity))
                        settings.lightIntensity = (std::max)(0.0f, intensity);
                    ImGui::Checkbox("Shadows", &shadowsEnabled);
                    if (shadowsEnabled && !renderer.ShadowError().empty())
                        ImGui::TextWrapped("Shadows unavailable. See GaEngine.log.");
                }
            }
            if (renderer.SupportsWireframe())
            {
                const char* wireframes[] = {"Off", "Overlay", "Only"};
                int wireframe = static_cast<int>(style.wireframe);
                if (ImGui::Combo("Wireframe", &wireframe, wireframes, IM_ARRAYSIZE(wireframes)))
                    actions.wireframe = static_cast<WireframeMode>(wireframe);
            }
            else
            {
                ImGui::TextDisabled("Wireframe: unsupported on GPU");
            }
        }
        if (!state.uvView && session.Model())
        {
            if (!session.Model()->skeleton.empty() && ImGui::Checkbox("Skeleton", &state.showSkeleton))
                state.fitSkeleton = state.showSkeleton;
            ImGui::Checkbox("Vertex normals", &state.showNormals);
            ImGui::Checkbox("Tangent space", &state.showTangentSpace);
            if (state.showTangentSpace)
                ImGui::TextWrapped("N blue / T red / B green");
        }
        if (!state.error.empty())
        {
            ImGui::PushTextWrapPos();
            ImGui::TextColored(ImVec4(1.0f, 0.51f, 0.42f, 1.0f), "%s", state.error.c_str());
            ImGui::PopTextWrapPos();
        }
        if (!state.checkerError.empty())
            ImGui::TextWrapped("Checker UV update failed: %s", state.checkerError.c_str());
        if (!state.uvView && (state.showNormals || state.showTangentSpace) && !renderer.DirectionError().empty())
            ImGui::TextWrapped("%s", renderer.DirectionError().c_str());
        const auto* model = session.Model();
        state.animationTab = false;
        if (ImGui::BeginTabBar("FBX inspector pages"))
        {
            if (ImGui::BeginTabItem("Model"))
            {
                if (model)
                    DrawModelInspector(*model, session, style, renderer, state);
                else
                    ImGui::TextWrapped("Open an FBX file or drop it onto this window.");
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Animations"))
            {
                state.animationTab = true;
                state.uvView = false;
                DrawAnimationInspector(model, session, renderer);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

void PreviewUi::DrawAnimationInspector(const PreviewModel* model, PreviewSession& session,
    const PreviewRenderer& renderer) const
{
    if (!model)
    {
        ImGui::TextWrapped("Open an FBX model to find compatible clips beside it and in animations/.");
        return;
    }
    if (!model->scene.rig)
    {
        ImGui::TextWrapped("This model has no supported skin binding.");
        for (const auto& warning : model->scene.warnings)
            ImGui::TextWrapped("%s", warning.c_str());
        return;
    }
    const auto& catalog = session.Animations();
    if (!catalog.error.empty())
        ImGui::TextWrapped("%s", catalog.error.c_str());
    if (session.ScanningAnimations())
        ImGui::TextUnformatted("Scanning for FBX animations...");
    else if (catalog.clips.empty())
        ImGui::TextWrapped("No compatible FBX animation clips found.");
    if (catalog.clips.empty())
        return;

    const float listHeight = (std::max)(65.0f * DpiScale(), ImGui::GetContentRegionAvail().y * 0.52f);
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
        ImGui::Separator();
        ImGui::TextWrapped("%s", clip.name.empty() ? "(unnamed)" : clip.name.c_str());
        ImGui::TextWrapped("Source: %s", clip.file.filename().u8string().c_str());
        ImGui::Text("Stack: %zu", clip.stack + 1);
        const auto duration = session.AnimationReady() ? session.AnimationDuration() : clip.duration;
        ImGui::Text("Duration: %.3f s", duration);
        ImGui::Text("Time: %.3f s", session.AnimationTime());
        if (session.LoadingAnimation())
            ImGui::TextUnformatted("Loading animation...");
        if (!session.AnimationError().empty())
            ImGui::TextWrapped("%s", session.AnimationError().c_str());
        if (!renderer.SkinningError().empty())
            ImGui::TextWrapped("%s", renderer.SkinningError().c_str());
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
        ImGui::PushItemFlag(ImGuiItemFlags_Disabled, !ready);
        if (!ready)
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
        if (ImGui::Button(session.AnimationPlaying() ? "Pause" : "Play") && ready)
            session.TogglePlayback();
        ImGui::SameLine();
        if (ImGui::Button("Play from start") && ready)
            session.RestartAnimation();
        ImGui::SameLine();
        auto loop = session.AnimationLoop();
        if (ImGui::Checkbox("Loop", &loop) && ready)
            session.SetAnimationLoop(loop);
        if (!ready)
            ImGui::PopStyleVar();
        ImGui::PopItemFlag();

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
        ImGui::PushItemFlag(ImGuiItemFlags_Disabled, !seekable);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderScalar("##Animation time", ImGuiDataType_Double, &time, &start, &duration, "") && seekable)
            session.SeekAnimation(time);
        state.scrubbingAnimation = seekable && ImGui::IsItemActive();
        ImGui::PopItemFlag();
    }
    ImGui::End();
}

void PreviewUi::DrawModelInspector(const PreviewModel& model, PreviewSession& session, const PreviewStyle& style,
    const PreviewRenderer& renderer, PreviewUiState& state)
{
    const auto filename = model.path.filename().u8string();
    ImGui::TextWrapped("%s", filename.c_str());
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", model.path.u8string().c_str());
    ImGui::Text("Meshes: %zu   Instances: %zu", model.scene.meshCount, model.scene.meshInstanceCount);
    ImGui::Text("Triangles: %zu", model.scene.indices.size() / 3);
    ImGui::Text("Source vertices: %zu   UV sets: %zu", model.scene.sourceVertexCount, model.scene.uvSetCount);
    DrawBoundsSize(model.scene.boundsMin, model.scene.boundsMax);
    ImGui::Separator();
    const auto previousNode = session.selectedNode;
    ImGui::TextUnformatted("Nodes");
    if (session.selectedNode)
    {
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear selection"))
            session.selectedNode.reset();
    }
    ImGui::PushID(&model);
    const float treeHeight = (std::max)(50.0f * DpiScale(), ImGui::GetContentRegionAvail().y * 0.4f);
    if (ImGui::BeginChild("nodes", ImVec2(0, treeHeight), true))
    {
        if (std::exchange(state.resetTreeScroll, false))
            ImGui::SetScrollY(0);
        for (const auto root : model.roots)
            DrawNode(model, root, session.selectedNode);
    }
    ImGui::EndChild();
    ImGui::PopID();
    if (previousNode != session.selectedNode)
        state.fitUv = true;

    if (const auto index = SelectedNodeIndex(model, session))
    {
        const auto& node = model.scene.nodes[*index];
        ImGui::TextWrapped("Node: %s", NodeName(node));
        const char* parentName = node.parent
            ? NodeName(model.scene.nodes[model.nodeIndices.at(*node.parent)]) : "(root)";
        ImGui::TextWrapped("Parent: %s", parentName);
        const char* mesh = !node.meshId ? "(none)" : node.meshName.empty() ? "(unnamed)" : node.meshName.c_str();
        ImGui::TextWrapped("Mesh: %s", mesh);
        ImGui::Text("Triangles: %zu", node.triangleCount);
        if (node.meshId)
        {
            ImGui::Text("Source vertices: %zu   UV sets: %zu", node.sourceVertexCount, node.uvSets.size());
            if (node.triangleCount)
                DrawBoundsSize(node.boundsMin, node.boundsMax);
            else
                ImGui::TextUnformatted("Bounds: no triangles");
        }
        DrawNodeUv(node, state);
        if (style.surface == SurfaceMode::VertexColor && style.wireframe != WireframeMode::Only && node.triangleCount)
            ImGui::Text("Vertex colors: %zu / %zu corners", node.validColorCount, node.triangleCount * 3);
        DrawNodeMaterials(model, *index, session, style, renderer, state);
    }
    else
        ImGui::TextUnformatted("Select a node to view its properties.");
}

void PreviewUi::DrawNodeUv(const SceneNode& node, PreviewUiState& state)
{
    if (node.uvSets.empty())
    {
        if (node.meshId)
        {
            ImGui::TextUnformatted("No UV sets.");
            if (!state.uvView && state.showTangentSpace && node.triangleCount)
                ImGui::TextUnformatted("Tangent and bitangent: missing");
        }
        return;
    }
    const auto choice = ChosenUvIndex(state, node);
    const auto label = [](const UvSet& set) { return set.name.empty() ? "(unnamed)" : set.name.c_str(); };
    if (ImGui::BeginCombo("UV set", label(node.uvSets[choice])))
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
    const auto& set = node.uvSets[ChosenUvIndex(state, node)];
    if (set.validCount != set.corners.size())
        ImGui::TextWrapped("UV corners: %zu / %zu valid", set.validCount, set.corners.size());
    if (set.validCount)
        ImGui::TextWrapped("U %.4g to %.4g, V %.4g to %.4g", set.min[0], set.max[0], set.min[1], set.max[1]);
    if (!state.uvView && state.showTangentSpace && node.triangleCount)
    {
        DrawDirectionAvailability("Tangent", set.tangents, set.corners.size());
        DrawDirectionAvailability("Bitangent", set.bitangents, set.corners.size());
    }
}

void PreviewUi::DrawTextureTarget(std::size_t node, std::size_t slot, MaterialMap map, const char* label,
    const TextureReference& texture, PreviewUiState& state)
{
    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight()));
    if (ImGui::IsItemVisible())
    {
        auto* draw = ImGui::GetWindowDrawList();
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        const auto clipMin = draw->GetClipRectMin();
        const auto clipMax = draw->GetClipRectMax();
        state.textureTargets.push_back({node, slot, map,
            {(std::max)(min.x, clipMin.x), (std::max)(min.y, clipMin.y)},
            {(std::min)(max.x, clipMax.x), (std::min)(max.y, clipMax.y)}});
        const auto& style = ImGui::GetStyle();
        draw->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_FrameBg), style.FrameRounding);
        draw->AddRect(min, max, ImGui::GetColorU32(ImGuiCol_Border), style.FrameRounding);
        draw->AddText(ImVec2(min.x + style.FramePadding.x, min.y + style.FramePadding.y),
            ImGui::GetColorU32(ImGuiCol_Text), label);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("PNG, JPEG or TGA");
    }
    if (map != MaterialMap::BaseColor && !texture.original.empty())
        ImGui::TextWrapped("%s (%s)", texture.original.c_str(), texture.status);
}

void PreviewUi::DrawNodeMaterials(const PreviewModel& model, std::size_t index, PreviewSession& session, const PreviewStyle& style,
    const PreviewRenderer& renderer, PreviewUiState& state)
{
    const auto& node = model.scene.nodes[index];
    if (node.materialSlots.empty())
        return;
    ImGui::Separator();
    ImGui::Text("Material slots (%zu)", node.materialSlots.size());
    ImGui::PushID(static_cast<int>(node.id));
    for (std::size_t slot = 0; slot < node.materialSlots.size(); ++slot)
    {
        if (!node.materialSlots[slot])
            continue;
        const auto& material = model.scene.materials[*node.materialSlots[slot]];
        ImGui::PushID(static_cast<int>(slot));
        if (ImGui::TreeNode("slot", "%zu  %s", slot, material.name.empty() ? "(unnamed)" : material.name.c_str()))
        {
            const auto& texture = material.texture;
            const auto& normalMap = material.normalMap;
            std::set<std::string_view> uvIssues;
            bool hasUv0 = false;
            bool baseFallback = false;
            bool assigned = false;
            const PreviewRoutedDraw* routed = nullptr;
            const auto& ranges = model.scene.ranges;
            const auto first = std::lower_bound(ranges.begin(), ranges.end(), index,
                [](const DrawRange& range, std::size_t nodeIdx) { return range.node < nodeIdx; });
            for (auto range = first; range != ranges.end() && range->node == index; ++range)
            {
                if (range->materialSlot != slot)
                    continue;
                assigned = true;
                const auto drawIndex = static_cast<std::size_t>(range - ranges.begin());
                if (!routed && drawIndex < model.routedDraws.size())
                    routed = &model.routedDraws[drawIndex];
                baseFallback |= !range->materialUv || !texture.image;
                hasUv0 |= range->materialUv.has_value();
                if (range->uvIssue)
                    uvIssues.emplace(range->uvIssue);
            }
            if (const auto* preset = session.ActiveRoutePreset(); preset && renderer.SupportsRoutedTextures())
            {
                const RouteSlot target{index, slot};
                auto values = session.RouteValues(target);
                bool changed = false;
                for (std::size_t i = 0; i < values.size(); ++i)
                {
                    const auto& parameter = preset->parameters[i];
                    auto& value = values[i];
                    if (parameter.min < parameter.max)
                        changed |= ImGui::DragScalarN(parameter.name.c_str(), ImGuiDataType_Float, value.components.data(),
                            static_cast<int>(value.type), (parameter.max - parameter.min) / 200.0f,
                            &parameter.min, &parameter.max, "%.3f");
                }
                if (changed)
                    session.SetRouteValues(target, std::move(values));
                if (!preset->parameters.empty() && ImGui::Button("Reset route parameters"))
                    session.ResetRouteValues(target);
                if (routed && !routed->sources.empty())
                    ImGui::TextWrapped("%s", routed->sources.c_str());
                if (routed && !routed->diagnostic.empty())
                    ImGui::TextWrapped("%s", routed->diagnostic.c_str());
            }
            ImGui::Text("Base color %.3f  %.3f  %.3f", material.color[0], material.color[1], material.color[2]);
            DrawTextureTarget(index, slot, MaterialMap::BaseColor, "Drop base-color map", texture, state);
            DrawTextureTarget(index, slot, MaterialMap::Normal, "Drop normal map", normalMap, state);
            if (std::string_view(normalMap.status) != "none")
            {
                if (!normalMap.image && normalMap.original.empty())
                    ImGui::TextWrapped("Normal map unavailable (%s).", normalMap.status);
                else if (normalMap.image)
                {
                    if (state.uvView || style.surface != SurfaceMode::Material)
                        ImGui::TextWrapped("Open the 3D material view to preview the normal map.");
                    else if (style.wireframe == WireframeMode::Only)
                        ImGui::TextWrapped("Set Wireframe to Off or Overlay to preview the normal map.");
                    else if (!renderer.SupportsNormalMaps())
                        ImGui::TextWrapped("Use a PBR shader to preview the normal map.");
                    else if (!state.normalMapsEnabled)
                        ImGui::TextWrapped("Normal maps are turned off.");
                }
            }
            DrawTextureTarget(index, slot, MaterialMap::Metallic, "Drop metallic map", material.metallic.texture, state);
            DrawTextureTarget(index, slot, MaterialMap::Roughness, "Drop roughness map", material.roughness.texture, state);
            if (!renderer.HasPbrMaps())
                ImGui::TextWrapped("Normal, metallic and roughness maps use PBR.");
            if (!state.textureError.empty() && state.textureErrorNode == index && state.textureErrorSlot == slot)
            {
                ImGui::PushTextWrapPos();
                ImGui::TextColored(ImVec4(1.0f, 0.51f, 0.42f, 1.0f), "%s", state.textureError.c_str());
                ImGui::PopTextWrapPos();
            }
            if (hasUv0)
            {
                const auto& name = node.uvSets.front().name;
                ImGui::TextWrapped("Material UV0 (%s).", name.empty() ? "unnamed" : name.c_str());
            }
            for (const auto issue : uvIssues)
                ImGui::TextWrapped("UV0 issue: %s", issue.data());
            if (std::string_view(texture.status) == "none")
                ImGui::TextUnformatted("No base-color texture.");
            else
            {
                ImGui::TextWrapped("Texture: %s (%s)", texture.original.c_str(), texture.status);
                if (!texture.resolved.empty())
                    ImGui::TextWrapped("Found: %s", texture.resolved.u8string().c_str());
                for (const auto& path : texture.attempted)
                    ImGui::TextWrapped("Tried: %s", path.u8string().c_str());
                if (assigned && baseFallback)
                    ImGui::TextWrapped("Affected faces use the base color.");
            }
            if (!assigned)
                ImGui::TextUnformatted("No triangles use this slot.");
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ImGui::PopID();
}

void PreviewUi::DrawUvView(int sidebar, uint width, uint height, const PreviewSession& session,
    PreviewUiState& state)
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
            ImGui::TextUnformatted("Select a mesh node with UVs.");
        else
        {
            const auto& node = model->scene.nodes[*index];
            if (node.uvSets.empty())
                ImGui::TextWrapped("%s has no UV sets.", NodeName(node));
            else
            {
                const auto& set = node.uvSets[ChosenUvIndex(state, node)];
                if (ImGui::Button("Fit UV"))
                    state.fitUv = true;
                ImGui::SameLine();
                ImGui::TextWrapped("%s / %s", NodeName(node), set.name.empty() ? "(unnamed)" : set.name.c_str());
                if (set.validCount)
                    DrawUvCanvas(set, state);
                else
                    ImGui::TextUnformatted("This UV set has no valid coordinates.");
            }
        }
    }
    ImGui::End();
}

void PreviewUi::DrawUvCanvas(const UvSet& set, PreviewUiState& state)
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
