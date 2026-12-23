#include "FbxPreviewUiTheme.h"
#include "Core/StartupProfiler.h"

#include "imgui/imgui_internal.h"

#if defined(_WIN32)
#include <Windows.h>
#endif

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace FbxViewer
{

void ApplyPreviewTheme(ImGuiStyle& style, float dpiScale)
{
    const float scale = dpiScale > 0.0f ? dpiScale : 1.0f;
    style = ImGuiStyle{};
    ImGui::StyleColorsDark(&style);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text]                  = ImVec4(0.902f, 0.925f, 0.961f, 1.00f);
    colors[ImGuiCol_TextDisabled]          = ImVec4(0.541f, 0.588f, 0.659f, 1.00f);
    colors[ImGuiCol_WindowBg]              = ImVec4(0.090f, 0.110f, 0.141f, 0.98f);
    colors[ImGuiCol_ChildBg]               = ImVec4(0.071f, 0.086f, 0.114f, 1.00f);
    colors[ImGuiCol_PopupBg]               = ImVec4(0.106f, 0.129f, 0.169f, 0.98f);
    colors[ImGuiCol_Border]                = ImVec4(0.165f, 0.200f, 0.259f, 0.85f);
    colors[ImGuiCol_BorderShadow]          = ImVec4(0.000f, 0.000f, 0.000f, 0.00f);
    colors[ImGuiCol_FrameBg]               = ImVec4(0.125f, 0.153f, 0.200f, 1.00f);
    colors[ImGuiCol_FrameBgHovered]        = ImVec4(0.165f, 0.200f, 0.267f, 1.00f);
    colors[ImGuiCol_FrameBgActive]         = ImVec4(0.196f, 0.243f, 0.322f, 1.00f);
    colors[ImGuiCol_TitleBg]               = ImVec4(0.082f, 0.102f, 0.133f, 1.00f);
    colors[ImGuiCol_TitleBgActive]         = ImVec4(0.110f, 0.137f, 0.180f, 1.00f);
    colors[ImGuiCol_TitleBgCollapsed]      = ImVec4(0.082f, 0.102f, 0.133f, 0.75f);
    colors[ImGuiCol_MenuBarBg]             = ImVec4(0.086f, 0.106f, 0.137f, 1.00f);
    colors[ImGuiCol_ScrollbarBg]           = ImVec4(0.078f, 0.094f, 0.122f, 0.85f);
    colors[ImGuiCol_ScrollbarGrab]         = ImVec4(0.204f, 0.247f, 0.318f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabHovered]  = ImVec4(0.275f, 0.329f, 0.420f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabActive]   = ImVec4(0.345f, 0.416f, 0.525f, 1.00f);
    colors[ImGuiCol_CheckMark]             = ImVec4(0.369f, 0.686f, 0.961f, 1.00f);
    colors[ImGuiCol_SliderGrab]            = ImVec4(0.290f, 0.576f, 0.839f, 1.00f);
    colors[ImGuiCol_SliderGrabActive]      = ImVec4(0.369f, 0.686f, 0.961f, 1.00f);
    colors[ImGuiCol_Button]                = ImVec4(0.157f, 0.196f, 0.259f, 1.00f);
    colors[ImGuiCol_ButtonHovered]         = ImVec4(0.212f, 0.275f, 0.369f, 1.00f);
    colors[ImGuiCol_ButtonActive]          = ImVec4(0.231f, 0.510f, 0.769f, 1.00f);
    colors[ImGuiCol_Header]                = ImVec4(0.145f, 0.180f, 0.239f, 1.00f);
    colors[ImGuiCol_HeaderHovered]         = ImVec4(0.204f, 0.267f, 0.361f, 1.00f);
    colors[ImGuiCol_HeaderActive]          = ImVec4(0.231f, 0.510f, 0.769f, 0.85f);
    colors[ImGuiCol_Separator]             = ImVec4(0.153f, 0.188f, 0.243f, 1.00f);
    colors[ImGuiCol_SeparatorHovered]      = ImVec4(0.290f, 0.576f, 0.839f, 0.78f);
    colors[ImGuiCol_SeparatorActive]       = ImVec4(0.290f, 0.576f, 0.839f, 1.00f);
    colors[ImGuiCol_Tab]                   = ImVec4(0.118f, 0.145f, 0.192f, 1.00f);
    colors[ImGuiCol_TabHovered]            = ImVec4(0.220f, 0.365f, 0.533f, 1.00f);
    colors[ImGuiCol_TabActive]             = ImVec4(0.231f, 0.510f, 0.769f, 1.00f);
    colors[ImGuiCol_TabUnfocused]          = ImVec4(0.110f, 0.133f, 0.176f, 1.00f);
    colors[ImGuiCol_TabUnfocusedActive]    = ImVec4(0.173f, 0.290f, 0.427f, 1.00f);
    colors[ImGuiCol_TextSelectedBg]        = ImVec4(0.231f, 0.510f, 0.769f, 0.40f);

    style.WindowPadding     = ImVec2(10.0f, 10.0f);
    style.FramePadding      = ImVec2(8.0f, 5.0f);
    style.ItemSpacing       = ImVec2(8.0f, 6.0f);
    style.ItemInnerSpacing  = ImVec2(6.0f, 4.0f);
    style.IndentSpacing     = 14.0f;
    style.ScrollbarSize     = 11.0f;
    style.GrabMinSize       = 10.0f;

    style.WindowBorderSize  = 1.0f;
    style.ChildBorderSize   = 1.0f;
    style.PopupBorderSize   = 1.0f;
    style.FrameBorderSize   = 0.0f;
    style.TabBorderSize     = 0.0f;

    style.WindowRounding    = 0.0f;
    style.ChildRounding     = 4.0f;
    style.FrameRounding     = 4.0f;
    style.PopupRounding     = 4.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding      = 3.0f;
    style.TabRounding       = 4.0f;

    style.ScaleAllSizes(scale);
}

