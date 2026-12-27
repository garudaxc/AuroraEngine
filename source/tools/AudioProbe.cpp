#include "Audio/Audio.h"
#include <iostream>
#include <fstream>

int wmain(int argc, wchar_t** argv)
try
{
    if (argc != 2 && argc != 3)
    {
        std::cerr << "AudioProbe [--catalog] <path>\n";
        return 2;
    }
    nlohmann::json data;
    std::string error;
    if (argc == 3 && std::wstring(argv[1]) == L"--catalog")
    {
        Aurora::Audio::Mixer mixer;
        if (!mixer.Mount(argv[2], error))
            throw std::runtime_error(error);
        data = mixer.Assets({}, true);
    }
    else if (argc != 2 || !Aurora::Audio::Probe(argv[1], true, data, error))
        throw std::runtime_error(error);
    std::cout << data.dump() << '\n';
    return 0;
}
catch (const std::exception& e)
{
    std::cerr << e.what() << '\n';
    return 1;
}
