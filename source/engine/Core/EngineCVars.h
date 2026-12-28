#pragma once

namespace Aurora
{
	bool PresentVSyncEnabled();
	bool DX11DebugLayerEnabled();
	bool DX11ShaderDebugInfoEnabled(bool defaultEnabled);
	bool VulkanValidationLayerEnabled();
	bool VulkanRayTracingEnabled();
}