void LoadInspectorFont(float pixelSize, float coverage)
{
    GA_STARTUP_SCOPE("ui.load_inspector_font", "ui");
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

namespace UiKit
{

void DrawStatusBanner(const char* text, StatusKind kind, float dpiScale)
{
    if (!text || text[0] == '\0')
        return;

    const float scale = dpiScale > 0.0f ? dpiScale : 1.0f;
    const float availWidth = ImGui::GetContentRegionAvail().x;
    if (availWidth <= 4.0f * scale)
        return;

    const float padX = 8.0f * scale;
    const float padY = 6.0f * scale;
    const float wrapWidth = (std::max)(16.0f * scale, availWidth - 2.0f * padX);
    const ImVec2 textSize = ImGui::CalcTextSize(text, nullptr, false, wrapWidth);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 boxSize(availWidth, textSize.y + 2.0f * padY);

    ImGui::Dummy(boxSize);
    if (!ImGui::IsItemVisible())
        return;

    ImU32 bgCol = IM_COL32(36, 54, 78, 175);
    ImU32 borderCol = IM_COL32(76, 130, 192, 200);
    ImU32 textCol = IM_COL32(214, 230, 248, 255);
    switch (kind)
    {
    case StatusKind::Warning:
        bgCol = IM_COL32(74, 56, 26, 185);
        borderCol = IM_COL32(206, 154, 62, 210);
        textCol = IM_COL32(248, 224, 174, 255);
        break;
    case StatusKind::Error:
        bgCol = IM_COL32(78, 30, 32, 195);
        borderCol = IM_COL32(214, 88, 82, 220);
        textCol = IM_COL32(255, 204, 196, 255);
        break;
    case StatusKind::Info:
    default:
        break;
    }

    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 end(pos.x + boxSize.x, pos.y + boxSize.y);
    const float rounding = 4.0f * scale;
    draw->AddRectFilled(pos, end, bgCol, rounding);
    draw->AddRect(pos, end, borderCol, rounding, ImDrawCornerFlags_All, 1.0f);
    draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
        ImVec2(pos.x + padX, pos.y + padY), textCol, text, nullptr, wrapWidth);
}

bool BeginSection(const char* label, bool defaultOpen)
{
    ImGui::Spacing();
    const ImGuiTreeNodeFlags flags = defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : 0;
    return ImGui::CollapsingHeader(label, flags);
}

void BeginPropertyGrid(const char* id, float labelRatio)
{
    const float availWidth = ImGui::GetContentRegionAvail().x;
    ImGui::Columns(2, id, false);
    if (availWidth > 0.0f)
        ImGui::SetColumnWidth(0, (std::max)(72.0f, availWidth * labelRatio));
}

void EndPropertyGrid()
{
    ImGui::Columns(1);
}

void PropertyText(const char* label, const char* fmt, ...)
{
    ImGui::TextDisabled("%s", label);
    ImGui::NextColumn();

    char stackBuf[512];
    va_list args;
    va_start(args, fmt);
    va_list argsCopy;
    va_copy(argsCopy, args);
    const int needed = std::vsnprintf(stackBuf, sizeof(stackBuf), fmt, args);
    va_end(args);

    if (needed >= 0 && static_cast<std::size_t>(needed) < sizeof(stackBuf))
    {
        ImGui::TextWrapped("%s", stackBuf);
    }
    else if (needed > 0)
    {
        std::vector<char> heapBuf(static_cast<std::size_t>(needed) + 1);
        std::vsnprintf(heapBuf.data(), heapBuf.size(), fmt, argsCopy);
        ImGui::TextWrapped("%s", heapBuf.data());
    }
    va_end(argsCopy);

    ImGui::NextColumn();
}

void BeginControlRow(const char* label)
{
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", label);
    ImGui::NextColumn();
    ImGui::SetNextItemWidth(-1.0f);
}

void EndControlRow()
{
    ImGui::NextColumn();
}

bool ToggleButton(const char* label, bool active, const ImVec2& size)
{
    if (active)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.231f, 0.510f, 0.769f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.278f, 0.569f, 0.835f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.196f, 0.447f, 0.690f, 1.00f));
    }
    const bool pressed = ImGui::Button(label, size);
    if (active)
        ImGui::PopStyleColor(3);
    return pressed;
}

DisabledScope::DisabledScope(bool disabled)
    : disabled_(disabled)
{
    if (disabled_)
    {
        ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
    }
}

DisabledScope::~DisabledScope()
{
    if (disabled_)
    {
        ImGui::PopStyleVar();
        ImGui::PopItemFlag();
    }
}

} // namespace UiKit
} // namespace FbxViewer
