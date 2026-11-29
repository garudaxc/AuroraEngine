#include "FbxPreview.h"
#include "FbxScene.h"

#include "tinygltf/json.hpp"

#include <fstream>
#include <iostream>
#include <string_view>

namespace {

using FbxViewer::PreviewStyle;
using FbxViewer::SurfaceMode;
using FbxViewer::WireframeMode;
using nlohmann::json;

enum class Operation { Help, Preview, Inspect, Render, Invalid };

struct ParsedCommand {
    Operation operation;
    const char* diagnostic = nullptr;
    PreviewStyle style{SurfaceMode::Solid};
    std::wstring_view input;
    std::wstring_view output;
};

void PrintUsage(std::ostream& out) {
    out << "Usage:\n"
        << "  FBXViewer.exe --help | -h\n"
        << "  FBXViewer.exe [input.fbx]\n"
        << "  FBXViewer.exe --inspect <input.fbx> --output <output.json>\n"
        << "  FBXViewer.exe --render <input.fbx> --output <output.png>\n"
        << "      [--mode solid|wireframe|material|checker|vertex-color|material-wireframe]\n"
        << "\n"
        << "Preview controls: Ctrl+O or drop to open, drag to orbit, wheel to zoom, F to fit, Tab to toggle wireframe.\n"
        << "The default render mode is solid. Screenshots are 1280 x 720 PNG.\n";
}

bool IsPath(std::wstring_view argument) {
    return !argument.empty() && argument.front() != L'-';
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
    if (!inspect && !render) {
        if (first.empty()) {
            return {Operation::Invalid, "missing input path"};
        }
        if (!IsPath(first)) {
            return {Operation::Invalid, "unknown command option"};
        }
        if (argc != 2) {
            return {Operation::Invalid, "preview expects exactly one input path"};
        }
        return {Operation::Preview, nullptr, {}, first};
    }

    if (argc < 3 || !IsPath(argv[2])) {
        return {Operation::Invalid, "expected an input path after the command"};
    }

    std::wstring_view outputPath;
    std::optional<PreviewStyle> renderStyle;
    for (int i = 3; i < argc; i += 2) {
        const std::wstring_view option = argv[i];
        const std::wstring_view value = i + 1 < argc ? argv[i + 1] : L"";
        if (option == L"--output") {
            if (!outputPath.empty()) {
                return {Operation::Invalid, "duplicate --output"};
            }
            if (!IsPath(value)) {
                return {Operation::Invalid, "expected a path after --output"};
            }
            outputPath = value;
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
        } else {
            return {Operation::Invalid, "unexpected command argument"};
        }
    }

    if (outputPath.empty()) {
        return {Operation::Invalid, "missing required --output"};
    }
    return {inspect ? Operation::Inspect : Operation::Render, nullptr, renderStyle.value_or(PreviewStyle{SurfaceMode::Solid}),
        argv[2], outputPath};
}

template <class T>
json OptionalValue(const std::optional<T>& value) {
    return value ? json(*value) : json(nullptr);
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
        const auto& texture = material.texture;
        json paths = json::array();
        for (const auto& path : texture.attempted)
            paths.push_back(path.u8string());
        materials.push_back({
            {"name", material.name},
            {"base_color", material.color},
            {"base_color_texture", {
                {"original", texture.original},
                {"uv_set", texture.uvSet},
                {"attempted_paths", std::move(paths)},
                {"resolved_path", texture.resolved.empty() ? json(nullptr) : json(texture.resolved.u8string())},
                {"status", texture.status},
            }},
        });
    }
    json ranges = json::array();
    for (const auto& range : scene.ranges) {
        const auto& node = scene.nodes[range.node];
        const auto material = range.materialSlot ? node.materialSlots[*range.materialSlot] : std::nullopt;
        const bool usesTexture = range.materialUv && material && scene.materials[*material].texture.image;
        ranges.push_back({
            {"node_id", node.id},
            {"first_triangle", range.firstIndex / 3},
            {"triangle_count", range.indexCount / 3},
            {"material_slot", OptionalValue(range.materialSlot)},
            {"material_uv_set", OptionalValue(range.materialUv)},
            {"uv_issue", range.uvIssue ? json(range.uvIssue) : json(nullptr)},
            {"uses_base_color_texture", usesTexture},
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
    const ParsedCommand command = ParseCommandLine(argc, argv);
    if (command.operation == Operation::Help) {
        PrintUsage(std::cout);
        return 0;
    }
    if (command.operation == Operation::Invalid) {
        std::cerr << "error: " << command.diagnostic << '\n';
        PrintUsage(std::cerr);
        return 2;
    }

    try {
        const std::filesystem::path input(command.input);
        const std::filesystem::path output(command.output);
        if (command.operation == Operation::Preview && input.empty()) {
            return FbxViewer::RunPreview(input);
        }
        std::error_code pathError;
        if (!output.empty() && std::filesystem::equivalent(input, output, pathError)) {
            std::cerr << "error: output must not overwrite the input model\n";
            return 5;
        }

        std::string importError;
        auto scene = FbxViewer::LoadFbx(input, importError);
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
            return FbxViewer::RunPreview(input, std::move(scene));
        }
        return FbxViewer::RenderPreview(input, std::move(*scene), command.style, output);
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 3;
    }
}
