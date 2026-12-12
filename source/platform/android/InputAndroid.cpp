#include "InputAndroid.h"

namespace Aurora
{

class AndroidEventDispatcher : public EventDispatcher
{
public:
    void OnTouch(const TouchEvent& event)
    {
        DispatchTouchEvent(event);
    }

    void OnKey(const KeyEvent& event)
    {
        DispatchKeyEvent(event);
    }
};

static AndroidEventDispatcher g_androidEventDispatcher;
EventDispatcher* GEventDisPatcher = &g_androidEventDispatcher;

void DispatchAndroidTouchEvent(const TouchEvent& event)
{
    g_androidEventDispatcher.OnTouch(event);
}

void DispatchAndroidKeyEvent(const KeyEvent& event)
{
    g_androidEventDispatcher.OnKey(event);
}

}  // namespace Aurora
