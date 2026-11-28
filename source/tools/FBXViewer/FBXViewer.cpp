#include "FbxPreview.h"
#include "FbxScene.h"

#include "tinygltf/json.hpp"

#include <fstream>
#include <iostream>
#include <string_view>

namespace {

enum class Operation { Help, Preview, Inspect, Render, Invalid };

struct ParsedCommand {
    Operation operation;
    const char* diagnostic = nullptr;
    bool wireframe = false;
    std::wstring_view input;
    std::wstring_view output;
};

void PrintUsage(std::ostream& out) {
    out << "Usage:\n"
        << "  FBXViewer.exe --help | -h\n"
        << "  FBXViewer.exe [input.fbx]\n"
        << "  FBXViewer.exe --inspect <input.fbx> --output <output.json>\n"
        << "  FBXViewer.exe --render <input.fbx> --output <output.png> [--mode solid|wireframe]\n"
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
        return {Operation::Preview, nullptr, false, first};
    }

    if (argc < 3 || !IsPath(argv[2])) {
        return {Operation::Invalid, "expected an input path after the command"};
    }

    std::wstring_view outputPath;
    std::wstring_view renderMode;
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
            if (!renderMode.empty()) {
                return {Operation::Invalid, "duplicate --mode"};
            }
            if (value != L"solid" && value != L"wireframe") {
                return {Operation::Invalid, "expected solid or wireframe after --mode"};
            }
            renderMode = value;
        } else {
            return {Operation::Invalid, "unexpected command argument"};
        }
    }

    if (outputPath.empty()) {
        return {Operation::Invalid, "missing required --output"};
    }
    return {inspect ? Operation::Inspect : Operation::Render, nullptr, renderMode == L"wireframe", argv[2], outputPath};
}

bool WriteInspection(const FbxViewer::Scene& scene, const std::filesystem::path& input,
                     const std::filesystem::path& output) {
    nlohmann::json nodes = nlohmann::json::array();
    for (const auto& node : scene.nodes) {
        nodes.push_back({
            {"id", node.id},
            {"parent_id", node.parent ? nlohmann::json(*node.parent) : nlohmann::json(nullptr)},
            {"name", node.name},
            {"mesh_id", node.meshId ? nlohmann::json(*node.meshId) : nlohmann::json(nullptr)},
            {"mesh_name", node.meshId ? nlohmann::json(node.meshName) : nlohmann::json(nullptr)},
            {"triangle_count", node.triangleCount},
        });
    }
    const nlohmann::json document = {
        {"schema_version", 1},
        {"status", "ready"},
        {"file", input.u8string()},
        {"mesh_count", scene.meshCount},
        {"mesh_instance_count", scene.meshInstanceCount},
        {"triangle_count", scene.indices.size() / 3},
        {"vertex_count", scene.vertices.size()},
        {"coordinate_system", "right_handed_z_up"},
        {"unit", "meter"},
        {"bounds", {{"min", scene.boundsMin}, {"max", scene.boundsMax}}},
        {"warnings", scene.warnings},
        {"nodes", std::move(nodes)},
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
        return FbxViewer::RenderPreview(input, std::move(*scene), command.wireframe, output);
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 3;
    }
}
