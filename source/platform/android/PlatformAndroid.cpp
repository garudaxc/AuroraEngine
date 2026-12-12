#include "Core/stdheader.h"
#include "System/Platform.h"
#include "Core/Log.h"
#include "Resource/FileSystem.h"
#include "AndroidFileSystem.h"

#include <android/asset_manager.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fnmatch.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

namespace Aurora
{

namespace
{
std::mutex g_pathMutex;
String g_internalDataPath = ".";
String g_cachePath = ".";

String StripAssetsPrefix(String path)
{
    std::replace(path.begin(), path.end(), '\\', '/');
    while (path.size() >= 2 && path[0] == '.' && path[1] == '/')
    {
        path.erase(0, 2);
    }
    constexpr const char kPrefix[] = "assets/";
    constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
    if (path.size() >= kPrefixLen && std::strncmp(path.c_str(), kPrefix, kPrefixLen) == 0)
    {
        return path.substr(kPrefixLen);
    }
    if (path == "assets")
    {
        return "";
    }
    return path;
}
}  // namespace

void InitPlatform()
{
    if (GLog != nullptr)
    {
        GLog->Info("InitPlatform: Android (internal=%s, cache=%s)",
                   GPlatform->GetInternalDataPath().c_str(),
                   GPlatform->GetCachePath().c_str());
    }
}

static CPlatform _GPlatform;
CPlatform* GPlatform = &_GPlatform;

CScreen* CPlatform::MainScreen = nullptr;

String CPlatform::GetWorkingPath() const
{
    return GetInternalDataPath();
}

String CPlatform::GetInternalDataPath() const
{
    std::lock_guard<std::mutex> lock(g_pathMutex);
    return g_internalDataPath;
}

String CPlatform::GetCachePath() const
{
    std::lock_guard<std::mutex> lock(g_pathMutex);
    return g_cachePath;
}

void CPlatform::SetAppPaths(const String& internalDataPath, const String& cachePath)
{
    {
        std::lock_guard<std::mutex> lock(g_pathMutex);
        g_internalDataPath = internalDataPath.empty() ? "." : internalDataPath;
        g_cachePath = cachePath.empty() ? "." : cachePath;
    }
    SetAndroidStoragePaths(internalDataPath, cachePath);
}

bool CPlatform::IsFileExist(const String& pathName) const
{
    if (access(pathName.c_str(), F_OK) == 0)
    {
        return true;
    }
    return GFileSys != nullptr && GFileSys->FileExist(pathName);
}

Array<String> CPlatform::ListFile(const String& InPath, const String& InFilter) const
{
    Array<String> result;
    const String pattern = InFilter.empty() ? "*" : InFilter;

    DIR* dir = opendir(InPath.c_str());
    if (dir != nullptr)
    {
        struct dirent* ent;
        while ((ent = readdir(dir)) != nullptr)
        {
            if (ent->d_name[0] == '.' &&
                (ent->d_name[1] == '\0' || (ent->d_name[1] == '.' && ent->d_name[2] == '\0')))
            {
                continue;
            }

            String full = InPath;
            if (!full.empty() && full.back() != '/')
            {
                full.push_back('/');
            }
            full += ent->d_name;

            struct stat st;
            if (stat(full.c_str(), &st) != 0 || S_ISDIR(st.st_mode))
            {
                continue;
            }

            if (fnmatch(pattern.c_str(), ent->d_name, 0) == 0)
            {
                result.push_back(ent->d_name);
            }
        }
        closedir(dir);
        return result;
    }

    if (::AAssetManager* mgr = GetAndroidAssetManager())
    {
        const String assetDirPath = StripAssetsPrefix(InPath);
        AAssetDir* assetDir = AAssetManager_openDir(mgr, assetDirPath.c_str());
        if (assetDir != nullptr)
        {
            while (const char* filename = AAssetDir_getNextFileName(assetDir))
            {
                if (fnmatch(pattern.c_str(), filename, 0) == 0)
                {
                    result.push_back(filename);
                }
            }
            AAssetDir_close(assetDir);
            return result;
        }
    }

    if (GLog != nullptr)
    {
        GLog->Error("ListFile: opendir failed for %s errno=%d", InPath.c_str(), errno);
    }
    return result;
}

String CPlatform::GetShaderFilePath() const
{
    return "shaders";
}

}  // namespace Aurora
