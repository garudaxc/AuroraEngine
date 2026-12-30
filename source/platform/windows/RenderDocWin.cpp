#include "RenderDocWin.h"

#include "Core/AgentServer.h"
#include "Core/Log.h"
#include "imgui.h"
#include "renderdoc/renderdoc_app.h"

#include <Windows.h>
#include <shellapi.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace Aurora::RenderDocWin
{
namespace
{
namespace fs = std::filesystem;
using json = nlohmann::json;
using Api = RENDERDOC_API_1_4_0;
constexpr int MaxFrames = 16;
constexpr int MaxDelay = 3600;

// Never unload a RenderDoc module while a graphics API might still reference its hooks.
Api* api = nullptr;

struct Request
{
    int frames = 0;
    int delay = 0;
    int skip = 0;
    bool active = false;
    std::vector<std::string> paths;
    std::string error;

    int Remaining() const { return frames - static_cast<int>(paths.size()); }
    bool Pending() const { return error.empty() && Remaining() > 0; }
    const char* State() const
    {
        if (!api) return "unavailable";
        if (!error.empty()) return "failed";
        if (active) return "capturing";
        if (Pending()) return "pending";
        return frames ? "completed" : "idle";
    }
};
Request request;

fs::path RegisteredDll()
{
    // The Vulkan implicit layer registration also finds non-default installation drives.
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\Vulkan\\ImplicitLayers", 0,
                      KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return {};
    fs::path result;
    for (DWORD i = 0; ; ++i)
    {
        wchar_t path[4096];
        DWORD length = static_cast<DWORD>(std::size(path)), type = 0, disabled = 1, size = sizeof(disabled);
        const auto status = RegEnumValueW(key, i, path, &length, nullptr, &type,
                                          reinterpret_cast<BYTE*>(&disabled), &size);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status == ERROR_MORE_DATA) continue;
        if (status != ERROR_SUCCESS) break;
        if (type == REG_DWORD && !disabled && _wcsicmp(fs::path(path).filename().c_str(), L"renderdoc.json") == 0)
        {
            result = fs::path(path).parent_path() / "renderdoc.dll";
            break;
        }
    }
    RegCloseKey(key);
    return result;
}

fs::path FindDll()
{
    if (const wchar_t* configured = _wgetenv(L"RENDERDOC_PATH"); configured && *configured)
    {
        fs::path path(configured);
        if (_wcsicmp(path.filename().c_str(), L"renderdoc.dll") != 0)
            path /= "renderdoc.dll";
        return path;
    }
    auto path = RegisteredDll();
    if (path.empty())
        if (auto* base = _wgetenv(L"ProgramFiles"))
            path = fs::path(base) / "RenderDoc" / "renderdoc.dll";
    return path;
}

std::string CapturePath(uint32_t index)
{
    uint32_t size = 0;
    if (!api->GetCapture(index, nullptr, &size, nullptr) || !size) return {};
    std::vector<char> name(static_cast<size_t>(size) + 1);
    if (!api->GetCapture(index, name.data(), &size, nullptr)) return {};
    return name.data();
}

json Status()
{
    const auto count = api ? api->GetNumCaptures() : 0;
    return {{"available", api != nullptr}, {"connected", api && api->IsTargetControlConnected()},
            {"state", request.State()}, {"frames", request.frames}, {"delay", request.delay},
            {"delay_remaining", request.skip}, {"remaining", request.Remaining()},
            {"completed", request.paths.size()}, {"captures", request.paths},
            {"capture_count", count}, {"latest", count ? CapturePath(count - 1) : std::string{}},
            {"error", request.error}};
}

void Fail(const char* reason)
{
    request.error = reason;
    if (GLog) GLog->Error("RenderDoc: %s", reason);
}

bool Queue(int frames, int delay)
{
    if (!api || request.Pending() || api->IsFrameCapturing()) return false;
    request = {};
    request.frames = frames;
    request.delay = request.skip = delay;
    return true;
}

bool InitError(const std::string& message)
{
    request.error = message;
    std::fprintf(stderr, "RenderDoc: %s\n", message.c_str());
    OutputDebugStringA(("RenderDoc: " + message + "\n").c_str());
    return false;
}
} // namespace

bool Initialize(bool requested)
{
    request = {};
    api = nullptr;
    HMODULE dll = GetModuleHandleW(L"renderdoc.dll");
    const bool external = dll != nullptr;
    if (!external)
    {
        if (!requested) return true;
        const auto path = FindDll();
        if (!path.is_absolute())
            return InitError("Set RENDERDOC_PATH to an absolute RenderDoc installation directory or DLL.");
        // The Vulkan loader reads the layer manifest when creating the instance.
        // Only the launched process is affected. Never edit the user's registry.
        if (!SetEnvironmentVariableW(L"ENABLE_VULKAN_RENDERDOC_CAPTURE", L"1"))
            return InitError("Could not enable the RenderDoc Vulkan layer.");
        dll = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll)
        {
            const auto code = GetLastError();
            return InitError("Cannot load " + path.u8string() + " (Windows error " +
                             std::to_string(code) + "). Check RENDERDOC_PATH.");
        }
    }

    auto getApi = reinterpret_cast<pRENDERDOC_GetAPI>(GetProcAddress(dll, "RENDERDOC_GetAPI"));
    void* raw = nullptr;
    if (!getApi || getApi(eRENDERDOC_API_Version_1_4_0, &raw) != 1 || !raw)
    {
        InitError("RenderDoc application API 1.4 or later is required.");
        return !requested;
    }
    api = static_cast<Api*>(raw);
    if (!external)
    {
        std::error_code ec;
        const wchar_t* directory = _wgetenv(L"AURORA_RENDERDOC_DIR");
        auto root = fs::absolute(directory && *directory ? fs::path(directory) : fs::path(L"RenderDoc"), ec);
        if (!ec) fs::create_directories(root, ec);
        if (ec) return InitError("Cannot create the capture directory. Check AURORA_RENDERDOC_DIR.");
        const auto prefix = root / ("Aurora-" + std::to_string(GetCurrentProcessId()));
        api->SetCaptureFilePathTemplate(prefix.u8string().c_str());
        api->MaskOverlayBits(0, 0);
    }

    // The host owns F12 so a paused simulation advances only via sim.step, and
    // RenderDoc's default hotkeys cannot start an overlapping capture at Present.
    api->SetCaptureKeys(nullptr, 0);
    return true;
}

