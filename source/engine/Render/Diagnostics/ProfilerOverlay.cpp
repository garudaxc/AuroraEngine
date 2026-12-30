#include "Render/Diagnostics/ProfilerOverlay.h"

#include "Core/Profiler.h"
#include "Render/RHI/Renderer.h"
#include "imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace Aurora
{
namespace
{

ImU32 CategoryColor(ProfileCategory category, int alpha = 220)
{
    switch (category)
    {
    case ProfileCategory::Frame:       return IM_COL32(110, 120, 138, alpha);
    case ProfileCategory::Update:      return IM_COL32(72, 152, 240, alpha);
    case ProfileCategory::Animation:   return IM_COL32(96, 198, 224, alpha);
    case ProfileCategory::Skinning:    return IM_COL32(236, 178, 64, alpha);
    case ProfileCategory::Shadow:      return IM_COL32(232, 118, 72, alpha);
    case ProfileCategory::Render:      return IM_COL32(82, 196, 122, alpha);
    case ProfileCategory::PostProcess: return IM_COL32(174, 116, 232, alpha);
    case ProfileCategory::UI:          return IM_COL32(64, 212, 198, alpha);
    case ProfileCategory::Present:     return IM_COL32(148, 154, 166, alpha);
    case ProfileCategory::Resource:    return IM_COL32(224, 146, 196, alpha);
    case ProfileCategory::General:     return IM_COL32(160, 168, 180, alpha);
    case ProfileCategory::Count:       break;
    }
    return IM_COL32(160, 168, 180, alpha);
}

ImVec4 BudgetColor(double frameMs, double budgetMs)
{
    if (budgetMs <= 0.0)
        return ImVec4(0.85f, 0.88f, 0.92f, 1.0f);
    if (frameMs <= budgetMs * 1.05)
        return ImVec4(0.40f, 0.88f, 0.50f, 1.0f);
    if (frameMs <= budgetMs * 1.50)
        return ImVec4(0.95f, 0.78f, 0.30f, 1.0f);
    return ImVec4(0.96f, 0.42f, 0.36f, 1.0f);
}

void FormatCount(std::uint64_t value, char* buf, std::size_t bufSize)
{
    if (value >= 1000000000ull)
        std::snprintf(buf, bufSize, "%.2fB", static_cast<double>(value) / 1e9);
    else if (value >= 1000000ull)
        std::snprintf(buf, bufSize, "%.2fM", static_cast<double>(value) / 1e6);
    else if (value >= 1000ull)
        std::snprintf(buf, bufSize, "%.1fK", static_cast<double>(value) / 1e3);
    else
        std::snprintf(buf, bufSize, "%llu", static_cast<unsigned long long>(value));
}

void FormatBytes(std::uint64_t bytes, char* buf, std::size_t bufSize)
{
    if (bytes >= 1024ull * 1024ull * 1024ull)
        std::snprintf(buf, bufSize, "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024ull * 1024ull)
        std::snprintf(buf, bufSize, "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    else if (bytes >= 1024ull)
        std::snprintf(buf, bufSize, "%.1f KB", static_cast<double>(bytes) / 1024.0);
    else
        std::snprintf(buf, bufSize, "%llu B", static_cast<unsigned long long>(bytes));
}

const char* ActiveRendererName()
{
    const auto active = IRenderDevice::GetActiveType();
    if (!active)
        return "None";
    switch (*active)
    {
    case RendererType::DirectX11: return "DirectX 11";
    case RendererType::Vulkan:    return "Vulkan";
    case RendererType::OpenGL:    return "OpenGL";
    }
    return "Unknown";
}

void DrawMiniBarChart(const char* id, float width, float height, const std::vector<float>& values,
    float maxVal, float budgetLine, ImU32 barColor)
{
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(width, height));
    ImDrawList* draw = ImGui::GetWindowDrawList();

    draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), IM_COL32(20, 24, 32, 220));
    draw->AddRect(pos, ImVec2(pos.x + width, pos.y + height), IM_COL32(60, 70, 86, 200));

    if (values.empty() || maxVal <= 0.0f)
        return;

    const float step = width / static_cast<float>(values.size());
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        const float ratio = std::clamp(values[i] / maxVal, 0.0f, 1.0f);
        const float barH = ratio * (height - 2.0f);
        const float x0 = pos.x + static_cast<float>(i) * step;
        const float x1 = x0 + (std::max)(1.0f, step - 0.5f);
        ImU32 color = barColor;
        if (budgetLine > 0.0f)
        {
            if (values[i] > budgetLine * 1.5f)
                color = IM_COL32(242, 98, 86, 230);
            else if (values[i] > budgetLine * 1.05f)
                color = IM_COL32(240, 194, 72, 230);
        }
        draw->AddRectFilled(ImVec2(x0, pos.y + height - 1.0f - barH),
            ImVec2(x1, pos.y + height - 1.0f), color);
    }

    if (budgetLine > 0.0f && budgetLine < maxVal)
    {
        const float y = pos.y + height - 1.0f - (budgetLine / maxVal) * (height - 2.0f);
        draw->AddLine(ImVec2(pos.x, y), ImVec2(pos.x + width, y), IM_COL32(255, 255, 255, 110), 1.0f);
    }
}

