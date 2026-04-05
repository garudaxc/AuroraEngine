#include "Core/LogFormat.h"

#include <cstdio>

namespace Aurora
{

int LogFormatVsnprintf(char* buffer, size_t bufferSize, const char* format, va_list args)
{
    if (bufferSize == 0)
    {
        return 0;
    }
    const int result = std::vsnprintf(buffer, bufferSize, format, args);
    buffer[bufferSize - 1] = '\0';
    return result;
}

}  // namespace Aurora
