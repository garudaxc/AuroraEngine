#pragma once

#include "DigitalHumanModel.h"
#include "DigitalHumanSession.h"
#include "PortraitCamera.h"

namespace DigitalHuman
{

struct UiActions
{
    bool cameraPresetChanged = false;
    bool openAssetRequested = false;
};

UiActions DrawDigitalHumanUi(DigitalHumanSettings& settings, PortraitCamera& camera,
    const DigitalHumanModel& model, float fps, float frameMs);

} // namespace DigitalHuman
