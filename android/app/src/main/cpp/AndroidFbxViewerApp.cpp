#include "AndroidFbxViewerApp.h"

#include "AndroidFileSystem.h"
#include "Core/AgentServer.h"
#include "Core/Log.h"
#include "tinygltf/json.hpp"

#include <algorithm>
#include <android/asset_manager.h>
#include <cctype>
#include <fstream>
#include <optional>
#include <string_view>
#include <vector>

namespace FbxViewer
{
namespace
{

using namespace Aurora;
using nlohmann::json;

bool SyncAssetToFile(AAssetManager* mgr, const char* assetRelPath, const std::filesystem::path& destPath)
{
    std::error_code ec;
    if (std::filesystem::is_regular_file(destPath, ec) && std::filesystem::file_size(destPath, ec) > 0)
        return true;
    if (mgr == nullptr)
        return false;

    AAsset* asset = AAssetManager_open(mgr, assetRelPath, AASSET_MODE_STREAMING);
    if (asset == nullptr)
    {
        if (GLog)
            GLog->Warning("AndroidFbxViewerApp: missing APK asset '%s'", assetRelPath);
        return false;
    }

    const off64_t len = AAsset_getLength64(asset);
    if (len <= 0)
    {
        AAsset_close(asset);
        return false;
    }

    std::filesystem::create_directories(destPath.parent_path(), ec);
    std::ofstream out(destPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        AAsset_close(asset);
        if (GLog)
            GLog->Error("AndroidFbxViewerApp: cannot write '%s'", destPath.u8string().c_str());
        return false;
    }

    std::vector<char> buffer(64 * 1024);
    int rd = 0;
    while ((rd = AAsset_read(asset, buffer.data(), buffer.size())) > 0)
        out.write(buffer.data(), rd);
    AAsset_close(asset);
    return out.good();
}

std::string TrimCopy(std::string_view text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
        return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(first, last - first + 1));
}

std::string ToLowerAscii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string ExtractStringParam(const std::string& payload, const char* key)
{
    const json parsed = json::parse(payload, nullptr, false);
    if (parsed.is_object())
    {
        const auto it = parsed.find(key);
        if (it != parsed.end() && it->is_string())
            return TrimCopy(it->get_ref<const std::string&>());
        return {};
    }
    if (parsed.is_string())
        return TrimCopy(parsed.get_ref<const std::string&>());
    return TrimCopy(payload);
}

std::optional<bool> ExtractSidebarCollapsed(const std::string& payload, bool currentValue)
{
    const json parsed = json::parse(payload, nullptr, false);
    if (parsed.is_object())
    {
        const auto it = parsed.find("collapsed");
        if (it == parsed.end())
            return std::nullopt;
        if (it->is_boolean())
            return it->get<bool>();
        if (it->is_string())
        {
            const std::string v = ToLowerAscii(TrimCopy(it->get_ref<const std::string&>()));
            if (v == "true" || v == "1" || v == "yes") return true;
            if (v == "false" || v == "0" || v == "no") return false;
            if (v == "toggle") return !currentValue;
        }
        return std::nullopt;
    }

    const std::string raw = ToLowerAscii(TrimCopy(payload));
    if (raw == "true" || raw == "1" || raw == "yes") return true;
    if (raw == "false" || raw == "0" || raw == "no") return false;
    if (raw == "toggle") return !currentValue;
    return std::nullopt;
}

void BumpAdbRevision(const char* reason)
{
#if defined(GA_ENABLE_AGENT_RUNTIME) && GA_ENABLE_AGENT_RUNTIME
    GetAgentServer().BumpRevision(reason);
#else
    (void)reason;
#endif
}

} // namespace

AndroidFbxViewerApp& AndroidFbxViewerApp::Instance()
{
    static AndroidFbxViewerApp s_instance;
    return s_instance;
}

void AndroidFbxViewerApp::PrepareSampleAssets()
{
    MobileFbxViewer::PrepareSampleAssets([](const char* name, const std::filesystem::path& path) {
        return SyncAssetToFile(GetAndroidAssetManager(), name, path);
    });
}

