#include "DigitalHumanUi.h"
#include "imgui.h"

namespace DigitalHuman
{

UiActions DrawDigitalHumanUi(DigitalHumanSettings& settings, PortraitCamera& camera,
    const DigitalHumanModel& model, float fps, float frameMs)
{
    UiActions actions;

    ImGui::SetNextWindowPos(ImVec2(12.0f, 12.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(300.0f, 540.0f), ImGuiCond_FirstUseEver);
    if (!settings.showInspector)
    {
        if (ImGui::Begin("DH_Toggle", nullptr,
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
        {
            if (ImGui::Button("Inspector"))
                settings.showInspector = true;
        }
        ImGui::End();
        return actions;
    }

    if (ImGui::Begin("Digital Human Inspector", &settings.showInspector))
    {
        ImGui::Text("%s", model.Name().c_str());
        ImGui::Text("%.1f FPS (%.2f ms) | %zu tris", fps, frameMs, model.TotalTriangles());
        ImGui::Separator();

        if (ImGui::CollapsingHeader("Camera & Lens", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const char* camNames[] = {"Bust (3/4)", "Front", "Backlit Ear (SSS)", "Eye Macro", "Hair Highlight"};
            int camIdx = static_cast<int>(settings.cameraPreset);
            if (ImGui::Combo("Viewpoint", &camIdx, camNames, 5))
            {
                settings.cameraPreset = static_cast<CameraPreset>(camIdx);
                camera.ApplyPreset(settings.cameraPreset, false);
                actions.cameraPresetChanged = true;
            }
            if (ImGui::SliderFloat("Focal Length (mm)", &settings.focalLengthMm, 28.0f, 120.0f, "%.0f mm"))
                camera.SetFocalLengthMm(settings.focalLengthMm);
        }

        if (ImGui::CollapsingHeader("Lighting & Environment", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const char* lightNames[] = {"Rembrandt", "Soft Beauty", "Dramatic Rim", "Outdoor Daylight"};
            int lIdx = static_cast<int>(settings.lightPreset);
            if (ImGui::Combo("Light Rig", &lIdx, lightNames, 4))
                settings.lightPreset = static_cast<Aurora::PortraitLightPreset>(lIdx);

            const char* envNames[] = {"HDRI Studio", "Procedural Studio", "Outdoor Day"};
            int eIdx = static_cast<int>(settings.envMode);
            if (ImGui::Combo("Environment", &eIdx, envNames, 3))
                settings.envMode = static_cast<EnvironmentMode>(eIdx);

            ImGui::SliderFloat("Exposure (EV)", &settings.exposureEv, -4.0f, 4.0f, "%.2f");
            ImGui::Checkbox("Portrait Shadows (2048)", &settings.shadowsEnabled);
            ImGui::Checkbox("Bloom", &settings.bloomEnabled);
            ImGui::SameLine();
            ImGui::Checkbox("FXAA", &settings.fxaaEnabled);
        }

        if (ImGui::CollapsingHeader("Skin Shading", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::SliderFloat("SSS Strength", &settings.sssStrength, 0.0f, 2.0f);
            ImGui::SliderFloat("Oil Lobe Weight", &settings.oilLobeWeight, 0.0f, 1.0f);
            ImGui::SliderFloat("Transmission (Ear/Nose)", &settings.transmissionStrength, 0.0f, 3.0f);
            ImGui::SliderFloat("Peach Fuzz Sheen", &settings.sheenStrength, 0.0f, 1.5f);
            ImGui::SliderFloat("Micro-Pore Normal", &settings.detailNormalScale, 0.0f, 1.5f);
            ImGui::SliderFloat("Roughness Mult", &settings.roughnessMultiplier, 0.3f, 1.8f);
        }

        if (ImGui::CollapsingHeader("Eyes"))
        {
            ImGui::SliderFloat("Iris Refraction", &settings.refractionDepth, 0.0f, 0.14f);
            ImGui::SliderFloat("Pupil Scale", &settings.pupilScale, 0.55f, 1.75f);
            ImGui::SliderFloat("Iris Caustics", &settings.causticsStrength, 0.0f, 3.0f);
            ImGui::SliderFloat("Cornea Catchlight", &settings.corneaCatchlight, 0.0f, 3.0f);
        }

        if (ImGui::CollapsingHeader("Hair Cards"))
        {
            ImGui::SliderFloat("Alpha Cutoff", &settings.hairAlphaCutoff, 0.2f, 0.95f);
            ImGui::SliderFloat("Dual Specular", &settings.hairSpecular, 0.0f, 2.5f);
            ImGui::SliderFloat("Backlight TT", &settings.hairTransmission, 0.0f, 2.5f);
            ImGui::Checkbox("2-Pass Fringe Blend", &settings.hairFringeTwoPass);
        }

        if (ImGui::CollapsingHeader("Debug Visualization"))
        {
            const char* dbgNames[] = {"Lit", "Albedo", "Normal", "Roughness", "AO / Cavity", "Thickness", "SSS Diffuse", "Specular", "Shadow"};
            int dIdx = static_cast<int>(settings.debugView);
            if (ImGui::Combo("Channel", &dIdx, dbgNames, 9))
                settings.debugView = static_cast<DebugViewMode>(dIdx);
        }
    }
    ImGui::End();
    return actions;
}

} // namespace DigitalHuman
