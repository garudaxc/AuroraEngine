# HarmonyOS FBXViewer

FBXViewer is the first AuroraEngine application on HarmonyOS. This project targets HarmonyOS API 26 on `arm64-v8a` phones and uses the existing Vulkan 1.1 renderer.

## Platform interfaces

| Layer | Windows | Android | HarmonyOS |
| --- | --- | --- | --- |
| Window and lifecycle | Win32 message loop and `HWND` | Java/JNI, `AndroidHost` and `ANativeWindow` | ArkTS `UIAbility`, `XComponentController`, Node-API and `HarmonyHost` |
| Paths and resource access | `CPlatform` and local files or asset packs | App files/cache and APK assets through `FileSystem` | App files/cache and HAP `rawfile` through `FileSystem` |
| Diagnostics | Windows log backend | logcat | HiLog tag `GaEngine` |
| Input | Win32 mouse and keyboard | Java touch events | ArkUI touch events converted from vp to framebuffer pixels |
| Graphics | DX11 or Vulkan | Vulkan and Android surface | Vulkan and `VK_OHOS_surface` |

`EventDispatcher`, `IThread`, locks, timers, the Vulkan renderer and FBXViewer core remain common engine code. Android and HarmonyOS share the mobile preview lifecycle, ImGui touch behavior and model gestures. `ga_platform_ohos` provides the HarmonyOS host independently of FBXViewer. The HAP module binds the Viewer callbacks to that host.

The Node-API bridge supplies the resource manager and sandbox paths at startup. The render thread initializes the engine, then creates the Vulkan device when the surface has a nonzero extent. ArkUI display sync requests a frame while the page is visible and sized. This thread also handles input, surface updates and resource destruction. Surface destruction finishes on the render thread before the bridge returns to ArkUI. The mobile Viewer restores its selected model, display style and camera when the surface is recreated.

The Viewer reads shader manifests and SPIR-V directly from `rawfile/fbxviewer.vulkan`. It stages the built-in models under the app's files directory so FBX animation discovery can resolve the companion file next to the model. The HarmonyOS Inspector presents the sample list.

## Build on Windows

Install DevEco Studio with the HarmonyOS 26.0.1 SDK, CMake, Ninja and the LunarG Vulkan SDK with DXC, SPIRV-Tools and SPIRV-Reflect sources. Run the following from the repository root.

```powershell
$env:DEVECO_HOME = 'E:\Program Files\DevEco Studio'
$env:VULKAN_SDK = 'E:\VulkanSDK\1.4.363.1'

.\tools\build_harmonyos.ps1 -Mode NativeOnly
.\tools\build_harmonyos.ps1 -Mode Hap
```

`NativeOnly` places the library under `intermediate/harmonyos/arm64-v8a/Debug`. `Hap` compiles and validates the shaders, stages the FBX assets, resolves the local Node-API package and runs Hvigor. Look for the HAP under `harmonyos/entry/build/default/outputs/default`. Both modes accept `-Config Release`.

To build from DevEco Studio, run `.\tools\build_harmonyos.ps1 -Mode PrepareAssets`, then open `harmonyos` with `VULKAN_SDK` set in DevEco Studio's environment. The script creates the project-local build profile from the checked-in example. DevEco Studio 26.0.1 stores new debug signing settings in `.sign/sign-config.json5`. Re-run asset preparation after changing the Viewer shaders or sample assets.

## Device smoke test

Configure automatic debug signing for the connected device in DevEco Studio, then rebuild the HAP. Install the signed package using DevEco Studio or `hdc install <signed-hap>`. Launch `com.gaengine.fbxviewer` and use the Inspector to switch between Cube, Material UV and Animated Model. Check animation playback and seeking, single-finger rotation, two-finger pinch and pan, and Inspector interaction. Rotate the screen and put the app into the background before reopening it. The viewer should resume with the same model and view. Use the `GaEngine` tag in HiLog when diagnosing startup and presentation errors.
