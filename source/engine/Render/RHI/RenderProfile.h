#pragma once

namespace Aurora
{
enum class RenderProfile { Desktop, Mobile };

// A process owns one device at a time. Select its rendering policy at startup,
// before creating any device or worker that might consume shader/texture data.
// Keep the selection across surface loss and device recreation.
namespace RenderProfileDetail
{
#if defined(GA_PLATFORM_ANDROID) && ((defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER) || defined(GA_ANDROID_CHARACTER))
inline constexpr RenderProfile profile = RenderProfile::Mobile;
#elif defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
inline constexpr RenderProfile profile = RenderProfile::Desktop;
#else
inline RenderProfile profile = RenderProfile::Desktop;
inline bool locked = false;
#endif
}

inline RenderProfile GetRenderProfile() noexcept { return RenderProfileDetail::profile; }
inline bool IsMobileRender() noexcept { return GetRenderProfile() == RenderProfile::Mobile; }
inline bool UseMobileReflections() noexcept
{
#if defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
    // The mobile FBXViewer shaders omit SSR even without the CharacterSample optimizations.
    return true;
#else
    return IsMobileRender();
#endif
}

inline bool SetRenderProfile(RenderProfile profile) noexcept
{
#if !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
    if (!RenderProfileDetail::locked)
        RenderProfileDetail::profile = profile;
#endif
    return profile == GetRenderProfile();
}

inline void LockRenderProfile() noexcept
{
#if !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
    RenderProfileDetail::locked = true;
#endif
}
} // namespace Aurora
