#include "Core/stdheader.h"
#include "DeviceWindowWin.h"

namespace Aurora
{

void DeviceWindowWinAPI::SetCapture()
{
	::SetCapture(m_hWnd);
}

void DeviceWindowWinAPI::ReleaseCapture()
{
	::ReleaseCapture();
}

void DeviceWindowWinAPI::HideCursor()
{
	::ShowCursor(FALSE);
}

void DeviceWindowWinAPI::ShowCursor()
{
	::ShowCursor(TRUE);
}

void DeviceWindowWinAPI::GetWindowPos(int& xPos, int& yPos) const
{
	RECT rect;
	::GetWindowRect(m_hWnd, &rect);
	xPos = static_cast<int>(rect.left);
	yPos = static_cast<int>(rect.top);
}

void DeviceWindowWinAPI::GetWindowSize(int& width, int& height) const
{
	RECT rect;
	::GetClientRect(m_hWnd, &rect);
	width = static_cast<int>(rect.right);
	height = static_cast<int>(rect.bottom);
}

void DeviceWindowWinAPI::GetCursorPos(int& xPos, int& yPos) const
{
	POINT pt;
	::GetCursorPos(&pt);
	::ScreenToClient(m_hWnd, &pt);
	xPos = static_cast<int>(pt.x);
	yPos = static_cast<int>(pt.y);
}

void DeviceWindowWinAPI::SetCursorPos(int xPos, int yPos) const
{
	POINT pt = {xPos, yPos};
	::ClientToScreen(m_hWnd, &pt);
	::SetCursorPos(pt.x, pt.y);
}

}  // namespace Aurora