void DrawNodeRecursive(const FrameSnapshot& frame, const std::vector<std::vector<std::size_t>>& children,
    std::size_t nodeIdx, double frameTotalMs)
{
    const auto& node = frame.hierarchyNodes[nodeIdx];
    const bool hasChildren = !children[nodeIdx].empty();
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
    if (!hasChildren)
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    else if (node.depth <= 1)
        flags |= ImGuiTreeNodeFlags_DefaultOpen;

    ImGui::PushID(static_cast<int>(nodeIdx));
    const bool expanded = ImGui::TreeNodeEx(node.name ? node.name : "(null)", flags);
    ImGui::NextColumn();
    ImGui::Text("%.3f", node.selfMs);
    ImGui::NextColumn();
    ImGui::Text("%.3f", node.inclusiveMs);
    ImGui::NextColumn();
    ImGui::Text("%.3f", node.avgInclusiveMs);
    ImGui::NextColumn();
    ImGui::Text("%.3f", node.peakInclusiveMs);
    ImGui::NextColumn();
    const double pct = frameTotalMs > 1e-6 ? (node.inclusiveMs * 100.0 / frameTotalMs) : 0.0;
    ImGui::Text("%.1f%%", pct);
    ImGui::NextColumn();
    ImGui::Text("%u", node.callCount);
    ImGui::NextColumn();
    ImGui::Text("%u", node.drawCalls);
    ImGui::NextColumn();
    char triBuf[32];
    FormatCount(node.triangles, triBuf, sizeof(triBuf));
    ImGui::TextUnformatted(triBuf);
    ImGui::NextColumn();

    if (expanded && hasChildren)
    {
        for (const std::size_t childIdx : children[nodeIdx])
            DrawNodeRecursive(frame, children, childIdx, frameTotalMs);
        ImGui::TreePop();
    }
    ImGui::PopID();
}

} // namespace

void ProfilerOverlay::Draw(const ProfilerOverlayLayout& layout)
{
    lastRect_ = {};
    visible_ = false;

    const std::int32_t mode = Profiler::Get().OverlayMode();
    if (mode <= 0 || layout.viewportWidth <= 0.0f || layout.viewportHeight <= 0.0f)
        return;

    visible_ = true;
    if (mode == 1)
        DrawCompactHud(layout);
    else
        DrawFullWindow(layout);
}

bool ProfilerOverlay::ContainsPoint(float x, float y, float padding) const
{
    if (!visible_ || lastRect_[2] <= lastRect_[0] || lastRect_[3] <= lastRect_[1])
        return false;
    return x >= lastRect_[0] - padding && x <= lastRect_[2] + padding &&
           y >= lastRect_[1] - padding && y <= lastRect_[3] + padding;
}

