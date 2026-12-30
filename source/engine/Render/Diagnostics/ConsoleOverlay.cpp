#include "Render/Diagnostics/ConsoleOverlay.h"

#include "Core/CmdSystem.h"
#include "imgui.h"

#include <algorithm>

namespace Aurora
{
namespace
{
constexpr auto PopupName = "Console";
constexpr std::size_t OutputLimit = 1024;
constexpr std::size_t HistoryLimit = 100;
}

void ConsoleOverlay::Toggle()
{
    open_ = !open_;
    focusInput_ = open_;
}

float ConsoleOverlay::Draw()
{
    const bool popupOpen = ImGui::IsPopupOpen(PopupName);
    if (!open_)
    {
        if (popupOpen && ImGui::BeginPopupModal(PopupName))
        {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        return 0.0f;
    }

    if (!popupOpen)
        ImGui::OpenPopup(PopupName);
    const auto display = ImGui::GetIO().DisplaySize;
    const float height = std::min(display.y, std::max(display.y * 0.5f, ImGui::GetFrameHeight() * 5.0f));
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(display.x, height));
    ImGui::SetNextWindowBgAlpha(1.0f);
    const auto flags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::BeginPopupModal(PopupName, nullptr, flags))
    {
        if (ImGui::BeginChild("Console output", ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing()),
            false, ImGuiWindowFlags_HorizontalScrollbar))
        {
            ImGuiListClipper clipper(static_cast<int>(output_.size()), ImGui::GetTextLineHeightWithSpacing());
            while (clipper.Step())
            {
                for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index)
                {
                    const auto& line = output_[index];
                    if (line.error)
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.55f, 0.46f, 1.0f));
                    ImGui::TextUnformatted(line.text.c_str());
                    if (line.error)
                        ImGui::PopStyleColor();
                }
            }
            if (scrollToBottom_)
            {
                ImGui::SetScrollHereY(1.0f);
                scrollToBottom_ = false;
            }
        }
        ImGui::EndChild();

        if (focusInput_)
        {
            ImGui::SetKeyboardFocusHere();
            focusInput_ = false;
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##Console input", "Enter a command or type help",
            input_.data(), input_.size(), ImGuiInputTextFlags_EnterReturnsTrue |
            ImGuiInputTextFlags_CallbackCompletion | ImGuiInputTextFlags_CallbackHistory, EditInput, this))
        {
            Submit();
            ImGui::SetKeyboardFocusHere(-1);
        }
        ImGui::EndPopup();
    }
    return height;
}

int ConsoleOverlay::EditInput(ImGuiInputTextCallbackData* data)
{
    auto& overlay = *static_cast<ConsoleOverlay*>(data->UserData);
    if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion)
        overlay.Complete(*data);
    else if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory)
        overlay.Recall(*data);
    return 0;
}

void ConsoleOverlay::Complete(ImGuiInputTextCallbackData& data)
{
    const std::string_view input(data.Buf, data.BufTextLen);
    const auto first = input.find_first_not_of(" \t");
    const auto start = first == std::string_view::npos ? static_cast<std::size_t>(data.CursorPos) : first;
    const auto end = input.find_first_of(" \t", start);
    const auto cursor = static_cast<std::size_t>(data.CursorPos);
    if (cursor < start || (end != std::string_view::npos && cursor > end))
        return;

    const auto matches = GetCommandSystem().ListConsoleNames(input.substr(start, cursor - start));
    if (matches.empty())
        return;
    std::string completion = matches.front();
    if (matches.size() == 1)
    {
        if (completion.find_first_of(" \"") != std::string::npos)
        {
            std::string quoted = "\"";
            for (const char ch : completion)
            {
                if (ch == '\\' || ch == '"')
                    quoted += '\\';
                quoted += ch;
            }
            completion = quoted + '"';
        }
        if (end == std::string_view::npos)
            completion += ' ';
    }
    else
    {
        const auto& last = matches.back();
        const auto mismatch = std::mismatch(completion.begin(), completion.end(), last.begin(), last.end());
        completion.erase(mismatch.first, completion.end());
        Append("Matching commands and variables:");
        for (const auto& match : matches)
            Append(match);
    }

    const auto length = (end == std::string_view::npos ? input.size() : end) - start;
    if (input.size() - length + completion.size() < static_cast<std::size_t>(data.BufSize))
    {
        data.DeleteChars(static_cast<int>(start), static_cast<int>(length));
        data.InsertChars(static_cast<int>(start), completion.c_str());
    }
}

void ConsoleOverlay::Recall(ImGuiInputTextCallbackData& data)
{
    if (history_.empty())
        return;
    if (data.EventKey == ImGuiKey_UpArrow && historyPosition_ > 0)
    {
        if (historyPosition_ == history_.size())
            historyDraft_.assign(data.Buf, data.BufTextLen);
        --historyPosition_;
    }
    else if (data.EventKey == ImGuiKey_DownArrow && historyPosition_ < history_.size())
        ++historyPosition_;
    else
        return;

    const auto& text = historyPosition_ == history_.size() ? historyDraft_ : history_[historyPosition_];
    data.DeleteChars(0, data.BufTextLen);
    data.InsertChars(0, text.c_str());
}

void ConsoleOverlay::Submit()
{
    const std::string line(input_.data());
    input_[0] = '\0';
    if (line.find_first_not_of(" \t") == std::string::npos)
        return;

    if (history_.empty() || history_.back() != line)
    {
        history_.push_back(line);
        if (history_.size() > HistoryLimit)
            history_.pop_front();
    }
    historyPosition_ = history_.size();
    historyDraft_.clear();

    Append("> " + line);
    const auto result = GetCommandSystem().ExecuteConsoleLine(line);
    if (result.success && result.lines.empty())
        Append("OK");
    for (const auto& output : result.lines)
        Append(output, !result.success);
}

void ConsoleOverlay::Append(std::string_view text, bool error)
{
    for (;;)
    {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        output_.push_back({line.empty() ? " " : std::string(line), error});
        if (output_.size() > OutputLimit)
            output_.pop_front();
        if (end == std::string_view::npos)
            break;
        text.remove_prefix(end + 1);
    }
    scrollToBottom_ = true;
}

} // namespace Aurora
