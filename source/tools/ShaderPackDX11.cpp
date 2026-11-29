#include "DX11/ShaderAssetsDX11.h"

#include <iostream>

int wmain(int argc, wchar_t* argv[])
{
    if (argc != 3)
    {
        std::cerr << "Usage: ShaderPackDX11 <shader-root> <output-pack>\n";
        return 2;
    }
    std::string error;
    if (!Aurora::PublishShaderPackDX11(argv[1], argv[2], error))
    {
        std::cerr << "error: " << error << '\n';
        return 1;
    }
    return 0;
}
