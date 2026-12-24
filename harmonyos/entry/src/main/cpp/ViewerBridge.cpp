#include "HarmonyHost.h"
#include "HarmonyPlatform.h"
#include "MobileFbxViewer.h"
#include "Core/AgentServer.h"
#include "Core/Log.h"

#include <napi/native_api.h>
#include <rawfile/raw_file_manager.h>

#include <array>

namespace
{
using Aurora::HarmonyHost;
using Aurora::TouchEvent;

// The ArkTS UI thread owns these. The host serializes engine work on its render thread.
// Keeping viewer before host guarantees host stops its worker thread before viewer is destroyed.
struct BridgeState
{
    FbxViewer::MobileFbxViewer viewer;
    HarmonyHost host;
};

BridgeState& State()
{
    static BridgeState instance;
    return instance;
}

FbxViewer::MobileFbxViewer& Viewer() { return State().viewer; }
HarmonyHost& Host() { return State().host; }
NativeResourceManager* resources = nullptr;
napi_threadsafe_function quitTsfn = nullptr;

template<size_t Count>
std::array<napi_value, Count> Arguments(napi_env env, napi_callback_info info, size_t* outActual = nullptr)
{
    std::array<napi_value, Count> args{};
    size_t actual = Count;
    napi_get_cb_info(env, info, &actual, args.data(), nullptr, nullptr);
    if (outActual)
        *outActual = actual;
    return args;
}

std::string StringArgument(napi_env env, napi_value arg)
{
    napi_valuetype type = napi_undefined;
    if (napi_typeof(env, arg, &type) != napi_ok || type != napi_string)
        return {};
    size_t size = 0;
    if (napi_get_value_string_utf8(env, arg, nullptr, 0, &size) != napi_ok)
        return {};
    std::string buffer(size + 1, '\0');
    napi_get_value_string_utf8(env, arg, buffer.data(), buffer.size(), &size);
    buffer.resize(size);
    return buffer;
}

uint64_t SurfaceId(napi_env env, napi_value arg)
{
    uint64_t id = 0;
    bool lossless = false;
    return napi_get_value_bigint_uint64(env, arg, &id, &lossless) == napi_ok && lossless ? id : 0;
}

napi_value Boolean(napi_env env, bool result)
{
    napi_value value;
    napi_get_boolean(env, result, &value);
    return value;
}

void CallQuitJs(napi_env env, napi_value jsCallback, void*, void*)
{
    if (env == nullptr || jsCallback == nullptr)
        return;
    napi_value undefined = nullptr;
    napi_get_undefined(env, &undefined);
    napi_value result = nullptr;
    napi_call_function(env, undefined, jsCallback, 0, nullptr, &result);
}

void ReleaseQuitTsfn()
{
    if (quitTsfn != nullptr)
    {
        napi_release_threadsafe_function(quitTsfn, napi_tsfn_abort);
        quitTsfn = nullptr;
    }
}

napi_value Initialize(napi_env env, napi_callback_info info)
{
    size_t actual = 0;
    const auto args = Arguments<6>(env, info, &actual);
    if (resources)
        return Boolean(env, true);
    if (actual < 3)
        return Boolean(env, false);

    const std::string filesDir = StringArgument(env, args[1]);
    const std::string cacheDir = StringArgument(env, args[2]);
    std::string agentMode = actual >= 4 ? StringArgument(env, args[3]) : std::string{};
    std::string agentSocket = actual >= 5 ? StringArgument(env, args[4]) : std::string{};
    if (agentMode.empty())
        agentMode = "dev";
    if (agentSocket.empty())
        agentSocket = "aurora_agent";

    ReleaseQuitTsfn();
    if (actual >= 6)
    {
        napi_valuetype type = napi_undefined;
        if (napi_typeof(env, args[5], &type) == napi_ok && type == napi_function)
        {
            napi_value resourceName = nullptr;
            napi_create_string_utf8(env, "GaEngineQuitCallback", NAPI_AUTO_LENGTH, &resourceName);
            if (napi_create_threadsafe_function(
                    env, args[5], nullptr, resourceName, 0, 1,
                    nullptr, nullptr, nullptr, CallQuitJs, &quitTsfn) != napi_ok)
            {
                quitTsfn = nullptr;
            }
        }
    }

    resources = OH_ResourceManager_InitNativeResourceManager(env, args[0]);
    Aurora::HarmonyHostCallbacks callbacks;
    callbacks.coreStarted = [] {
#if defined(GA_ENABLE_AGENT_RUNTIME) && GA_ENABLE_AGENT_RUNTIME
        Viewer().RegisterAgentBindings(Aurora::GetAgentServer());
#endif
    };
    callbacks.coreStopping = [] {
#if defined(GA_ENABLE_AGENT_RUNTIME) && GA_ENABLE_AGENT_RUNTIME
        Viewer().UnregisterAgentBindings(Aurora::GetAgentServer());
#endif
    };
    callbacks.surfaceReady = [](Aurora::CScreen* screen, float density) {
        Viewer().PrepareSampleAssets(Aurora::CopyHarmonyAsset);
        return Viewer().OnSurfaceCreated(screen, density);
    };
    callbacks.resize = [](int width, int height) { Viewer().OnSurfaceChanged(width, height); };
    callbacks.surfaceLost = [] { Viewer().OnSurfaceDestroyed(); };
    callbacks.cancelInput = [] { Viewer().ResetTouch(); };
    callbacks.frame = [](float dt) { Viewer().OnFrame(dt); };
    callbacks.captureFrame = [](Aurora::FramePixels& outPixels, bool includeUi, std::string& error) {
        return Viewer().CaptureFrame(outPixels, includeUi, error);
    };
    callbacks.renderDiagnosticFrame = [](std::string& error) {
        return Viewer().RenderDiagnosticFrame(error);
    };
    callbacks.requestQuit = [] {
        if (quitTsfn != nullptr)
            napi_call_threadsafe_function(quitTsfn, nullptr, napi_tsfn_nonblocking);
    };
    try
    {
        if (Host().Start(resources, filesDir, cacheDir, std::move(callbacks), agentMode, agentSocket))
            return Boolean(env, true);
    }
    catch (const std::exception& error)
    {
        Aurora::GLog->Error("HarmonyOS initialization failed: %s", error.what());
    }
    ReleaseQuitTsfn();
    if (resources)
        OH_ResourceManager_ReleaseNativeResourceManager(resources);
    resources = nullptr;
    return Boolean(env, false);
}

napi_value Shutdown(napi_env, napi_callback_info)
{
    Host().Stop();
    ReleaseQuitTsfn();
    if (resources)
        OH_ResourceManager_ReleaseNativeResourceManager(resources);
    resources = nullptr;
    return nullptr;
}

napi_value SetForeground(napi_env env, napi_callback_info info)
{
    const auto args = Arguments<1>(env, info);
    bool foreground = false;
    if (napi_get_value_bool(env, args[0], &foreground) == napi_ok)
        Host().SetForeground(foreground);
    return nullptr;
}

napi_value SurfaceCreated(napi_env env, napi_callback_info info)
{
    const auto args = Arguments<1>(env, info);
    if (const auto id = SurfaceId(env, args[0]))
        Host().SurfaceCreated(id);
    return nullptr;
}

napi_value SurfaceChanged(napi_env env, napi_callback_info info)
{
    const auto args = Arguments<4>(env, info);
    const auto id = SurfaceId(env, args[0]);
    int32_t width = 0;
    int32_t height = 0;
    double density = 1.0;
    napi_get_value_int32(env, args[1], &width);
    napi_get_value_int32(env, args[2], &height);
    napi_get_value_double(env, args[3], &density);
    return Boolean(env, id != 0 && Host().SurfaceChanged(id, width, height, static_cast<float>(density)));
}

napi_value SurfaceDestroyed(napi_env env, napi_callback_info info)
{
    const auto args = Arguments<1>(env, info);
    if (const auto id = SurfaceId(env, args[0]))
        Host().SurfaceDestroyed(id);
    return nullptr;
}

napi_value Touch(napi_env env, napi_callback_info info)
{
    const auto args = Arguments<4>(env, info);
    uint32_t type = 0;
    int32_t id = 0;
    double x = 0;
    double y = 0;
    if (napi_get_value_uint32(env, args[0], &type) == napi_ok && type <= TouchEvent::TouchCancel &&
        napi_get_value_int32(env, args[1], &id) == napi_ok &&
        napi_get_value_double(env, args[2], &x) == napi_ok &&
        napi_get_value_double(env, args[3], &y) == napi_ok)
        Host().Touch({static_cast<uint16_t>(type), id, static_cast<float>(x), static_cast<float>(y)});
    return nullptr;
}

napi_value RequestFrame(napi_env, napi_callback_info)
{
    Host().RequestFrame();
    return nullptr;
}

napi_value Register(napi_env env, napi_value exports)
{
    const napi_property_descriptor methods[] = {
        {"initialize", nullptr, Initialize, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"shutdown", nullptr, Shutdown, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setForeground", nullptr, SetForeground, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"surfaceCreated", nullptr, SurfaceCreated, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"surfaceChanged", nullptr, SurfaceChanged, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"surfaceDestroyed", nullptr, SurfaceDestroyed, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"touch", nullptr, Touch, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"requestFrame", nullptr, RequestFrame, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(methods) / sizeof(methods[0]), methods);
    return exports;
}
}

static napi_module viewerModule = {1, 0, nullptr, Register, "ga_fbxviewer", nullptr, {nullptr}};

extern "C" __attribute__((constructor)) void RegisterGaFbxViewer()
{
    napi_module_register(&viewerModule);
}
