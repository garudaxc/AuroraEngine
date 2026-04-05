// Out-of-line definitions used by Shader.cpp / OpenGLShaderLibrary.cpp when GFileSys is null at runtime.
// Full desktop FileSystem.cpp is not linked on Android to avoid zip + duplicate GFileSys.

#include "Core/stdheader.h"
#include "Resource/FileSystem.h"

namespace Aurora
{

string File::ReadAsString()
{
    if (Size() == 0 || mBinary)
    {
        return string();
    }

    string s(Size() + 1, '\0');
    Read(&s[0], static_cast<int>(Size()));

    return s;
}

String FileSystem::CombinePath(const String& InBasePath, const String& SubPath)
{
    const int Position = static_cast<int>(InBasePath.find_last_not_of("\\/"));
    return InBasePath.substr(0, static_cast<size_t>(Position + 1)) + '/' + SubPath;
}

}  // namespace Aurora
