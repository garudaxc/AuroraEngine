#pragma once

#include "DigitalHumanModel.h"
#include "Render/SceneInspectorUi.h"
#include "Scene/Scene.h"

namespace DigitalHuman
{

class DigitalHumanUi
{
public:
    void Draw(Aurora::Scene& scene, Aurora::SceneAgentBridge* bridge,
        const DigitalHumanModel& model, float fps, float frameMs);
    Aurora::SceneInspectorUi& Inspector() { return inspector_; }

private:
    bool open_ = true;
    Aurora::SceneInspectorUi inspector_;
};

} // namespace DigitalHuman
