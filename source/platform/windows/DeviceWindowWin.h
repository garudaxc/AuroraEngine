#pragma once

#include "Render/RHI/DeviceWindow.h"
#include <windows.h>

namespace Aurora
{

class DeviceWindowWinAPI : public DeviceWindow
{
public:
	explicit DeviceWindowWinAPI(HWND hWnd) : m_hWnd(hWnd) {}
	~DeviceWindowWinAPI() override = default;

	void SetCapture() override;
	void ReleaseCapture() override;
	void HideCursor() override;
	void ShowCursor() override;

	void GetWindowPos(int& xPos, int& yPos) const override;
	void GetWindowSize(int& width, int& height) const override;
	void GetCursorPos(int& xPos, int& yPos) const override;
	void SetCursorPos(int xPos, int yPos) const override;

private:
	HWND m_hWnd;
};

}  // namespace Aurora
