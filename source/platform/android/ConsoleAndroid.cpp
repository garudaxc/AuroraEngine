#include "Core/stdheader.h"
#include "Core/Console.h"
#include "Core/Log.h"

namespace Aurora
{

namespace
{
string* g_redirectBuffer = nullptr;
}  // namespace

Console::Console(void) = default;
Console::~Console(void) = default;

void Console::Init(void*)
{
}

void Console::Destroy()
{
    g_redirectBuffer = nullptr;
}

void Console::SetRedirect(string* pRedir)
{
    g_redirectBuffer = pRedir;
}

void Console::AppendText(const char* pMsg)
{
    if (pMsg == nullptr)
    {
        return;
    }
    if (GLog != nullptr)
    {
        GLog->Info("%s", pMsg);
    }
    if (g_redirectBuffer != nullptr)
    {
        *g_redirectBuffer += pMsg;
    }
}

void Console::ShowWindow()
{
}

void Console::HideWindow()
{
}

void Console::SwitchWindow()
{
}

bool Console::IsShowing()
{
    return false;
}

void Console::Test()
{
}

}  // namespace Aurora