void ProfilerOverlay::DrawCompactHud(const ProfilerOverlayLayout& layout)
{
    Profiler& prof = Profiler::Get();
    const float dpi = layout.dpiScale > 0.0f ? layout.dpiScale : 1.0f;
    const float margin = 12.0f * dpi;

    ImGui::SetNextWindowPos(ImVec2(layout.viewportX + margin, layout.viewportY + margin), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.84f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoFocusOnAppearing;

    if (ImGui::Begin("Perf HUD##GaProfilerCompact", nullptr, flags))
    {
        const ImVec2 winPos = ImGui::GetWindowPos();
        const ImVec2 winSize = ImGui::GetWindowSize();
        lastRect_ = {winPos.x, winPos.y, winPos.x + winSize.x, winPos.y + winSize.y};

        if (!prof.IsEnabled())
        {
            ImGui::TextUnformatted("Profiling disabled (prof.Enabled = false).");
            ImGui::TextUnformatted("Console: stat unit | stat profiler | prof.Enabled true");
            if (ImGui::SmallButton("Enable"))
                prof.SetEnabled(true);
            ImGui::SameLine();
            if (ImGui::SmallButton("Close"))
                prof.SetOverlayMode(0);
            ImGui::End();
            return;
        }

        const FrameSnapshot* frame = prof.LatestFrame();
        const ProfilerSummary summary = prof.Summary();
        const double targetMs = 1000.0 / static_cast<double>((std::max)(15.0f, prof.TargetFps()));
        const double displayMs = frame ? frame->frameTimeMs : summary.avgFrameMs;
        const ImVec4 col = BudgetColor(displayMs, targetMs);

        ImGui::TextColored(col, "%.1f FPS  |  %.2f ms", summary.fps, displayMs);
        ImGui::SameLine();
        ImGui::TextDisabled("1%% Low %.1f  |  P95 %.2f ms", summary.onePercentLowFps, summary.p95FrameMs);

        // Mini sparkline of recent frame times (up to 120 frames).
        const std::size_t total = prof.HistoryCount();
        const std::size_t shown = (std::min)(total, std::size_t{120});
        const std::size_t start = total - shown;
        std::vector<float> times;
        times.reserve(shown);
        float maxMs = static_cast<float>(targetMs * 1.5);
        for (std::size_t i = 0; i < shown; ++i)
        {
            const FrameSnapshot* snap = prof.HistoryFrame(start + i);
            const float ms = snap ? static_cast<float>(snap->frameTimeMs) : 0.0f;
            times.push_back(ms);
            maxMs = (std::max)(maxMs, ms);
        }
        DrawMiniBarChart("##HudSpark", 260.0f * dpi, 34.0f * dpi, times, maxMs,
            static_cast<float>(targetMs), IM_COL32(82, 196, 122, 230));

        if (frame)
        {
            const auto& cat = frame->categoryMs;
            const double renderTotal = cat[static_cast<std::size_t>(ProfileCategory::Render)] +
                cat[static_cast<std::size_t>(ProfileCategory::Shadow)] +
                cat[static_cast<std::size_t>(ProfileCategory::Skinning)] +
                cat[static_cast<std::size_t>(ProfileCategory::PostProcess)];
            ImGui::Text("CPU ms: Upd %.2f | Rnd %.2f | UI %.2f | Prs %.2f",
                cat[static_cast<std::size_t>(ProfileCategory::Update)],
                renderTotal,
                cat[static_cast<std::size_t>(ProfileCategory::UI)],
                cat[static_cast<std::size_t>(ProfileCategory::Present)]);

            const auto& rs = frame->renderStats;
            if (rs.gpuStageCount > 0)
            {
                std::string gpuLine = "GPU ms:";
                char part[64];
                for (std::uint32_t i = 0; i < rs.gpuStageCount; ++i)
                {
                    std::snprintf(part, sizeof(part), "  %s %.2f",
                        rs.gpuStageNames[i] ? rs.gpuStageNames[i] : "Stage", rs.gpuStageMs[i]);
                    gpuLine += part;
                }
                ImGui::TextUnformatted(gpuLine.c_str());
            }

            char triBuf[32], vertBuf[32], upBuf[32], uiTriBuf[32];
            FormatCount(rs.triangles, triBuf, sizeof(triBuf));
            FormatCount(rs.vertices, vertBuf, sizeof(vertBuf));
            FormatBytes(rs.bufferUploadBytes, upBuf, sizeof(upBuf));
            FormatCount(rs.uiTriangles, uiTriBuf, sizeof(uiTriBuf));

            ImGui::Text("Draws: %u (idx %u, inst %u) | CS: %u | Pass: %u",
                rs.drawCalls, rs.drawIndexedCalls, rs.drawInstancedCalls,
                rs.computeDispatches, rs.renderPasses);
            ImGui::Text("Tris: %s | Verts: %s | Upload: %s",
                triBuf, vertBuf, upBuf);
            ImGui::TextDisabled("UI: %u draws, %s tris | RHI: %s",
                rs.uiDrawCalls, uiTriBuf, ActiveRendererName());
        }

        const MemoryStats mem = prof.GetMemoryStats();
        if (mem.valid)
        {
            char wsBuf[32], pkBuf[32];
            FormatBytes(mem.workingSetBytes, wsBuf, sizeof(wsBuf));
            FormatBytes(mem.peakWorkingSetBytes, pkBuf, sizeof(pkBuf));
            ImGui::TextDisabled("Mem: %s (Peak %s)", wsBuf, pkBuf);
        }

        if (ImGui::SmallButton(prof.IsPaused() ? "Resume" : "Pause"))
            prof.SetPaused(!prof.IsPaused());
        ImGui::SameLine();
        if (ImGui::SmallButton("Profiler >>"))
            prof.SetOverlayMode(2);
        ImGui::SameLine();
        if (ImGui::SmallButton("Close"))
            prof.SetOverlayMode(0);
    }
    ImGui::End();
}

void ProfilerOverlay::DrawFullWindow(const ProfilerOverlayLayout& layout)
{
    Profiler& prof = Profiler::Get();
    const float dpi = layout.dpiScale > 0.0f ? layout.dpiScale : 1.0f;
    const float margin = 16.0f * dpi;
    const float defaultW = (std::min)(920.0f * dpi, (std::max)(360.0f, layout.viewportWidth - 2.0f * margin));
    const float defaultH = (std::min)(560.0f * dpi, (std::max)(260.0f, layout.viewportHeight - 2.0f * margin));

    ImGui::SetNextWindowPos(ImVec2(layout.viewportX + margin, layout.viewportY + margin), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(defaultW, defaultH), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.94f);

    if (ImGui::Begin("GaEngine Profiler##GaProfilerFull", nullptr, ImGuiWindowFlags_NoSavedSettings))
    {
        const ImVec2 winPos = ImGui::GetWindowPos();
        const ImVec2 winSize = ImGui::GetWindowSize();
        lastRect_ = {winPos.x, winPos.y, winPos.x + winSize.x, winPos.y + winSize.y};

        if (!prof.IsEnabled())
        {
            ImGui::TextUnformatted("Profiling collection is disabled (prof.Enabled = false).");
            ImGui::TextUnformatted("Enable with console command 'prof.Enabled true' or 'stat profiler'.");
            if (ImGui::Button("Enable Profiling"))
                prof.SetEnabled(true);
            ImGui::SameLine();
            if (ImGui::Button("Close"))
                prof.SetOverlayMode(0);
            ImGui::End();
            return;
        }

        // Toolbar
        if (ImGui::Button(prof.IsPaused() ? "Resume" : "Pause"))
        {
            const bool nextPause = !prof.IsPaused();
            prof.SetPaused(nextPause);
            if (!nextPause)
                selectedFrameIndex_.reset();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset"))
        {
            prof.ResetHistory();
            selectedFrameIndex_.reset();
        }
        ImGui::SameLine();
        if (ImGui::Button("Compact HUD"))
            prof.SetOverlayMode(1);
        ImGui::SameLine();
        if (ImGui::Button("Close"))
            prof.SetOverlayMode(0);

        ImGui::SameLine();
        ImGui::TextDisabled("  Target:");
        ImGui::SameLine();
        const float currentTarget = prof.TargetFps();
        constexpr float kTargets[] = {30.0f, 60.0f, 120.0f, 144.0f};
        for (float t : kTargets)
        {
            char lbl[16];
            std::snprintf(lbl, sizeof(lbl), "%.0f", t);
            const bool selected = std::fabs(currentTarget - t) < 0.5f;
            if (selected)
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.52f, 0.85f, 1.0f));
            if (ImGui::SmallButton(lbl))
                prof.SetTargetFps(t);
            if (selected)
                ImGui::PopStyleColor();
            ImGui::SameLine();
        }

        const FrameSnapshot* activeFrame = selectedFrameIndex_
            ? prof.FindFrameByIndex(*selectedFrameIndex_)
            : prof.LatestFrame();
        if (!activeFrame)
        {
            selectedFrameIndex_.reset();
            activeFrame = prof.LatestFrame();
        }

        if (selectedFrameIndex_ && activeFrame)
        {
            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.30f, 1.0f), "  Inspecting Frame #%llu",
                static_cast<unsigned long long>(activeFrame->frameIndex));
            ImGui::SameLine();
            if (ImGui::SmallButton("Live"))
            {
                selectedFrameIndex_.reset();
                prof.SetPaused(false);
            }
        }
        else
        {
            ImGui::TextDisabled("  %s", prof.IsPaused() ? "Paused" : "Live");
        }

        const ProfilerSummary summary = prof.Summary();
        const double targetMs = 1000.0 / static_cast<double>((std::max)(15.0f, prof.TargetFps()));
        if (activeFrame)
        {
            ImGui::TextColored(BudgetColor(activeFrame->frameTimeMs, targetMs),
                "Frame #%llu: %.2f ms (%.1f FPS)   |   Avg: %.2f ms   P95: %.2f ms   1%% Low: %.1f FPS   Min/Max: %.2f / %.2f ms",
                static_cast<unsigned long long>(activeFrame->frameIndex),
                activeFrame->frameTimeMs,
                summary.fps,
                summary.avgFrameMs,
                summary.p95FrameMs,
                summary.onePercentLowFps,
                summary.minFrameMs,
                summary.maxFrameMs);
        }

        const float graphWidth = (std::max)(200.0f, ImGui::GetContentRegionAvail().x);
        DrawFrameHistoryGraph(graphWidth, 104.0f * dpi, activeFrame ? activeFrame->frameIndex : 0);

        if (!activeFrame)
        {
            ImGui::TextUnformatted("Waiting for first captured frame...");
            ImGui::End();
            return;
        }

        if (ImGui::BeginTabBar("ProfilerTabs"))
        {
            if (ImGui::BeginTabItem("CPU Profiler"))
            {
                DrawCpuTab(*activeFrame, dpi);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Render & GPU"))
            {
                DrawRenderTab(*activeFrame, dpi);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("System"))
            {
                DrawSystemTab(*activeFrame);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

void ProfilerOverlay::DrawFrameHistoryGraph(float width, float height, std::uint64_t activeFrameIndex)
{
    Profiler& prof = Profiler::Get();
    const std::size_t count = prof.HistoryCount();
    const double targetMs = 1000.0 / static_cast<double>((std::max)(15.0f, prof.TargetFps()));
    double maxMs = targetMs * 2.0;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (const FrameSnapshot* snap = prof.HistoryFrame(i))
            maxMs = (std::max)(maxMs, snap->frameTimeMs);
    }

    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##FrameHistoryGraph", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked(0);

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), IM_COL32(18, 22, 30, 255));
    draw->AddRect(pos, ImVec2(pos.x + width, pos.y + height), IM_COL32(60, 72, 90, 255));

    const float barStep = width / static_cast<float>(Profiler::HistoryCapacity);
    const std::size_t offset = Profiler::HistoryCapacity - count;

    std::size_t hoveredIdx = Profiler::HistoryCapacity;
    if (hovered)
    {
        const float relX = ImGui::GetMousePos().x - pos.x;
        const int slot = static_cast<int>(relX / barStep);
        if (slot >= static_cast<int>(offset) && slot < static_cast<int>(Profiler::HistoryCapacity))
            hoveredIdx = static_cast<std::size_t>(slot - static_cast<int>(offset));
    }

    constexpr std::array<ProfileCategory, 8> kStackOrder{
        ProfileCategory::Update,
        ProfileCategory::Animation,
        ProfileCategory::Skinning,
        ProfileCategory::Shadow,
        ProfileCategory::Render,
        ProfileCategory::PostProcess,
        ProfileCategory::UI,
        ProfileCategory::Present,
    };

    for (std::size_t i = 0; i < count; ++i)
    {
        const FrameSnapshot* snap = prof.HistoryFrame(i);
        if (!snap)
            continue;
        const float x0 = pos.x + static_cast<float>(offset + i) * barStep;
        const float x1 = x0 + (std::max)(1.0f, barStep - 0.5f);

        float curY = pos.y + height - 1.0f;
        double stackedMs = 0.0;
        for (const ProfileCategory cat : kStackOrder)
        {
            const double catMs = snap->categoryMs[static_cast<std::size_t>(cat)];
            if (catMs <= 0.0)
                continue;
            const float segH = static_cast<float>((catMs / maxMs) * (height - 4.0f));
            const float nextY = (std::max)(pos.y + 1.0f, curY - segH);
            draw->AddRectFilled(ImVec2(x0, nextY), ImVec2(x1, curY), CategoryColor(cat, 220));
            curY = nextY;
            stackedMs += catMs;
        }
        // Uncategorized remainder up to frameTimeMs.
        if (snap->frameTimeMs > stackedMs + 0.01)
        {
            const float remH = static_cast<float>(((snap->frameTimeMs - stackedMs) / maxMs) * (height - 4.0f));
            const float nextY = (std::max)(pos.y + 1.0f, curY - remH);
            draw->AddRectFilled(ImVec2(x0, nextY), ImVec2(x1, curY), IM_COL32(90, 98, 114, 180));
        }

        if (snap->frameIndex == activeFrameIndex)
        {
            draw->AddRect(ImVec2(x0, pos.y + 1.0f), ImVec2(x1, pos.y + height - 1.0f),
                IM_COL32(255, 224, 102, 255), 0.0f, 0, 1.5f);
        }
    }

    // Reference lines: 1x and 2x target frame budget.
    auto drawRefLine = [&](double ms, const char* label, ImU32 color) {
        if (ms <= 0.0 || ms >= maxMs)
            return;
        const float y = pos.y + height - 1.0f - static_cast<float>((ms / maxMs) * (height - 4.0f));
        draw->AddLine(ImVec2(pos.x, y), ImVec2(pos.x + width, y), color, 1.0f);
        draw->AddText(ImVec2(pos.x + 4.0f, y - ImGui::GetTextLineHeight()), color, label);
    };
    char buf1[32], buf2[32];
    std::snprintf(buf1, sizeof(buf1), "%.1f ms (%.0f FPS)", targetMs, prof.TargetFps());
    std::snprintf(buf2, sizeof(buf2), "%.1f ms (%.0f FPS)", targetMs * 2.0, prof.TargetFps() * 0.5f);
    drawRefLine(targetMs, buf1, IM_COL32(120, 225, 145, 165));
    drawRefLine(targetMs * 2.0, buf2, IM_COL32(245, 185, 90, 165));

    if (hoveredIdx < count)
    {
        if (const FrameSnapshot* snap = prof.HistoryFrame(hoveredIdx))
        {
            if (clicked)
            {
                selectedFrameIndex_ = snap->frameIndex;
                prof.SetPaused(true);
            }
            char triBuf[32];
            FormatCount(snap->renderStats.triangles, triBuf, sizeof(triBuf));
            ImGui::BeginTooltip();
            ImGui::Text("Frame #%llu  (click to inspect)", static_cast<unsigned long long>(snap->frameIndex));
            ImGui::Text("Time: %.2f ms  |  Draws: %u  |  Tris: %s",
                snap->frameTimeMs, snap->renderStats.drawCalls, triBuf);
            ImGui::EndTooltip();
        }
    }
}

