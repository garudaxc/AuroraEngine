#pragma once

#include "System/Platform.h"

namespace Aurora
{

class Log
{
public:
    Log(void);
    ~Log(void);

    void Initialize();
    void Finalize();

    void Error(const char* text, ...);
    void Warning(const char* text, ...);

    void Info(const char* text, ...);

private:
    char m_TextBuffer[512];

    class ILock* m_pLock;
};

extern Log* GLog;

}  // namespace Aurora
