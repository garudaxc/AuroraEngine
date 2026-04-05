#pragma once

#include "Core/stdheader.h"

namespace Aurora
{

struct AuroraShaderError
{
    bool ok = true;
    String message;
    String path;
    int line = 0;
};

inline AuroraShaderError AuroraShaderOk()
{
    return AuroraShaderError{};
}

inline AuroraShaderError AuroraShaderFail(String msg, String path = {}, int line = 0)
{
    AuroraShaderError e;
    e.ok = false;
    e.message = std::move(msg);
    e.path = std::move(path);
    e.line = line;
    return e;
}

}  // namespace Aurora