void ProfilerOverlay::DrawCpuTab(const FrameSnapshot& frame, float dpiScale)
{
    const float availW = (std::max)(200.0f, ImGui::GetContentRegionAvail().x);
    DrawFlameTimeline(frame, availW, dpiScale);

    ImGui::Separator();
    ImGui::RadioButton("Call Hierarchy", &cpuViewMode_, 0);
    ImGui::SameLine();
    ImGui::RadioButton("Flat Hotspots", &cpuViewMode_, 1);

    ImGui::BeginChild("##CpuTableScroll", ImVec2(0.0f, 0.0f), false, ImGuiWindowFlags_HorizontalScrollbar);
    if (cpuViewMode_ == 0)
        DrawHierarchyTable(frame, dpiScale);
    else
        DrawHotspotsTable(frame, dpiScale);
    ImGui::EndChild();
}

void ProfilerOverlay::DrawFlameTimeline(const FrameSnapshot& frame, float width, float dpiScale)
{
    std::uint16_t maxDepth = 0;
    std::int64_t maxEndNs = static_cast<std::int64_t>(frame.frameTimeMs * 1e6);
    for (const auto& ev : frame.events)
    {
        maxDepth = (std::max)(maxDepth, ev.depth);
        maxEndNs = (std::max)(maxEndNs, ev.endNs);
    }
    if (maxEndNs <= 0 || frame.events.empty())
    {
        ImGui::TextDisabled("No CPU scope events recorded in this frame.");
        return;
    }

    const int rows = static_cast<int>((std::min<std::uint16_t>)(maxDepth, 7)) + 1;
    const float rowH = 18.0f * dpiScale;
    const float height = static_cast<float>(rows) * (rowH + 2.0f) + 6.0f;

    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##FlameTimeline", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetMousePos();

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), IM_COL32(22, 26, 34, 255));
    draw->AddRect(pos, ImVec2(pos.x + width, pos.y + height), IM_COL32(60, 70, 86, 200));

    const double invTotal = 1.0 / static_cast<double>(maxEndNs);
    const ProfileEvent* hoveredEvent = nullptr;

    for (const auto& ev : frame.events)
    {
        if (ev.depth >= static_cast<std::uint16_t>(rows))
            continue;
        const float x0 = pos.x + 2.0f + static_cast<float>(ev.startNs * invTotal) * (width - 4.0f);
        const float x1 = (std::max)(x0 + 2.0f,
            pos.x + 2.0f + static_cast<float>(ev.endNs * invTotal) * (width - 4.0f));
        const float y0 = pos.y + 3.0f + static_cast<float>(ev.depth) * (rowH + 2.0f);
        const float y1 = y0 + rowH;

        const bool hit = hovered && mouse.x >= x0 && mouse.x <= x1 && mouse.y >= y0 && mouse.y <= y1;
        if (hit)
            hoveredEvent = &ev;

        const ImU32 fill = CategoryColor(ev.category, hit ? 255 : 210);
        draw->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), fill, 2.0f);
        draw->AddRect(ImVec2(x0, y0), ImVec2(x1, y1),
            hit ? IM_COL32(255, 255, 255, 255) : IM_COL32(0, 0, 0, 120), 2.0f);

        if ((x1 - x0) > 42.0f * dpiScale && ev.name)
        {
            draw->PushClipRect(ImVec2(x0 + 2.0f, y0), ImVec2(x1 - 2.0f, y1), true);
            draw->AddText(ImVec2(x0 + 4.0f, y0 + 1.0f), IM_COL32(250, 252, 255, 255), ev.name);
            draw->PopClipRect();
        }
    }

    if (hoveredEvent)
    {
        const double durMs = static_cast<double>(hoveredEvent->endNs - hoveredEvent->startNs) * 1e-6;
        const double pct = frame.frameTimeMs > 1e-6 ? (durMs * 100.0 / frame.frameTimeMs) : 0.0;
        char triBuf[32];
        FormatCount(hoveredEvent->triangles, triBuf, sizeof(triBuf));
        ImGui::BeginTooltip();
        ImGui::Text("%s  [%s]", hoveredEvent->name ? hoveredEvent->name : "(null)",
            ProfileCategoryName(hoveredEvent->category));
        ImGui::Text("Duration: %.3f ms (%.1f%% of frame)", durMs, pct);
        if (hoveredEvent->drawCalls > 0 || hoveredEvent->computeDispatches > 0)
            ImGui::Text("Draws: %u | Compute: %u | Tris: %s",
                hoveredEvent->drawCalls, hoveredEvent->computeDispatches, triBuf);
        ImGui::EndTooltip();
    }
}