void Attach(AgentServer& server)
{
    server.RegisterCommand({"renderdoc.status", "renderdoc", "Inspect the current capture request and latest RDC.",
        R"({"type":"object","properties":{}})"_schema, AgentPermission::ReadOnly, false},
        [](const json&, const AgentRequestContext&) { return AgentResponse::Ok(Status()); });
    server.RegisterCommand({"renderdoc.capture", "renderdoc",
        "Queue complete simulation frames. When paused, advance delay + frames with sim.step.",
        R"({"type":"object","properties":{"frames":{"type":"integer","minimum":1,"maximum":16},"delay":{"type":"integer","minimum":0,"maximum":3600}},"additionalProperties":false})"_schema,
        AgentPermission::AssetPersist, false},
        [](const json& params, const AgentRequestContext&) {
            for (const auto& item : params.items())
            {
                const auto& value = item.value();
                const bool frames = item.key() == "frames";
                if ((!frames && item.key() != "delay") || !value.is_number_integer() ||
                    value < (frames ? 1 : 0) || value > (frames ? MaxFrames : MaxDelay))
                    return AgentResponse::Fail("invalid_params", "Use integer frames (1-16) and delay (0-3600).");
            }
            if (!api)
                return AgentResponse::Fail("renderdoc_unavailable", "Launch under RenderDoc or use --renderdoc.");
            if (!Queue(params.value("frames", 1), params.value("delay", 0)))
                return AgentResponse::Fail("capture_busy", "A RenderDoc capture is pending or active.");
            return AgentResponse::Ok(Status());
        });
}

void Detach(AgentServer& server)
{
    server.UnregisterCommand("renderdoc.status");
    server.UnregisterCommand("renderdoc.capture");
}

bool OnHotkey()
{
    if (!api) return false;
    Queue(1, 0);
    return true;
}

Frame::Frame()
{
    if (!api || !request.Pending()) return;
    if (request.skip > 0)
    {
        --request.skip;
        return;
    }
    if (api->IsFrameCapturing())
    {
        Fail("Another capture is active.");
        return;
    }
    // Each Windows host has one graphics device and one swapchain (possibly hidden).
    api->StartFrameCapture(nullptr, nullptr);
    started_ = request.active = api->IsFrameCapturing() != 0;
    if (!started_)
        Fail("No capturable device. Check the RenderDoc Vulkan layer or launch from qrenderdoc.");
}

Frame::~Frame()
{
    if (started_) Finish(false);
}

void Frame::Finish(bool success)
{
    if (!started_) return;
    started_ = request.active = false;
    if (!success)
    {
        api->DiscardFrameCapture(nullptr, nullptr);
        Fail("Discarded a failed frame.");
        return;
    }
    const auto previous = api->GetNumCaptures();
    if (!api->EndFrameCapture(nullptr, nullptr) || api->GetNumCaptures() <= previous)
    {
        Fail("RenderDoc did not save the capture.");
        return;
    }
    const auto path = CapturePath(previous);
    std::error_code ec;
    if (path.empty() || !fs::is_regular_file(fs::u8path(path), ec) || !fs::file_size(fs::u8path(path), ec) || ec)
    {
        Fail("RenderDoc returned an invalid capture path or an empty file.");
        return;
    }
    request.paths.push_back(path);
    if (GLog) GLog->Info("RenderDoc: %s", path.c_str());
}

void DrawControls()
{
    if (!api || !ImGui::CollapsingHeader("RenderDoc")) return;
    ImGui::PushID("RenderDoc");
    static int delay = 0;
    static int frames = 1;
    static std::string openError;
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("Delay (frames)", &delay);
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("Frames", &frames);
    frames = std::clamp(frames, 1, MaxFrames);
    delay = std::clamp(delay, 0, MaxDelay);
    if (request.Pending())
        ImGui::Text("Captured %d/%d, delay %d", static_cast<int>(request.paths.size()), request.frames, request.skip);
    else if (ImGui::Button("Capture"))
        Queue(frames, delay);
    ImGui::SameLine();
    ImGui::TextDisabled("F12: one frame");
    if (!request.error.empty()) ImGui::TextWrapped("%s", request.error.c_str());
    const auto count = api->GetNumCaptures();
    if (count)
    {
        const auto path = CapturePath(count - 1);
        ImGui::TextWrapped("%s", path.c_str());
        if (ImGui::Button("Open latest"))
        {
            openError.clear();
            if (!api->LaunchReplayUI(0, ("\"" + path + "\"").c_str()))
                openError = "Could not launch the RenderDoc UI.";
        }
        ImGui::SameLine();
        if (ImGui::Button("Open folder"))
        {
            openError.clear();
            const auto folder = fs::u8path(path).parent_path();
            if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOW)) <= 32)
                openError = "Could not open the capture folder.";
        }
        if (!openError.empty()) ImGui::TextWrapped("%s", openError.c_str());
    }
    ImGui::PopID();
}
} // namespace Aurora::RenderDocWin
