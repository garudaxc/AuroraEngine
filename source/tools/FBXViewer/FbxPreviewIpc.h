#pragma once

#include "FbxPreview.h"
#include "NamedPipe.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace FbxViewer
{

struct PreviewIpcHooks
{
    std::function<bool(const std::filesystem::path&, std::string&)> openModel;
    std::function<void(WireframeMode)> setWireframe;
    std::function<std::optional<std::filesystem::path>()> currentModelPath;
    std::function<WireframeMode()> currentWireframe;
};

Aurora::NamedPipeResponse HandlePreviewIpcCommand(
    std::string_view command, const nlohmann::json& params, const PreviewIpcHooks& hooks);

} // namespace FbxViewer
