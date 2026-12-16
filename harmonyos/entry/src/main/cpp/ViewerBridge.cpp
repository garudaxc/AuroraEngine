#include "HarmonyHost.h"
#include "HarmonyPlatform.h"
#include "MobileFbxViewer.h"
#include "Core/Log.h"

#include <napi/native_api.h>
#include <rawfile/raw_file_manager.h>

#include <array>

namespace
{
using Aurora::HarmonyHost;
using Aurora::TouchEvent;

// The ArkTS UI thread owns these. The host serializes engine work on its render thread.
FbxViewer::MobileFbxViewer viewer;
HarmonyHost host;
NativeResourceManager* resources = nullptr;

template<size_t Count>
std::array<napi_value, Count> Arguments(napi_env env, napi_callback_info info)
{
    std::array<napi_value, Count> args{};
    size_t actual = Count;
    napi_get_cb_info(env, info, &actual, args.data(), nullptr, nullptr);
    return args;
}

std::string StringArgument(napi_env env, napi_value arg)
{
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

napi_value Initialize(napi_env env, napi_callback_info info)
{
    const auto args = Arguments<3>(env, info);
    if (resources)
        return Boolean(env, true);

    resources = OH_ResourceManager_InitNativeResourceManager(env, args[0]);
    Aurora::HarmonyHostCallbacks callbacks;
    callbacks.surfaceReady = [](Aurora::CScreen* screen, float density) {
        viewer.PrepareSampleAssets(Aurora::CopyHarmonyAsset);
        return viewer.OnSurfaceCreated(screen, density);
    };
    callbacks.resize = [](int width, int height) { viewer.OnSurfaceChanged(width, height); };
    callbacks.surfaceLost = [] { viewer.OnSurfaceDestroyed(); };
    callbacks.cancelInput = [] { viewer.ResetTouch(); };
    callbacks.frame = [](float dt) { viewer.OnFrame(dt); };
    try
    {
        if (host.Start(resources, StringArgument(env, args[1]), StringArgument(env, args[2]), std::move(callbacks)))
            return Boolean(env, true);
    }
    catch (const std::exception& error)
    {
        Aurora::GLog->Error("HarmonyOS initialization failed: %s", error.what());
    }
    if (resources)
        OH_ResourceManager_ReleaseNativeResourceManager(resources);
    resources = nullptr;
    return Boolean(env, false);
}

napi_value Shutdown(napi_env, napi_callback_info)
{
    host.Stop();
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
        host.SetForeground(foreground);
    return nullptr;
}

napi_value SurfaceCreated(napi_env env, napi_callback_info info)
{
    const auto args = Arguments<1>(env, info);
    if (const auto id = SurfaceId(env, args[0]))
        host.SurfaceCreated(id);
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
    return Boolean(env, id != 0 && host.SurfaceChanged(id, width, height, static_cast<float>(density)));
}

napi_value SurfaceDestroyed(napi_env env, napi_callback_info info)
{
    const auto args = Arguments<1>(env, info);
    if (const auto id = SurfaceId(env, args[0]))
        host.SurfaceDestroyed(id);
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
        host.Touch({static_cast<uint16_t>(type), id, static_cast<float>(x), static_cast<float>(y)});
    return nullptr;
}

napi_value RequestFrame(napi_env, napi_callback_info)
{
    host.RequestFrame();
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