bool AndroidFbxViewerApp::OnSurfaceCreated(CScreenAndroid* screen, ANativeWindow* window)
{
    if (window != nullptr)
        ANativeWindow_release(window); // The screen owns its own reference.
    PrepareSampleAssets();
    return MobileFbxViewer::OnSurfaceCreated(screen, screen->GetDensity());
}

void AndroidFbxViewerApp::OnSurfaceChanged(CScreenAndroid*, ANativeWindow* window, int width, int height)
{
    if (window != nullptr)
        ANativeWindow_release(window);
    MobileFbxViewer::OnSurfaceChanged(width, height);
}

void AndroidFbxViewerApp::OnSurfaceDestroyed(CScreenAndroid*)
{
    MobileFbxViewer::OnSurfaceDestroyed();
}

bool AndroidFbxViewerApp::OnMessage(const Aurora::AndroidMessage& message, Aurora::AndroidMessageReply& reply)
{
    if (message.command == "get_state")
    {
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "open_model")
    {
        std::string code, err;
        if (!OpenModelPathNow(ExtractStringParam(message.payload, "path"), code, err))
        {
            reply = AndroidMessageReply::Error(std::move(code), std::move(err));
            return true;
        }
        BumpAdbRevision("adb.open_model");
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "open_sample")
    {
        PrepareSampleAssets();
        std::string target = ExtractStringParam(message.payload, "name");
        if (target.empty())
        {
            const json parsed = json::parse(message.payload, nullptr, false);
            if (parsed.is_object())
            {
                const auto idxIt = parsed.find("index");
                if (idxIt != parsed.end() && idxIt->is_number_integer())
                    target = std::to_string(idxIt->get<int>());
            }
        }
        std::string code, err;
        if (!OpenSampleTargetNow(target, code, err))
        {
            reply = AndroidMessageReply::Error(std::move(code), std::move(err));
            return true;
        }
        BumpAdbRevision("adb.open_sample");
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "set_wireframe")
    {
        std::string err;
        if (!SetWireframeByName(ExtractStringParam(message.payload, "mode"), err))
        {
            reply = AndroidMessageReply::Error(initialized_ ? "invalid_mode" : "not_ready", std::move(err));
            return true;
        }
        BumpAdbRevision("adb.set_wireframe");
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "set_surface")
    {
        std::string err;
        if (!SetSurfaceByName(ExtractStringParam(message.payload, "mode"), err))
        {
            reply = AndroidMessageReply::Error(initialized_ ? "invalid_mode" : "not_ready", std::move(err));
            return true;
        }
        BumpAdbRevision("adb.set_surface");
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "set_sidebar")
    {
        const bool current = initialized_ ? controller_.UiState().sidebarCollapsed : sidebarCollapsed_;
        const std::optional<bool> collapsed = ExtractSidebarCollapsed(message.payload, current);
        if (!collapsed.has_value())
        {
            reply = AndroidMessageReply::Error("invalid_params", "Expected collapsed boolean or 'toggle'.");
            return true;
        }
        SetSidebarCollapsed(*collapsed);
        BumpAdbRevision("adb.set_sidebar");
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "align_view")
    {
        std::string err;
        if (!AlignViewByName(ExtractStringParam(message.payload, "axis"), err))
        {
            reply = AndroidMessageReply::Error(initialized_ ? "invalid_axis" : "not_ready", std::move(err));
            return true;
        }
        BumpAdbRevision("adb.align_view");
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "fit_view")
    {
        std::string err;
        if (!FitViewNow(err))
        {
            reply = AndroidMessageReply::Error("not_ready", std::move(err));
            return true;
        }
        BumpAdbRevision("adb.fit_view");
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "help")
    {
        const json result{
            {"app_commands", {"get_state", "open_model", "open_sample", "set_wireframe", "set_surface", "set_sidebar", "align_view", "fit_view"}},
            {"engine_commands", {"ping", "console", "cmd", "agent", "help"}},
            {"usage", "Send --es cmd <command> [--es payload <json>] or connect to localabstract:aurora_agent via adb forward."},
        };
        reply = AndroidMessageReply::Ok(result.dump(-1, ' ', false, json::error_handler_t::replace));
        return true;
    }

    return false;
}

} // namespace FbxViewer
