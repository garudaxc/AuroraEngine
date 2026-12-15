#include "Core/stdheader.h"
#include "Scene/Input.h"
#include "DeviceWindowWin.h"
#include <windows.h>
#include <windowsx.h>
#include <vector>

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A // (not always defined)
#endif
#ifndef WHEEL_DELTA
#define WHEEL_DELTA 120 // (not always defined)
#endif

namespace Aurora
{

	// default dispatcher on windows
	class WindowsEventDispatcher : public EventDispatcher
	{
	public:
		WindowsEventDispatcher();
		void OnMessage(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);
	};

	WindowsEventDispatcher::WindowsEventDispatcher()
	{
	}

	void WindowsEventDispatcher::OnMessage(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
	{
		static uint16 eventType[] = {MouseEvent::MouseMove,
			MouseEvent::LButtonDown, MouseEvent::LButtonUp, MouseEvent::LButtonDown,
			MouseEvent::RButtonDown, MouseEvent::RButtonUp, MouseEvent::RButtonDown,
			MouseEvent::MButtonDown, MouseEvent::MButtonUp, MouseEvent::MButtonDown,
			MouseEvent::MouseWheel};

		DeviceWindowWinAPI dw(hWnd);

		switch(message)
		{
		case WM_INPUT:
			{
				UINT size = 0;
				GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
				if (size > 0)
				{
					std::vector<BYTE> buffer(size);
					if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, buffer.data(), &size,
							sizeof(RAWINPUTHEADER)) == size)
					{
						const auto* raw = reinterpret_cast<const RAWINPUT*>(buffer.data());
						if (raw->header.dwType == RIM_TYPEMOUSE &&
							(raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0 &&
							(raw->data.mouse.lLastX != 0 || raw->data.mouse.lLastY != 0))
						{
							MouseEvent mouseEvent;
							mouseEvent.Type = MouseEvent::RawDelta;
							mouseEvent.deltaX = static_cast<int>(raw->data.mouse.lLastX);
							mouseEvent.deltaY = static_cast<int>(raw->data.mouse.lLastY);
							mouseEvent.pWindow = &dw;
							DispatchMouseEvent(mouseEvent);
						}
					}
				}
				break;
			}

			// mouse event
		case WM_MOUSEMOVE:
		case WM_LBUTTONDOWN:
		case WM_LBUTTONUP:
		case WM_LBUTTONDBLCLK:
		case WM_MBUTTONDOWN:
		case WM_MBUTTONUP:
		case WM_MBUTTONDBLCLK:
		case WM_RBUTTONDOWN:
		case WM_RBUTTONUP:
		case WM_RBUTTONDBLCLK:
		case WM_MOUSEWHEEL:
			{
				MouseEvent mouseEvent;

				mouseEvent.Type = eventType[message - 0x0200];
				mouseEvent.Param = (uint16)wParam;

				mouseEvent.xPos = GET_X_LPARAM(lParam);
				mouseEvent.yPos = GET_Y_LPARAM(lParam);

				if (message == WM_MOUSEWHEEL)
				{
					mouseEvent.zDelta = (short)HIWORD(wParam);
					POINT client{mouseEvent.xPos, mouseEvent.yPos};
					ScreenToClient(hWnd, &client);
					mouseEvent.xPos = client.x;
					mouseEvent.yPos = client.y;
				}
				else
					mouseEvent.zDelta = 0;

				mouseEvent.pWindow = &dw;

				DispatchMouseEvent(mouseEvent);
				break;
			}

			// key event
		case WM_KEYDOWN:
		case WM_KEYUP:
		case WM_SYSKEYDOWN:
		case WM_SYSKEYUP:
			{
				KeyEvent keyEvent;
				keyEvent.Code = (unsigned int)wParam;
				if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN)
					keyEvent.Type = KeyEvent::KeyDown;
				else
					keyEvent.Type = KeyEvent::KeyUp;

				DispatchKeyEvent(keyEvent);
				break;
			}
		}
	}


//////////////////////////////////////////////////////////////////////////

	static WindowsEventDispatcher eventDispatcher;
	EventDispatcher* GEventDisPatcher = &eventDispatcher;


	void WindowsInputWndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
	{
		eventDispatcher.OnMessage(hWnd, uMsg, wParam, lParam);
	}
}//end of namespace
