#include "AndroidCharacterApp.h"

#include "AndroidFileSystem.h"
#include "MobileCharacterSample.h"
#include "Core/AgentServer.h"
#include "Core/CVarConfig.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/FrameCapture.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/RHI/Gui.h"
#include "Render/RHI/Renderer.h"
#include "Resource/FileSystem.h"
#include "Scene/InputInjector.h"
#include "tinygltf/json.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>

namespace
{
using namespace Aurora;
namespace fs = std::filesystem;

using AssetHandle = std::unique_ptr<AAsset, decltype(&AAsset_close)>;

AssetHandle OpenAsset(const std::string& name, int mode)
{
    auto* manager = GetAndroidAssetManager();
    AssetHandle asset(manager ? AAssetManager_open(manager, name.c_str(), mode) : nullptr, AAsset_close);
    if (!asset)
        throw std::runtime_error("Missing APK asset " + name);
    return asset;
}

bool IsVersion(const std::string& value)
{
    return value.size() == 64 && value.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// AssetManager does not expose a filesystem tree for glTF, FBX, recipes or
// pre-baked surfaces. Publish a new version only after all files are present.
fs::path InstallAssets()
{
    const auto index = OpenAsset("character-index.json", AASSET_MODE_BUFFER);
    const auto* bytes = static_cast<const char*>(AAsset_getBuffer(index.get()));
    if (!bytes)
        throw std::runtime_error("Cannot read character-index.json");
    const auto manifest = nlohmann::json::parse(bytes, bytes + AAsset_getLength64(index.get()));
    const auto version = manifest.at("version").get<std::string>();
    const auto& files = manifest.at("files");
    if (!IsVersion(version) || !files.is_object() || files.empty())
        throw std::runtime_error("Invalid character-index.json");

    const auto root = fs::u8path(GPlatform->GetInternalDataPath()) / "character";
    const auto assets = root / version / "assets";
    const auto marker = root / "current";
    std::string previous;
    std::ifstream(marker) >> previous;

    std::array<char, 64 * 1024> buffer;
    for (const auto& [name, size] : files.items())
    {
        auto path = fs::u8path(name);
        if (path.empty() || path.is_absolute() || path.lexically_normal() != path || *path.begin() == "..")
            throw std::runtime_error("Invalid APK path " + name);
        const auto target = assets / path;
        const auto length = size.get<std::uint64_t>();
        std::error_code ec;
        if (fs::file_size(target, ec) == length && !ec)
            continue;
        auto input = OpenAsset(name, AASSET_MODE_STREAMING);
        FileReplacement file(target);
        std::ofstream output(file.TemporaryPath(), std::ios::binary);
        std::uint64_t written = 0;
        int read = 0;
        while ((read = AAsset_read(input.get(), buffer.data(), buffer.size())) > 0)
        {
            output.write(buffer.data(), read);
            written += read;
        }
        output.close();
        if (!output || read < 0 || length != written)
            throw std::runtime_error("Could not extract APK asset " + name);
        file.Commit();
    }
    if (previous != version)
    {
        FileReplacement next(marker);
        std::ofstream output(next.TemporaryPath());
        output << version;
        output.close();
        if (!output)
            throw std::runtime_error("Could not save character asset version");
        next.Commit();
        if (IsVersion(previous))
        {
            std::error_code ec;
            fs::remove_all(root / previous / "assets", ec);
            fs::remove(root / previous, ec);
        }
    }
    return assets;
}

class AndroidCharacterApp final : public TouchEventListener
{
public:
    explicit AndroidCharacterApp(std::string demo) : demo_(std::move(demo)) {}

    void OnTouchEvent(const TouchEvent& event) override { CharacterSample::Touch(event); }

    bool Create(CScreenAndroid* screen)
    {
        try
        {
            if (assets_.empty())
            {
                const auto assets = InstallAssets();
                const auto config = LoadCVarConfig(assets / "mobile.cfg");
                if (config.status != CVarConfigStatus::Ok)
                    throw std::runtime_error("Cannot load mobile.cfg: " + config.error);
                for (const auto& issue : config.diagnostics)
                    GLog->Warning("mobile.cfg line %zu: skipped %s (reason %d)",
                        issue.line, issue.name.c_str(), static_cast<int>(issue.issue));
                GLog->Info("CharacterSample: applied %zu mobile settings", config.applied);
                assets_ = assets;
            }
            if (!IRenderDevice::CreateDevice(RendererType::Vulkan, screen))
                throw std::runtime_error("Vulkan device initialization failed");
            if (!EnableGui(screen))
                throw std::runtime_error("GUI initialization failed");
            gui_ = true;
            AgentServer* agent = nullptr;
#if GA_ENABLE_AGENT_RUNTIME
            agent = &GetAgentServer();
#endif
            std::string error;
            if (!CharacterSample::Start(assets_, demo_, agent, error))
                throw std::runtime_error(error);
            GEventDisPatcher->AddTouchEventListener(this);
            started_ = true;
            return true;
        }
        catch (const std::exception& e)
        {
            GLog->Error("CharacterSample initialization: %s", e.what());
            Destroy();
            return false;
        }
    }

    void Destroy()
    {
        FrameCapture::Cancel();
        if (started_)
        {
            GEventDisPatcher->RemoveTouchEventListener(this);
            CancelInput();
            started_ = false;
        }
        if (GRenderDevice)
            GRenderDevice->PrepareForShutdown();
        if (gui_)
        {
            CharacterSample::Stop();
            GuiCleanup();
            gui_ = false;
        }
        if (GRenderDevice)
        {
            GRenderDevice->Shutdown();
            GRenderDevice = nullptr;
        }
    }

    static void CancelInput()
    {
        InputInjector::Get().Reset(GEventDisPatcher);
        CharacterSample::CancelTouches();
    }

    // Agent refresh and readback render without advancing simulation.
    bool Frame(std::optional<float> dt, FramePixels* pixels, bool includeUi, std::string& error)
    {
        unsigned width = 0, height = 0;
        GRenderDevice->GetFrameBufferSize(width, height);
        if (!width || !height)
        {
            error = "Empty CharacterSample framebuffer";
            return false;
        }
        Profiler& profiler = Profiler::Get();
        profiler.BeginFrame();
        if (!dt) FrameCapture::Kind(pixels ? "capture" : "refresh");
        bool ok = false;
        {
            GA_PROFILE_SCOPE_CAT("Frame", ProfileCategory::Frame);
            if (dt)
            {
                GA_PROFILE_SCOPE_CAT("App::OnUpdate", ProfileCategory::Update);
                InputInjector::Get().TickFrame(GEventDisPatcher);
                CharacterSample::Update(*dt);
            }
            {
                GA_PROFILE_SCOPE_CAT("App::OnRender", ProfileCategory::Render);
                GuiNewFrame();
                ok = CharacterSample::Render(includeUi, error);
            }
            const auto drawUi = [] {
                GA_PROFILE_SCOPE_CAT("GuiRender", ProfileCategory::UI);
                GuiRender();
            };
            if (includeUi)
                drawUi();
            if (ok && pixels)
            {
                ok = GRenderDevice->FinishFrame() && ReadRenderFrame(*pixels);
                if (!ok)
                    error = "CharacterSample frame readback failed";
            }
            if (!includeUi)
                drawUi();
            {
                GA_PROFILE_SCOPE_CAT("Present", ProfileCategory::Present);
                if (!GRenderDevice->Present() && ok)
                {
                    ok = false;
                    error = "CharacterSample present failed";
                }
            }
        }
        const auto stats = GRenderDevice->GetPresentationStats();
        profiler.SetPresentationStats(stats.queued, stats.skipped);
        profiler.EndFrame();
        return ok;
    }

private:
    std::string demo_;
    fs::path assets_;
    bool gui_ = false;
    bool started_ = false;
};
} // namespace

Aurora::AndroidHostCallbacks BuildCharacterCallbacks(std::string demo)
{
    using namespace Aurora;
    auto app = std::make_shared<AndroidCharacterApp>(std::move(demo));
    AndroidHostCallbacks callbacks;
    callbacks.onSurfaceCreated = [app](CScreenAndroid* screen, ANativeWindow* window) {
        ANativeWindow_release(window); // CScreenAndroid retains a reference.
        return app->Create(screen);
    };
    callbacks.onSurfaceChanged = [](CScreenAndroid*, ANativeWindow* window, int width, int height) {
        ANativeWindow_release(window);
        if (width > 0 && height > 0)
            GRenderDevice->ResizeFrameBuffer(width, height);
    };
    callbacks.onPause = AndroidCharacterApp::CancelInput;
    callbacks.onSurfaceDestroyed = [app](CScreenAndroid*) { app->Destroy(); };
    callbacks.onCoreStopping = []() { CharacterSample::Stop(false); };
    callbacks.onFrame = [app](float dt) {
        std::string error;
        if (app->Frame(dt, nullptr, true, error))
            return true;
        GLog->Error("CharacterSample frame: %s", error.c_str());
        return false;
    };
    callbacks.onCaptureFrame = [app](FramePixels& pixels, bool includeUi, std::string& error) {
        return app->Frame(std::nullopt, &pixels, includeUi, error);
    };
    callbacks.onRenderDiagnosticFrame = [app](std::string& error) {
        return app->Frame(std::nullopt, nullptr, true, error);
    };
    return callbacks;
}
