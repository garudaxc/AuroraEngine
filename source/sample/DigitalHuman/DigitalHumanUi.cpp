#include "DigitalHumanUi.h"
#include "PortraitStudio.h"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <Windows.h>

namespace DigitalHuman
{
namespace
{
const ImVec4 Accent(0.59f, 0.85f, 0.99f, 1.0f);
const ImVec4 Muted(0.63f, 0.70f, 0.78f, 1.0f);

bool Narrow(ImVec2 size)
{
    return size.x < 1050 || size.y < 495;
}

void Right(float width)
{
    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - width);
}

void Section(const char* caption, const char* status)
{
    ImGui::TextColored(Muted, "%s", caption);
    Right(ImGui::CalcTextSize(status).x);
    ImGui::TextColored(Accent, "%s", status);
}

bool Choice(const char* label, bool selected, float width)
{
    if (selected)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, Accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.72f, 0.90f, 1.0f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Accent);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.04f, 0.10f, 0.16f, 1));
    }
    const bool clicked = ImGui::Button(label, ImVec2(width, 0));
    if (selected)
        ImGui::PopStyleColor(4);
    return clicked;
}

bool Slider(const char* name, float& value, float lo, float hi, const char* format, float inputMax = 0)
{
    ImGui::PushID(name);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(name);
    ImGui::SameLine(ImGui::GetWindowContentRegionMin().x + ImGui::GetFontSize() * 5.8f);
    ImGui::SetNextItemWidth(-1);
    const bool changed = ImGui::SliderFloat("##value", &value, lo, hi, format);
    // ImGui 1.75 does not clamp a value typed with Ctrl + click.
    if (changed)
        value = std::clamp(value, lo, inputMax > 0 ? inputMax : hi);
    ImGui::PopID();
    return changed;
}

void MaterialControls(DigitalHumanMaterialComponent& mat)
{
    if (!ImGui::CollapsingHeader("Material controls")) return;
    const char* modes[] = {"Lit", "Albedo", "Normals", "Roughness", "AO / cavity",
                           "Thickness", "Diffuse / SSS", "Specular", "Shadows"};
    int mode = static_cast<int>(mat.debugView_);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::Combo("##material-view", &mode, modes, IM_ARRAYSIZE(modes)))
        mat.debugView_ = static_cast<DebugViewMode>(mode);
    ImGui::TextColored(Muted, "SKIN");
    Slider("Scatter", mat.sssStrength_, 0, 2, "%.2f");
    Slider("Oil", mat.oilLobeWeight_, 0, 1, "%.2f");
    Slider("Roughness", mat.roughnessMultiplier_, 0.3f, 1.8f, "%.2f");
    Slider("Detail", mat.detailNormalScale_, 0, 1.5f, "%.2f");
    ImGui::TextColored(Muted, "EYES");
    Slider("Pupils", mat.pupilScale_, 0.55f, 1.75f, "%.2f");
    Slider("Catchlight", mat.corneaCatchlight_, 0, 3, "%.2f");
    Slider("Refraction", mat.refractionDepth_, 0, 0.14f, "%.3f");
    ImGui::TextColored(Muted, "HAIR");
    Slider("Cutoff", mat.hairAlphaCutoff_, 0.2f, 0.95f, "%.2f");
    Slider("Specular", mat.hairSpecular_, 0, 2.5f, "%.3f");
    Slider("Transmission", mat.hairTransmission_, 0, 2.5f, "%.3f");
    ImGui::Checkbox("Transparent fringe", &mat.hairFringeTwoPass_);
}
} // namespace

void DigitalHumanUi::Initialize(float viewportWidth)
{
    ImGuiIO& io = ImGui::GetIO();
    std::wstring windows(MAX_PATH, L'\0');
    const UINT n = GetWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
    if (n && n < windows.size())
    {
        windows.resize(n);
        const auto font = std::filesystem::path(windows) / L"Fonts" / L"segoeui.ttf";
        std::error_code ec;
        if (std::filesystem::is_regular_file(font, ec))
            io.Fonts->AddFontFromFileTTF(font.u8string().c_str(), viewportWidth >= 1700 ? 18.0f : 16.0f);
    }

    // DigitalHuman owns its ImGui context, including the popup and scrollbar theme.
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 10;
    style.FrameRounding = style.GrabRounding = 5;
    style.WindowPadding = ImVec2(14, 13);
    style.FramePadding = ImVec2(6, 6);
    style.ItemSpacing = ImVec2(6, 8);
    style.ScrollbarSize = 8;
    style.GrabMinSize = 10;
    auto* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImVec4(0.054f, 0.072f, 0.099f, 0.95f);
    colors[ImGuiCol_Border] = colors[ImGuiCol_Separator] = ImVec4(0.25f, 0.32f, 0.4f, 0.68f);
    colors[ImGuiCol_Text] = ImVec4(0.92f, 0.95f, 1.0f, 1.0f);
    colors[ImGuiCol_FrameBg] = colors[ImGuiCol_Button] = colors[ImGuiCol_Header] =
        ImVec4(0.14f, 0.177f, 0.227f, 1);
    colors[ImGuiCol_FrameBgHovered] = colors[ImGuiCol_ButtonHovered] = colors[ImGuiCol_HeaderHovered] =
        ImVec4(0.21f, 0.30f, 0.39f, 1);
    colors[ImGuiCol_FrameBgActive] = colors[ImGuiCol_ButtonActive] = colors[ImGuiCol_HeaderActive] =
        ImVec4(0.17f, 0.26f, 0.36f, 1);
    colors[ImGuiCol_CheckMark] = colors[ImGuiCol_SliderGrabActive] = Accent;
    colors[ImGuiCol_SliderGrab] = ImVec4(0.31f, 0.55f, 0.71f, 1);
}

