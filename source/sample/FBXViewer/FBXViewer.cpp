#include "FbxPreview.h"
#include "FbxScene.h"

#include "Core/CmdSystem.h"
#include "Core/CVarConfig.h"
#include "Core/StartupProfiler.h"
#include "Resource/AssetCatalog.h"
#include "tinygltf/json.hpp"

#include <fstream>
#include <iostream>
#include <cmath>
#include <sstream>
#include <string_view>

namespace {

using FbxViewer::PreviewStyle;
using FbxViewer::PreviewShaders;
using FbxViewer::SurfaceMode;
using FbxViewer::WireframeMode;
using nlohmann::json;

enum class Operation { Help, Preview, Inspect, Render, Invalid };

struct ParsedCommand {
    Operation operation;
    const char* diagnostic = nullptr;
    std::optional<PreviewStyle> style;
    std::wstring_view input;
    std::wstring_view output;
    PreviewShaders shaders;
    std::wstring_view pipeName;
    bool headless = false;
    bool agentReadOnly = false;
    std::filesystem::path config;
    std::filesystem::path startupProfile;
    bool exitAfterFirstFrame = false;
    std::vector<std::pair<std::string, std::string>> cvarOverrides;
    std::optional<Aurora::RendererType> rendererOverride;
    std::vector<std::filesystem::path> assetLibraries;
};

void PrintUsage(std::ostream& out) {
    out << "Usage:\n"
        << "  FBXViewer.exe --help | -h\n"
        << "  FBXViewer.exe [input.fbx] [--ipc-pipe <name> | --agent-pipe <name>] [--headless] [--agent-mode readonly|dev] [shader options]\n"
        << "      [--startup-profile <output.json>] [--exit-after-first-frame]\n"
        << "      [--cvar fbxviewer.FontSize=<12-32>] [--cvar fbxviewer.FontRasterizerMultiply=<0.5-2>]\n"
        << "  FBXViewer.exe --inspect <input.fbx> --output <output.json>\n"
        << "  FBXViewer.exe --render <input.fbx> --output <output.png>\n"
        << "      [--config <path.cfg>] (preview and render; defaults to FBXViewer.cfg beside the executable)\n"
        << "      FXAA and Bloom default to on. Set fbxviewer.FXAA=false or fbxviewer.Bloom=false in the config to disable them.\n"
        << "      [--mode solid|wireframe|material|checker|vertex-color|material-wireframe]\n"
        << "      [--renderer dx11|vulkan] (overrides the build's default renderer for this run)\n"
        << "      [--shader-root <directory> | --shader-pack <file>] [--shader <Forward shader ID>]\n"
        << "      [--texture-preset <preset.json>] (repeatable in interactive preview)\n"
        << "      [--asset-library <dir>] (repeatable)\n"
        << "      [--light-direction <x,y,z>] [--light-color <r,g,b>] [--light-intensity <value>] [--shadows on|off]\n"
        << "      [--sky on|off] [--exposure <-8 to 8 EV>] [--bloom on|off]\n"
        << "\n"
        << "3D view: left drag rotates the model, right drag orbits, Ctrl+left drag rotates the light, middle drag pans.\n"
        << "Wheel zooms. F/B/T/D/L/R align the view and reset model rotation. Home fits, Tab toggles wireframe.\n"
        << "Ctrl+O or drop an FBX to open. F fits the UV view.\n"
        << "Shadows default to on in the window and off for --render.\n"
        << "The default render mode is solid. Screenshots are 1280 x 720 PNG.\n";
}

bool IsPath(std::wstring_view argument) {
    return !argument.empty() && argument.front() != L'-';
}

bool ParseVector(std::wstring_view value, std::array<float, 3>& result) {
    std::wistringstream input{std::wstring(value)};
    wchar_t comma1 = 0, comma2 = 0;
    if (!(input >> result[0] >> comma1 >> result[1] >> comma2 >> result[2]) ||
        comma1 != L',' || comma2 != L',' || !std::isfinite(result[0]) ||
        !std::isfinite(result[1]) || !std::isfinite(result[2]))
        return false;
    input >> std::ws;
    return input.eof();
}

const char* ParseCVarOverride(std::wstring_view argument,
    std::vector<std::pair<std::string, std::string>>& overrides) {
    const auto utf8 = std::filesystem::path(argument).u8string();
    const std::string_view assignment = utf8;
    const auto separator = assignment.find('=');
    if (separator == std::string_view::npos || separator == 0)
        return "expected name=value after --cvar";

    const auto name = assignment.substr(0, separator);
    const auto value = assignment.substr(separator + 1);
    const auto result = Aurora::GetCommandSystem().ValidateCVarText(name, value);
    if (result == Aurora::CVarSetResult::UnknownName)
        return "unknown CVar name";

    if (result != Aurora::CVarSetResult::Applied)
        return "invalid CVar value for its registered type or range";
    overrides.emplace_back(name, value);
    return nullptr;
}

ParsedCommand ParseCommandLine(int argc, wchar_t* argv[]) {
    if (argc < 2) {
        return {Operation::Preview};
    }

    const std::wstring_view first = argv[1];
    if (first == L"--help" || first == L"-h") {
        if (argc != 2) {
            return {Operation::Invalid, "help must be the only argument"};
        }
        return {Operation::Help};
    }

    const bool inspect = first == L"--inspect";
    const bool render = first == L"--render";
    std::wstring_view inputPath;
    int optionsStart = 1;
    if (inspect || render) {
        if (argc < 3 || !IsPath(argv[2]))
            return {Operation::Invalid, "expected an input path after the command"};
        inputPath = argv[2];
        optionsStart = 3;
    } else if (IsPath(first)) {
        inputPath = first;
        optionsStart = 2;
    }

    std::wstring_view outputPath;
    std::wstring_view pipeName;
    bool headless = false;
    bool agentReadOnly = false;
    bool agentModeSet = false;
    std::filesystem::path config;
    std::filesystem::path startupProfile;
    bool exitAfterFirstFrame = false;
    std::vector<std::pair<std::string, std::string>> cvarOverrides;
    std::optional<PreviewStyle> renderStyle;
    std::optional<Aurora::RendererType> rendererOverride;
    std::vector<std::filesystem::path> assetLibraries;
    PreviewShaders shaders;
    for (int i = optionsStart; i < argc; ) {
        const std::wstring_view option = argv[i];
        if (option == L"--headless") {
            if (inspect || render || headless)
                return {Operation::Invalid, "--headless is only available once in interactive preview"};
            headless = true;
            i += 1;
            continue;
        }
        if (option == L"--exit-after-first-frame") {
            if (inspect || render || exitAfterFirstFrame)
                return {Operation::Invalid, "--exit-after-first-frame is only available once in interactive preview"};
            exitAfterFirstFrame = true;
            i += 1;
            continue;
        }
        const std::wstring_view value = i + 1 < argc ? argv[i + 1] : L"";
        i += 2;
        if (option == L"--output") {
            if ((!render && !inspect) || !outputPath.empty()) {
                return {Operation::Invalid, "unexpected or duplicate --output"};
            }
            if (!IsPath(value)) {
                return {Operation::Invalid, "expected a path after --output"};
            }
            outputPath = value;
        } else if (option == L"--ipc-pipe" || option == L"--agent-pipe") {
            if (inspect || render || !pipeName.empty() || !IsPath(value))
                return {Operation::Invalid, "expected one pipe name after --ipc-pipe/--agent-pipe in interactive preview"};
            pipeName = value;
        } else if (option == L"--agent-mode") {
            if (inspect || render || agentModeSet)
                return {Operation::Invalid, "expected one --agent-mode readonly|dev in interactive preview"};
            if (value == L"readonly")
                agentReadOnly = true;
            else if (value == L"dev")
                agentReadOnly = false;
            else
                return {Operation::Invalid, "expected readonly or dev after --agent-mode"};
            agentModeSet = true;
        } else if (option == L"--config") {
            if (inspect || !config.empty() || !IsPath(value))
                return {Operation::Invalid, "expected one --config path in preview or render mode"};
            config = value;
            if (_wcsicmp(config.extension().c_str(), L".cfg") != 0)
                return {Operation::Invalid, "expected a .cfg file after --config"};
        } else if (option == L"--startup-profile") {
            if (inspect || !startupProfile.empty() || !IsPath(value))
                return {Operation::Invalid, "expected one --startup-profile path in preview or render mode"};
            startupProfile = value;
        } else if (option == L"--cvar") {
            if (inspect || render)
                return {Operation::Invalid, "--cvar is only available in interactive preview"};
            if (const auto* error = ParseCVarOverride(value, cvarOverrides))
                return {Operation::Invalid, error};
        } else if (option == L"--mode") {
            if (!render) {
                return {Operation::Invalid, "--mode is only available with --render"};
            }
            if (renderStyle) {
                return {Operation::Invalid, "duplicate --mode"};
            }
            if (value == L"solid")
                renderStyle = PreviewStyle{SurfaceMode::Solid};
            else if (value == L"wireframe")
                renderStyle = PreviewStyle{SurfaceMode::Solid, WireframeMode::Only};
            else if (value == L"material")
                renderStyle = PreviewStyle{SurfaceMode::Material};
            else if (value == L"checker")
                renderStyle = PreviewStyle{SurfaceMode::Checker};
            else if (value == L"vertex-color")
                renderStyle = PreviewStyle{SurfaceMode::VertexColor};
            else if (value == L"material-wireframe")
                renderStyle = PreviewStyle{SurfaceMode::Material, WireframeMode::Overlay};
            else
                return {Operation::Invalid, "expected solid, wireframe, material, checker, vertex-color or material-wireframe after --mode"};
        } else if (!inspect && option == L"--renderer") {
            if (rendererOverride || value.empty())
                return {Operation::Invalid, "expected one --renderer dx11 or vulkan"};
            const auto backend = value;
            if (backend != L"dx11" && backend != L"vulkan")
                return {Operation::Invalid, "expected --renderer dx11 or vulkan"};
            rendererOverride = backend == L"vulkan" ? Aurora::RendererType::Vulkan : Aurora::RendererType::DirectX11;
        } else if (!inspect && (option == L"--shader-root" || option == L"--shader-pack")) {
            if (!IsPath(value) || !shaders.sourceRoot.empty() || !shaders.pack.empty())
                return {Operation::Invalid, "specify one Shader root or pack path"};
            if (option == L"--shader-root")
                shaders.sourceRoot = value;
            else
                shaders.pack = value;
        } else if (!inspect && option == L"--shader") {
            if (!IsPath(value) || !shaders.materialShader.empty())
                return {Operation::Invalid, "expected one Forward Shader ID after --shader"};
            shaders.materialShader = std::filesystem::path(value).u8string();
        } else if (!inspect && option == L"--texture-preset") {
            if (!IsPath(value) || (render && !shaders.texturePresets.empty()))
                return {Operation::Invalid, "expected a texture preset JSON path after --texture-preset"};
            shaders.texturePresets.emplace_back(value);
        } else if (!inspect && option == L"--asset-library") {
            if (!IsPath(value))
                return {Operation::Invalid, "expected a directory path after --asset-library"};
            assetLibraries.push_back(std::filesystem::absolute(std::filesystem::path(value)));
        } else if (!inspect && option == L"--shadows") {
            if (shaders.shadows.has_value() || (value != L"on" && value != L"off"))
                return {Operation::Invalid, "expected one --shadows on|off option"};
            shaders.shadows = value == L"on";
        } else if (!inspect && option == L"--sky") {
            if (value != L"on" && value != L"off")
                return {Operation::Invalid, "expected --sky on|off"};
            shaders.showSky = value == L"on";
        } else if (!inspect && option == L"--bloom") {
            if (shaders.bloomOverride.has_value() || (value != L"on" && value != L"off"))
                return {Operation::Invalid, "expected one --bloom on|off option"};
            shaders.bloomOverride = value == L"on";
        } else if (!inspect && option == L"--light-direction") {
            if (!ParseVector(value, shaders.lightDirection))
                return {Operation::Invalid, "expected x,y,z after --light-direction"};
        } else if (!inspect && option == L"--light-color") {
            if (!ParseVector(value, shaders.lightColor) || shaders.lightColor[0] < 0 ||
                shaders.lightColor[1] < 0 || shaders.lightColor[2] < 0)
                return {Operation::Invalid, "expected nonnegative r,g,b after --light-color"};
        } else if (!inspect && (option == L"--light-intensity" || option == L"--exposure")) {
            const bool exposure = option == L"--exposure";
            float number;
            const auto* error = exposure ? "expected a number between -8 and 8 after --exposure" :
                "expected a nonnegative number after --light-intensity";
            std::wistringstream input{std::wstring(value)};
            if (!(input >> number) || !std::isfinite(number) ||
                (exposure ? (number < -8.0f || number > 8.0f) : number < 0.0f))
                return {Operation::Invalid, error};
            input >> std::ws;
            if (!input.eof())
                return {Operation::Invalid, error};
            if (exposure)
                shaders.exposureEv = number;
            else
                shaders.lightIntensity = number;
        } else {
            return {Operation::Invalid, "unexpected command argument"};
        }
    }

    if ((inspect || render) && outputPath.empty()) {
        return {Operation::Invalid, "missing required --output"};
    }
    return {inspect ? Operation::Inspect : (render ? Operation::Render : Operation::Preview), nullptr,
        renderStyle, inputPath, outputPath, std::move(shaders), pipeName, headless, agentReadOnly,
        std::move(config), std::move(startupProfile), exitAfterFirstFrame,
        std::move(cvarOverrides), rendererOverride, std::move(assetLibraries)};
}

const char* DescribeConfigIssue(Aurora::CVarConfigIssue issue)
{
    using Aurora::CVarConfigIssue;
    switch (issue)
    {
    case CVarConfigIssue::Syntax: return "invalid configuration syntax";
    case CVarConfigIssue::UnknownName: return "unknown CVar";
    case CVarConfigIssue::InvalidValue: return "invalid CVar value";
    case CVarConfigIssue::LowerPriority: return "a higher-priority CVar value is active";
    }
    return "configuration issue";
}

void ConfigurePreview(const ParsedCommand& command)
{
    using namespace Aurora;
    auto path = command.config;
    if (path.empty())
    {
        const auto directory = FbxViewer::ExecutableDirectory();
        if (!directory.empty())
            path = directory / L"FBXViewer.cfg";
        else
            std::cerr << "warning: cannot locate FBXViewer.cfg beside the executable\n";
    }
    if (!path.empty())
    {
        auto report = LoadCVarConfig(path);
        if (report.status == CVarConfigStatus::Missing)
        {
            const auto names = GetCommandSystem().ListCVarNames(CVarFlags::Application);
            const auto generated = ExportCVarConfigFile(path, names, CVarFileMode::CreateIfMissing);
            if (generated.status == CVarConfigStatus::AlreadyExists)
                report = LoadCVarConfig(path);
            else if (!generated.error.empty())
                std::cerr << "warning: " << generated.error << '\n';
        }
        if (!report.error.empty())
            std::cerr << "warning: " << report.error << '\n';
        for (const auto& diagnostic : report.diagnostics)
        {
            std::cerr << "warning: " << report.path.u8string() << ':' << diagnostic.line << ": "
                << DescribeConfigIssue(diagnostic.issue);
            if (!diagnostic.name.empty())
                std::cerr << ": " << diagnostic.name;
            std::cerr << '\n';
        }
    }

    for (const auto& [name, value] : command.cvarOverrides)
        GetCommandSystem().SetCVarText(name, value, CVarSource::CommandLine);
}

template <class T>
json OptionalValue(const std::optional<T>& value) {
    return value ? json(*value) : json(nullptr);
}

json InspectTexture(const FbxViewer::TextureReference& texture) {
    auto paths = json::array();
    for (const auto& path : texture.attempted)
        paths.push_back(path.u8string());
    return {
        {"original", texture.original},
        {"uv_set", texture.authoredUvSet},
        {"attempted_paths", std::move(paths)},
        {"resolved_path", texture.resolved.empty() ? json(nullptr) : json(texture.resolved.u8string())},
        {"status", texture.status},
        {"channel", texture.channel},
    };
}

json InspectMapUv(const FbxViewer::DrawRange& range, const FbxViewer::TextureReference* texture) {
    const bool hasReference = texture && std::string_view(texture->status) != "none";
    return {
        {"uv_set", hasReference ? OptionalValue(range.materialUv) : json(nullptr)},
        {"uv_issue", hasReference && range.uvIssue ? json(range.uvIssue) : json(nullptr)},
        {"uses_texture", range.materialUv && hasReference && texture->image},
    };
}

bool WriteInspection(const FbxViewer::Scene& scene, const std::filesystem::path& input,
                     const std::filesystem::path& output) {
    json nodes = json::array();
    for (const auto& node : scene.nodes) {
        json sets = json::array();
        for (const auto& set : node.uvSets) {
            sets.push_back({
                {"name", set.name},
                {"valid_corner_count", set.validCount},
                {"corner_count", set.corners.size()},
                {"valid_tangent_corner_count", set.tangents.validCount},
                {"valid_bitangent_corner_count", set.bitangents.validCount},
                {"bounds", set.validCount ? json{{"min", set.min}, {"max", set.max}} : json(nullptr)},
            });
        }
        json slots = json::array();
        for (const auto& slot : node.materialSlots)
            slots.push_back(OptionalValue(slot));
        nodes.push_back({
            {"id", node.id},
            {"parent_id", OptionalValue(node.parent)},
            {"name", node.name},
            {"mesh_id", OptionalValue(node.meshId)},
            {"mesh_name", node.meshId ? json(node.meshName) : json(nullptr)},
            {"triangle_count", node.triangleCount},
            {"source_vertex_count", node.sourceVertexCount},
            {"uv_set_count", node.uvSets.size()},
            {"valid_color_corner_count", node.validColorCount},
            {"bounds_size", node.triangleCount ? json(FbxViewer::BoundsSize(node.boundsMin, node.boundsMax)) : json(nullptr)},
            {"material_slots", std::move(slots)},
            {"uv_sets", std::move(sets)},
        });
    }
    json materials = json::array();
    for (const auto& material : scene.materials) {
        materials.push_back({
            {"name", material.name},
            {"base_color", material.color},
            {"base_color_texture", InspectTexture(material.texture)},
            {"normal_map", InspectTexture(material.normalMap)},
            {"metallic", OptionalValue(material.metallic.factor)},
            {"metallic_map", InspectTexture(material.metallic.texture)},
            {"roughness", OptionalValue(material.roughness.factor)},
            {"roughness_map", InspectTexture(material.roughness.texture)},
            {"roughness_map_is_glossiness", material.roughness.invertTexture},
        });
    }
    json ranges = json::array();
    for (const auto& range : scene.ranges) {
        const auto& node = scene.nodes[range.node];
        const auto material = range.materialSlot ? node.materialSlots[*range.materialSlot] : std::nullopt;
        const auto* data = material ? &scene.materials[*material] : nullptr;
        const bool usesTexture = range.materialUv && data && data->texture.image;
        ranges.push_back({
            {"node_id", node.id},
            {"first_triangle", range.firstIndex / 3},
            {"triangle_count", range.indexCount / 3},
            {"material_slot", OptionalValue(range.materialSlot)},
            {"material_uv_set", OptionalValue(range.materialUv)},
            {"uv_issue", range.uvIssue ? json(range.uvIssue) : json(nullptr)},
            {"uses_base_color_texture", usesTexture},
            {"normal_map", InspectMapUv(range, data ? &data->normalMap : nullptr)},
            {"metallic_map", InspectMapUv(range, data ? &data->metallic.texture : nullptr)},
            {"roughness_map", InspectMapUv(range, data ? &data->roughness.texture : nullptr)},
        });
    }
    const json document = {
        {"schema_version", 1},
        {"status", "ready"},
        {"file", input.u8string()},
        {"mesh_count", scene.meshCount},
        {"mesh_instance_count", scene.meshInstanceCount},
        {"triangle_count", scene.indices.size() / 3},
        {"vertex_count", scene.vertices.size()},
        {"source_vertex_count", scene.sourceVertexCount},
        {"uv_set_count", scene.uvSetCount},
        {"coordinate_system", "right_handed_z_up"},
        {"unit", "meter"},
        {"bounds", {{"min", scene.boundsMin}, {"max", scene.boundsMax}}},
        {"bounds_size", FbxViewer::BoundsSize(scene.boundsMin, scene.boundsMax)},
        {"warnings", scene.warnings},
        {"nodes", std::move(nodes)},
        {"materials", std::move(materials)},
        {"draw_ranges", std::move(ranges)},
    };
    std::ofstream file(output, std::ios::binary);
    file << document.dump(2) << '\n';
    file.close();
    return static_cast<bool>(file);
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    try {
        Aurora::StartupProfiler::Get().BeginProcess("FBXViewer");
#if defined(_DEBUG)
        Aurora::StartupProfiler::Get().SetMetadata("build_config", "Debug");
#else
        Aurora::StartupProfiler::Get().SetMetadata("build_config", "Release");
#endif
        Aurora::RegisterEngineCVars();
        FbxViewer::RegisterPreviewCVars();
        ParsedCommand command = ParseCommandLine(argc, argv);
        if (command.operation == Operation::Help) {
            PrintUsage(std::cout);
            return 0;
        }
        if (command.operation == Operation::Invalid) {
            std::cerr << "error: " << command.diagnostic << '\n';
            PrintUsage(std::cerr);
            return 2;
        }

        const std::filesystem::path input(command.input);
        const std::filesystem::path output(command.output);
        std::error_code pathError;
        if (!output.empty() && std::filesystem::equivalent(input, output, pathError)) {
            std::cerr << "error: output must not overwrite the input model\n";
            return 5;
        }
        if (command.operation != Operation::Inspect)
        {
            ConfigurePreview(command);
            Aurora::AssetCatalog::Global().MountFromEnvironment();
            for (const auto& libDir : command.assetLibraries)
            {
                std::string mountErr;
                if (!Aurora::AssetCatalog::Global().MountLibrary(libDir, mountErr))
                {
                    std::cerr << "error: failed to mount --asset-library '" << libDir.u8string() << "': " << mountErr << '\n';
                    return 3;
                }
            }
        }
        const auto renderer = command.rendererOverride.value_or(Aurora::IRenderDevice::GetDefaultType());
        Aurora::StartupProfiler::Get().SetMetadata("has_model", !input.empty());
        Aurora::StartupProfiler::Get().SetMetadata("model_path", input.empty() ? std::string{} : input.u8string());
        if (command.operation == Operation::Preview && input.empty()) {
            return FbxViewer::RunPreview(input, std::move(command.shaders), renderer, {},
                command.pipeName, command.headless, command.agentReadOnly,
                command.startupProfile, command.exitAfterFirstFrame);
        }

        std::string importError;
        std::optional<FbxViewer::Scene> scene;
        {
            GA_STARTUP_SCOPE("fbx.load_file", "asset");
            scene = FbxViewer::LoadFbx(input, importError);
        }
        if (!scene) {
            std::cerr << "error: FBX import failed: " << importError << '\n';
            return 3;
        }

        if (command.operation == Operation::Inspect) {
            if (!WriteInspection(*scene, input, output)) {
                std::cerr << "error: could not write JSON output: " << output.u8string() << '\n';
                return 5;
            }
            return 0;
        }
        if (command.operation == Operation::Preview) {
            return FbxViewer::RunPreview(input, std::move(command.shaders), renderer, std::move(scene),
                command.pipeName, command.headless, command.agentReadOnly,
                command.startupProfile, command.exitAfterFirstFrame);
        }
        const PreviewStyle defaultStyle{command.shaders.materialShader.empty() ?
            SurfaceMode::Solid : SurfaceMode::Material};
        return FbxViewer::RenderPreview(input, std::move(*scene), command.style.value_or(defaultStyle),
            std::move(command.shaders), renderer, output, command.startupProfile);
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 3;
    }
}
