#include "Core/EngineCVars.h"
#include "Core/CmdSystem.h"
#include "Core/Profiler.h"
#include "Core/StartupProfiler.h"
#include "Render/Textures/AsyncBlockCompressor.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/Visibility/GpuDrivenScene.h"
#include "Render/Environment/CloudBake.h"
#include "Render/Ocean/OceanRenderer.h"
#include "Render/Environment/PhysicalSky.h"
#include "Render/Lighting/ClusteredLighting.h"
#include "Render/Diagnostics/RenderVisualization.h"
#include "Render/Lighting/RtaoPass.h"
#include "Render/Lighting/RtShadowPass.h"

namespace Aurora
{
	bool PresentVSyncEnabled()
	{
		static CVar<bool> sync{"r.Present.VSync", true, CVarFlags::Engine,
			"Synchronize presentation to refresh. Read at swapchain creation."};
		return sync.Get();
	}

#if defined(USE_DX11)
	namespace
	{
#if defined(_DEBUG)
		constexpr bool DefaultDX11DebugLayer = true;
#else
		constexpr bool DefaultDX11DebugLayer = false;
#endif

		bool ValidShaderDebugMode(const std::string& mode)
		{
			return mode == "auto" || mode == "on" || mode == "off";
		}

		struct DX11CVars
		{
			CVar<bool> debugLayer{"r.D3D11.DebugLayer", DefaultDX11DebugLayer, CVarFlags::Engine,
				"Enable the D3D11 debug layer. Applies when the device is created. Set at startup to use it on the current device."};
			CVar<std::string> shaderDebugInfo{"r.D3D11.ShaderDebugInfo", "auto", CVarFlags::Engine, ValidShaderDebugMode,
				"Debug information for DX11 source shader assets: auto, on, or off. Applies when the shader library is opened."};
		};

		DX11CVars& GetDX11CVars()
		{
			static DX11CVars variables;
			return variables;
		}
	}

	bool DX11DebugLayerEnabled()
	{
		return GetDX11CVars().debugLayer.Get();
	}

	bool DX11ShaderDebugInfoEnabled(bool defaultEnabled)
	{
		const auto& mode = GetDX11CVars().shaderDebugInfo.Get();
		return mode == "auto" ? defaultEnabled : mode == "on";
	}
#endif

#if defined(USE_VULKAN)
	namespace
	{
#if defined(_DEBUG)
		constexpr bool DefaultVulkanValidationLayer = true;
#else
		constexpr bool DefaultVulkanValidationLayer = false;
#endif

		struct VulkanCVars
		{
			CVar<bool> validationLayer{"r.Vulkan.ValidationLayer", DefaultVulkanValidationLayer, CVarFlags::Engine,
				"Enable the Vulkan validation layer. Applies when the device is created."};
#if defined(_WIN32) && !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
			CVar<bool> rayTracing{"r.Vulkan.RayTracing", true, CVarFlags::Engine,
				"Enable PC Vulkan hardware ray tracing (VK_KHR_acceleration_structure + VK_KHR_ray_query). Applies when the device is created."};
#endif
		};

		VulkanCVars& GetVulkanCVars()
		{
			static VulkanCVars variables;
			return variables;
		}
	}

	bool VulkanValidationLayerEnabled()
	{
		return GetVulkanCVars().validationLayer.Get();
	}

	bool VulkanRayTracingEnabled()
	{
#if defined(_WIN32) && !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
		return GetVulkanCVars().rayTracing.Get();
#else
		return false;
#endif
	}
#else
	bool VulkanValidationLayerEnabled()
	{
		return false;
	}

	bool VulkanRayTracingEnabled()
	{
		return false;
	}
#endif

	void RegisterEngineCVars()
	{
		PresentVSyncEnabled();
		RegisterProfilerCVars();
		RegisterStartupProfilerCVars();
		RegisterDirectionalShadowCVars();
		RegisterGpuDrivenCVars();
		RegisterAtmosphereCVars();
		RegisterCloudCVars();
		RegisterOceanCVars();
		RegisterForwardPlusCVars();
		RegisterTextureAsyncCVars();
		RegisterRenderVisualizationCVars();
		RegisterRtaoCVars();
		RegisterRtShadowCVars();
#if defined(USE_DX11)
		GetDX11CVars();
#endif
#if defined(USE_VULKAN)
		GetVulkanCVars();
#endif
	}
}
