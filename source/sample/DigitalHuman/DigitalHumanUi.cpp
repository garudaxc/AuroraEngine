#include "DigitalHumanUi.h"
#include "imgui.h"

namespace DigitalHuman
{

void DigitalHumanUi::Draw(Aurora::Scene& scene, Aurora::SceneAgentBridge* bridge,
    const DigitalHumanModel& model, float fps, float frameMs)
{
    ImGui::SetNextWindowPos(ImVec2(12.0f, 12.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(330.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!open_)
    {
        if (ImGui::Begin("DH_Toggle", nullptr,
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
        {
            if (ImGui::Button("Inspector"))
                open_ = true;
        }
        ImGui::End();
        return;
    }

    if (ImGui::Begin("Digital Human Scene Inspector", &open_))
    {
        ImGui::Text("%s", model.Name().c_str());
        ImGui::Text("%.1f FPS (%.2f ms) | %zu tris", fps, frameMs, model.TotalTriangles());
        ImGui::Separator();
        inspector_.DrawContents(scene, bridge);
    }
    ImGui::End();
}

} // namespace DigitalHuman