void ProfilerOverlay::DrawHierarchyTable(const FrameSnapshot& frame, float dpiScale)
{
    const std::size_t n = frame.hierarchyNodes.size();
    if (n == 0)
    {
        ImGui::TextDisabled("No hierarchy data.");
        return;
    }

    std::vector<std::vector<std::size_t>> children(n);
    std::vector<std::size_t> roots;
    for (std::size_t i = 0; i < n; ++i)
    {
        const std::int32_t parent = frame.hierarchyNodes[i].parentNode;
        if (parent >= 0 && static_cast<std::size_t>(parent) < n)
            children[static_cast<std::size_t>(parent)].push_back(i);
        else
            roots.push_back(i);
    }

    ImGui::Columns(9, "HierarchyCols", true);
    ImGui::SetColumnWidth(0, 260.0f * dpiScale);
    ImGui::SetColumnWidth(1, 74.0f * dpiScale);
    ImGui::SetColumnWidth(2, 74.0f * dpiScale);
    ImGui::SetColumnWidth(3, 74.0f * dpiScale);
    ImGui::SetColumnWidth(4, 74.0f * dpiScale);
    ImGui::SetColumnWidth(5, 62.0f * dpiScale);
    ImGui::SetColumnWidth(6, 58.0f * dpiScale);
    ImGui::SetColumnWidth(7, 62.0f * dpiScale);

    constexpr const char* headers[] = {"Scope", "Self ms", "Incl ms", "Avg ms", "Peak ms", "% Frame", "Calls", "Draws", "Tris"};
    for (const char* h : headers)
    {
        ImGui::TextDisabled("%s", h);
        ImGui::NextColumn();
    }
    ImGui::Separator();

    for (const std::size_t root : roots)
        DrawNodeRecursive(frame, children, root, frame.frameTimeMs);
    ImGui::Columns(1);
}

