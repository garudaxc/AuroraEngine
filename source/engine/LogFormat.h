#pragma once

#include <cstdarg>
#include <cstddef>

namespace Aurora
{

int LogFormatVsnprintf(char* buffer, size_t bufferSize, const char* format, va_list args);

}  // namespace Aurora
