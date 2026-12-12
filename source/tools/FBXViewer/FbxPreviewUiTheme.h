#pragma once

#include "imgui.h"

namespace FbxViewer
{

void ApplyPreviewTheme(ImGuiStyle& style, float dpiScale);
void LoadInspectorFont(float pixelSize, float coverage);

namespace UiKit
{

enum class StatusKind
{
    Info,
    Warning,
    Error
};

void DrawStatusBanner(const char* text, StatusKind kind, float dpiScale);
bool BeginSection(const char* label, bool defaultOpen = true);
void BeginPropertyGrid(const char* id, float labelRatio = 0.40f);
void EndPropertyGrid();
void PropertyText(const char* label, const char* fmt, ...);
void BeginControlRow(const char* label);
void EndControlRow();
bool ToggleButton(const char* label, bool active, const ImVec2& size = ImVec2(0.0f, 0.0f));

struct DisabledScope
{
    explicit DisabledScope(bool disabled);
    ~DisabledScope();

    DisabledScope(const DisabledScope&) = delete;
    DisabledScope& operator=(const DisabledScope&) = delete;

private:
    bool disabled_ = false;
};

} // namespace UiKit
} // namespace FbxViewer