void ProfilerOverlay::DrawHotspotsTable(const FrameSnapshot& frame, float dpiScale)
{
    std::vector<const AggregatedScope*> sorted;
    sorted.reserve(frame.flatHotspots.size());
    for (const auto& entry : frame.flatHotspots)
        sorted.push_back(&entry);

    auto compare = [&](const AggregatedScope* a, const AggregatedScope* b) -> bool {
        bool less = false;
        switch (sortColumn_)
        {
        case 0:
            less = std::strcmp(a->name ? a->name : "", b->name ? b->name : "") < 0;
            break;
        case 1: less = a->selfMs < b->selfMs; break;
        case 2: less = a->inclusiveMs < b->inclusiveMs; break;
        case 3: less = a->avgInclusiveMs < b->avgInclusiveMs; break;
        case 4: less = a->peakInclusiveMs < b->peakInclusiveMs; break;
        case 5: less = a->callCount < b->callCount; break;
        case 6: less = a->drawCalls < b->drawCalls; break;
        case 7: less = a->triangles < b->triangles; break;
        default: less = a->selfMs < b->selfMs; break;
        }
        return sortDescending_ ? !less : less;
    };
    std::sort(sorted.begin(), sorted.end(), compare);

    ImGui::Columns(8, "HotspotCols", true);
    ImGui::SetColumnWidth(0, 260.0f * dpiScale);
    ImGui::SetColumnWidth(1, 78.0f * dpiScale);
    ImGui::SetColumnWidth(2, 78.0f * dpiScale);
    ImGui::SetColumnWidth(3, 78.0f * dpiScale);
    ImGui::SetColumnWidth(4, 78.0f * dpiScale);
    ImGui::SetColumnWidth(5, 62.0f * dpiScale);
    ImGui::SetColumnWidth(6, 66.0f * dpiScale);

    constexpr const char* headers[] = {"Function", "Self ms", "Incl ms", "Avg ms", "Peak ms", "Calls", "Draws", "Tris"};
    for (int col = 0; col < 8; ++col)
    {
        if (ImGui::Selectable(headers[col], sortColumn_ == col))
        {
            if (sortColumn_ == col)
                sortDescending_ = !sortDescending_;
            else
            {
                sortColumn_ = col;
                sortDescending_ = (col != 0);
            }
        }
        ImGui::NextColumn();
    }
    ImGui::Separator();

    for (const AggregatedScope* entry : sorted)
    {
        ImGui::TextUnformatted(entry->name ? entry->name : "(null)");
        ImGui::NextColumn();
        ImGui::Text("%.3f", entry->selfMs);
        ImGui::NextColumn();
        ImGui::Text("%.3f", entry->inclusiveMs);
        ImGui::NextColumn();
        ImGui::Text("%.3f", entry->avgInclusiveMs);
        ImGui::NextColumn();
        ImGui::Text("%.3f", entry->peakInclusiveMs);
        ImGui::NextColumn();
        ImGui::Text("%u", entry->callCount);
        ImGui::NextColumn();
        ImGui::Text("%u", entry->drawCalls);
        ImGui::NextColumn();
        char triBuf[32];
        FormatCount(entry->triangles, triBuf, sizeof(triBuf));
        ImGui::TextUnformatted(triBuf);
        ImGui::NextColumn();
    }
    ImGui::Columns(1);
}

