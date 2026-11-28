#include "FbxPreviewSession.h"

#include "Core/Application.h"
#include "PlatformWin.h"

#include <iostream>

namespace
{

class TestApp : public Aurora::Application
{
public:
    TestApp() : Application("FBXViewerSwitchTest") {}
    bool OnInitApp() override { return true; }
};

bool CheckSwitching(const std::filesystem::path& first, const std::filesystem::path& second,
                    const std::filesystem::path& invalid)
{
    FbxViewer::PreviewSession session;
    std::string error;
    if (session.Model() || !session.OpenModel(first, error) ||
        session.Model()->path != first || session.Model()->scene.indices.size() != 36)
    {
        std::cerr << "error: first model did not become active: " << error << '\n';
        return false;
    }
    session.orbit.zoom = 2.5f;
    session.selectedNode = session.Model()->scene.nodes.front().id;
    if (!session.OpenModel(second, error) || session.Model()->path != second ||
        session.Model()->scene.meshInstanceCount != 2 || session.selectedNode ||
        session.orbit.zoom != 1.0f)
    {
        std::cerr << "error: switching did not publish the second model and reset its view: " << error << '\n';
        return false;
    }

    const auto* active = session.Model();
    const auto* geometry = active->geometry.get();
    const auto selection = active->scene.nodes.back().id;
    session.selectedNode = selection;
    session.orbit = {0.3f, 0.8f, 2.0f};
    if (session.OpenModel(invalid, error) || error.empty() || session.Model() != active ||
        session.Model()->geometry.get() != geometry || session.selectedNode != selection ||
        session.orbit.azimuth != 0.3f || session.orbit.elevation != 0.8f || session.orbit.zoom != 2.0f)
    {
        std::cerr << "error: a failed open changed the active scene or its view.\n";
        return false;
    }

    std::cout << "FBXViewerSwitchTest: first -> second -> invalid passed\n";
    return true;
}

} // namespace

int wmain(int argc, wchar_t* argv[])
{
    if (argc != 4)
    {
        std::cerr << "Usage: FBXViewerSwitchTest <cube.fbx> <transforms.fbx> <invalid.fbx>\n";
        return 2;
    }

    TestApp app;
    Aurora::WindowsApplicationOptions options;
    options.captureFrame = [&]() { return CheckSwitching(argv[1], argv[2], argv[3]); };
    return Aurora::RunWindowsApplication("", options);
}