void DigitalHumanUi::Draw(const PortraitStudio& studio, DigitalHumanMaterialComponent& mat,
    float fps, bool& hideUi)
{
    const auto display = ImGui::GetIO().DisplaySize;
    if (!studio.Active() || display.x < 180 || display.y < 75) return;
    if (narrow_ != Narrow(display))
        compact_ = narrow_ = Narrow(display);
    const float margin = narrow_ ? 8.0f : 16.0f;
    const float font = ImGui::GetFontSize();
    const float width = (std::min)(display.x - margin * 2, compact_ ? 10.0f * font : 17.0f * font);
    ImGui::SetNextWindowPos(ImVec2(display.x - margin, margin), ImGuiCond_Always, ImVec2(1, 0));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0), ImVec2(width, display.y - 2 * margin));
    constexpr auto flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize;
    const int shot = mat.studioShot_;
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float frame = ImGui::GetFrameHeight();
    if (compact_)
    {
        if (ImGui::Begin("##shot-bar", nullptr, flags))
        {
            if (ImGui::ArrowButton("##previous", ImGuiDir_Left) && mat.onShot)
                mat.onShot(shot > 1 ? shot - 1 : studio.Count());
            ImGui::SameLine();
            char button[32];
            std::snprintf(button, sizeof(button), "Shot %02d", shot);
            if (ImGui::Button(button, ImVec2(ImGui::GetContentRegionAvail().x - frame - gap, 0)))
                compact_ = false;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open camera controls");
            ImGui::SameLine();
            if (ImGui::ArrowButton("##next", ImGuiDir_Right) && mat.onShot)
                mat.onShot(shot < studio.Count() ? shot + 1 : 1);
        }
        ImGui::End();
        return;
    }
    if (ImGui::Begin("##portrait-studio", nullptr, flags))
    {
        const float available = ImGui::GetContentRegionAvail().x;
        const float pairWidth = std::floor((available - gap) * 0.5f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("PORTRAIT STUDIO");
        Right(frame + gap + font * 3.6f);
        ImGui::TextColored(Muted, "%.0f FPS", fps);
        Right(frame);
        if (ImGui::ArrowButton("##collapse", ImGuiDir_Right)) compact_ = true;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Collapse to shot bar");
        ImGui::Separator();

        char status[96];
        std::snprintf(status, sizeof(status), "%02d    %s", shot, studio.Name(shot));
        Section("CAMERA", status);
        constexpr int perRow = 6;
        const float cell = (available - (perRow - 1) * gap) / perRow;
        for (int i = 1; i <= studio.Count(); ++i)
        {
            if ((i - 1) % perRow) ImGui::SameLine();
            char key[12];
            std::snprintf(key, sizeof(key), "%d", i);
            if (Choice(key, i == shot, cell) && mat.onShot) mat.onShot(i);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", studio.Name(i));
        }
        ImGui::Checkbox("Lock lights", &mat.lockLights_);
        Right(pairWidth);
        if (ImGui::Button("Reset view   R", ImVec2(pairWidth, 0)) && mat.onShot) mat.onShot(shot);
        ImGui::Separator();

        const char* mode = !mat.autoFocus_ ? "Manual" : mat.tracking_ ? "Tracking" : "Preset";
        std::snprintf(status, sizeof(status), "%s    %.3f m", mode, mat.focusDistance_);
        Section("FOCUS", status);
        if (Choice("Autofocus", mat.autoFocus_, pairWidth)) mat.autoFocus_ = true;
        ImGui::SameLine();
        if (Choice("Manual", !mat.autoFocus_, pairWidth)) mat.autoFocus_ = false;

        if (mat.autoFocus_)
        {
            manualShot_ = 0;
            float cm = mat.focusOffset_ * 100.0f;
            if (Slider("Focus offset", cm, -10, 10, "%+.1f cm"))
                mat.focusOffset_ = cm * 0.01f;
        }
        else
        {
            // Freeze the scale while dragging. Ctrl-click permits distances
            // outside this shot's precision range, up to the component limit.
            if (manualShot_ != shot || mat.focusDistance_ > manualRange_)
            {
                manualShot_ = shot;
                manualRange_ = std::clamp(mat.focusDistance_ * 2, 0.1f, 20.0f);
            }
            Slider("Distance", mat.focusDistance_, 0.01f, manualRange_, "%.3f m", 20.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Ctrl + click to type a distance up to 20 m");
        }
        Slider("Depth blur", mat.blurScale_, 0, 2, "%.2fx");
        Slider("Exposure", mat.exposureOffset_, -3, 3, "%+.2f EV");
        if (ImGui::Button("Reset lens", ImVec2(pairWidth, 0)))
        {
            mat.ResetLens();
            if (mat.onShot) mat.onShot(shot);
        }
        ImGui::SameLine();
        if (ImGui::Button("Hide UI   H", ImVec2(pairWidth, 0))) hideUi = true;
        MaterialControls(mat);
        ImGui::Separator();
        ImGui::TextColored(Muted, "LMB orbit    MMB pan    Wheel zoom");
        ImGui::TextColored(Muted, "1-6 shots    F focus mode    H hide");
    }
    ImGui::End();
}
} // namespace DigitalHuman