void ProfilerOverlay::DrawRenderTab(const FrameSnapshot& frame, float dpiScale)
{
    const auto& rs = frame.renderStats;
    char triBuf[32], lineBuf[32], ptBuf[32], vertBuf[32], instBuf[32], upBuf[32], uiTriBuf[32], uiVertBuf[32];
    FormatCount(rs.triangles, triBuf, sizeof(triBuf));
    FormatCount(rs.lines, lineBuf, sizeof(lineBuf));
    FormatCount(rs.points, ptBuf, sizeof(ptBuf));
    FormatCount(rs.vertices, vertBuf, sizeof(vertBuf));
    FormatCount(rs.instances, instBuf, sizeof(instBuf));
    FormatBytes(rs.bufferUploadBytes, upBuf, sizeof(upBuf));
    FormatCount(rs.uiTriangles, uiTriBuf, sizeof(uiTriBuf));
    FormatCount(rs.uiVertices, uiVertBuf, sizeof(uiVertBuf));

    ImGui::Columns(2, "RenderStatsCols", true);
    ImGui::Text("Draw Calls: %u", rs.drawCalls);
    ImGui::Text("  Indexed: %u  |  Non-Indexed: %u  |  Instanced: %u",
        rs.drawIndexedCalls, rs.drawNonIndexedCalls, rs.drawInstancedCalls);
    ImGui::Text("Compute Dispatches: %u", rs.computeDispatches);
    ImGui::Text("Render Passes: %u", rs.renderPasses);
    ImGui::Text("Triangles: %s  |  Lines: %s  |  Points: %s", triBuf, lineBuf, ptBuf);
    ImGui::Text("Vertices: %s  |  Instances: %s", vertBuf, instBuf);
    ImGui::NextColumn();
    ImGui::Text("Shader Binds: %u  |  Texture Binds: %u", rs.shaderBinds, rs.textureBinds);
    ImGui::Text("Pipeline State Changes: %u", rs.pipelineStateChanges);
    ImGui::Text("Buffer Updates: %u  (%s)", rs.bufferUpdates, upBuf);
    ImGui::Text("UI Overlay: %u draws, %s tris, %s verts", rs.uiDrawCalls, uiTriBuf, uiVertBuf);
    ImGui::Text("Present Queued: %llu  |  Skipped: %llu",
        static_cast<unsigned long long>(rs.presentQueued),
        static_cast<unsigned long long>(rs.presentSkipped));
    ImGui::Columns(1);

    if (rs.gpuStageCount > 0)
    {
        ImGui::Separator();
        ImGui::TextUnformatted("GPU Stage Times:");
        for (std::uint32_t i = 0; i < rs.gpuStageCount; ++i)
        {
            ImGui::Text("  %-16s  %.3f ms",
                rs.gpuStageNames[i] ? rs.gpuStageNames[i] : "Stage", rs.gpuStageMs[i]);
        }
    }

    // Draw Calls & Triangles trend sparklines.
    Profiler& prof = Profiler::Get();
    const std::size_t total = prof.HistoryCount();
    const std::size_t shown = (std::min)(total, std::size_t{120});
    const std::size_t start = total - shown;
    std::vector<float> drawHist, triHist;
    drawHist.reserve(shown);
    triHist.reserve(shown);
    float maxDraws = 1.0f;
    float maxTris = 1.0f;
    for (std::size_t i = 0; i < shown; ++i)
    {
        const FrameSnapshot* snap = prof.HistoryFrame(start + i);
        const float d = snap ? static_cast<float>(snap->renderStats.drawCalls) : 0.0f;
        const float t = snap ? static_cast<float>(snap->renderStats.triangles) : 0.0f;
        drawHist.push_back(d);
        triHist.push_back(t);
        maxDraws = (std::max)(maxDraws, d);
        maxTris = (std::max)(maxTris, t);
    }

    ImGui::Separator();
    const float halfW = (std::max)(120.0f, (ImGui::GetContentRegionAvail().x - 12.0f * dpiScale) * 0.5f);
    ImGui::BeginGroup();
    ImGui::TextDisabled("Draw Calls (120f)");
    DrawMiniBarChart("##DrawTrend", halfW, 42.0f * dpiScale, drawHist, maxDraws, 0.0f, IM_COL32(72, 152, 240, 220));
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextDisabled("Triangles (120f)");
    DrawMiniBarChart("##TriTrend", halfW, 42.0f * dpiScale, triHist, maxTris, 0.0f, IM_COL32(236, 178, 64, 220));
    ImGui::EndGroup();

    ImGui::Separator();
    ImGui::TextUnformatted("Per-Pass Render Breakdown (Scopes with Draw / Compute):");
    ImGui::BeginChild("##PassBreakdownScroll", ImVec2(0.0f, 0.0f), false, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::Columns(6, "PassCols", true);
    ImGui::SetColumnWidth(0, 260.0f * dpiScale);
    ImGui::SetColumnWidth(1, 80.0f * dpiScale);
    ImGui::SetColumnWidth(2, 66.0f * dpiScale);
    ImGui::SetColumnWidth(3, 72.0f * dpiScale);
    ImGui::SetColumnWidth(4, 96.0f * dpiScale);
    ImGui::TextDisabled("Scope"); ImGui::NextColumn();
    ImGui::TextDisabled("CPU ms"); ImGui::NextColumn();
    ImGui::TextDisabled("Draws"); ImGui::NextColumn();
    ImGui::TextDisabled("Compute"); ImGui::NextColumn();
    ImGui::TextDisabled("Triangles"); ImGui::NextColumn();
    ImGui::TextDisabled("%% of Tris"); ImGui::NextColumn();
    ImGui::Separator();

    for (const auto& node : frame.hierarchyNodes)
    {
        if (node.drawCalls == 0 && node.computeDispatches == 0)
            continue;
        ImGui::Text("%*s%s", static_cast<int>(node.depth) * 2, "", node.name ? node.name : "(null)");
        ImGui::NextColumn();
        ImGui::Text("%.3f", node.inclusiveMs);
        ImGui::NextColumn();
        ImGui::Text("%u", node.drawCalls);
        ImGui::NextColumn();
        ImGui::Text("%u", node.computeDispatches);
        ImGui::NextColumn();
        char passTriBuf[32];
        FormatCount(node.triangles, passTriBuf, sizeof(passTriBuf));
        ImGui::TextUnformatted(passTriBuf);
        ImGui::NextColumn();
        const double pct = rs.triangles > 0 ? (static_cast<double>(node.triangles) * 100.0 / static_cast<double>(rs.triangles)) : 0.0;
        ImGui::Text("%.1f%%", pct);
        ImGui::NextColumn();
    }
    ImGui::Columns(1);
    ImGui::EndChild();
}

void ProfilerOverlay::DrawSystemTab(const FrameSnapshot& frame)
{
    ImGui::Text("Active RHI: %s", ActiveRendererName());
    if (GRenderDevice)
    {
        uint w = 0, h = 0;
        GRenderDevice->GetFrameBufferSize(w, h);
        ImGui::Text("Framebuffer: %ux%u", w, h);
        ImGui::Text("Device Generation: %llu",
            static_cast<unsigned long long>(GRenderDevice->GetDeviceGeneration()));
    }

    ImGui::Separator();
    const MemoryStats mem = Profiler::Get().GetMemoryStats();
    if (mem.valid)
    {
        char wsBuf[32], pkBuf[32], prBuf[32];
        FormatBytes(mem.workingSetBytes, wsBuf, sizeof(wsBuf));
        FormatBytes(mem.peakWorkingSetBytes, pkBuf, sizeof(pkBuf));
        FormatBytes(mem.privateBytes, prBuf, sizeof(prBuf));
        ImGui::Text("Working Set: %s", wsBuf);
        ImGui::Text("Peak Working Set: %s", pkBuf);
        ImGui::Text("Private Bytes: %s", prBuf);
    }
    else
    {
        ImGui::TextDisabled("Process memory stats unavailable on this platform.");
    }

    ImGui::Separator();
    ImGui::Text("Events in Frame: %zu / %zu", frame.events.size(), Profiler::MaxEventsPerFrame);
    ImGui::Text("Dropped Events: %u", frame.droppedEvents);
    ImGui::Text("History Buffer: %zu / %zu frames", Profiler::Get().HistoryCount(), Profiler::HistoryCapacity);
}

} // namespace Aurora
