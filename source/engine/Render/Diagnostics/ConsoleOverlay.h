#pragma once

#include <array>
#include <cstddef>
#include <deque>
#include <string>
#include <string_view>

struct ImGuiInputTextCallbackData;

namespace Aurora
{

// Draw once inside the host's active ImGui frame.
class ConsoleOverlay
{
public:
    bool IsOpen() const { return open_; }
    void Toggle();
    float Draw();

private:
    struct Line
    {
        std::string text;
        bool error;
    };

    static int EditInput(ImGuiInputTextCallbackData* data);
    void Complete(ImGuiInputTextCallbackData& data);
    void Recall(ImGuiInputTextCallbackData& data);
    void Submit();
    void Append(std::string_view text, bool error = false);

    std::array<char, 2048> input_{};
    std::deque<Line> output_;
    std::deque<std::string> history_;
    std::string historyDraft_;
    std::size_t historyPosition_ = 0;
    bool open_ = false;
    bool focusInput_ = false;
    bool scrollToBottom_ = false;
};

} // namespace Aurora
