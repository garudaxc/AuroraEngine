#include "FbxPreviewIpc.h"

#include <algorithm>
#include <array>

namespace FbxViewer
{
namespace
{

constexpr std::array<std::string_view, 3> WireframeModeNames{"off", "overlay", "only"};

} // namespace

Aurora::NamedPipeResponse HandlePreviewIpcCommand(
    std::string_view command, const nlohmann::json& params, const PreviewIpcHooks& hooks)
{
    if (command == "open_model")
    {
        const auto path = params.find("path");
        if (path == params.end() || !path->is_string())
            return Aurora::NamedPipeError{"invalid_path", "Expected a model path string."};

        const auto& utf8 = path->get_ref<const std::string&>();
        if (utf8.empty() || utf8.find('\0') != std::string::npos)
            return Aurora::NamedPipeError{"invalid_path", "Expected a nonempty model path."};

        std::error_code pathError;
        const auto absolute = std::filesystem::absolute(std::filesystem::u8path(utf8), pathError);
        if (pathError)
            return Aurora::NamedPipeError{"invalid_path", pathError.message()};
        std::string loadError;
        if (!hooks.openModel || !hooks.openModel(absolute, loadError))
            return Aurora::NamedPipeError{"model_load_failed", loadError};
    }
    else if (command == "set_wireframe")
    {
        const auto mode = params.find("mode");
        if (mode == params.end() || !mode->is_string())
            return Aurora::NamedPipeError{"invalid_mode", "Expected mode off, overlay or only."};

        const auto& requested = mode->get_ref<const std::string&>();
        const auto found = std::find(WireframeModeNames.begin(), WireframeModeNames.end(), requested);
        if (found == WireframeModeNames.end())
            return Aurora::NamedPipeError{"invalid_mode", "Expected mode off, overlay or only."};
        if (hooks.setWireframe)
            hooks.setWireframe(static_cast<WireframeMode>(found - WireframeModeNames.begin()));
    }
    else if (command != "get_state")
    {
        return Aurora::NamedPipeError{"unknown_command", "Expected get_state, open_model or set_wireframe."};
    }

    const auto modelPath = hooks.currentModelPath ? hooks.currentModelPath() : std::nullopt;
    const auto wireframe = hooks.currentWireframe ? hooks.currentWireframe() : WireframeMode::Off;
    return nlohmann::json{
        {"model_path", modelPath ? nlohmann::json(modelPath->u8string()) : nlohmann::json(nullptr)},
        {"wireframe", WireframeModeNames[static_cast<std::size_t>(wireframe)]},
    };
}

} // namespace FbxViewer
