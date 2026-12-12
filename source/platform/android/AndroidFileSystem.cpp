#include "Core/stdheader.h"
#include "AndroidFileSystem.h"
#include "Resource/FileSystem.h"
#include "Core/Log.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unistd.h>

namespace Aurora
{

namespace
{

std::mutex g_fsMutex;
::AAssetManager* g_assetManager = nullptr;
String g_internalDataPath;
String g_cachePath;

String NormalizePath(String p)
{
    std::replace(p.begin(), p.end(), '\\', '/');
    while (p.size() >= 2 && p[0] == '.' && p[1] == '/')
    {
        p.erase(0, 2);
    }
    return p;
}

String StripAssetsPrefix(const String& pathIn)
{
    String path = NormalizePath(pathIn);
    constexpr const char kPrefix[] = "assets/";
    constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
    if (path.size() >= kPrefixLen && std::strncmp(path.c_str(), kPrefix, kPrefixLen) == 0)
    {
        return path.substr(kPrefixLen);
    }
    return path;
}

class FileAsset : public File
{
public:
    FileAsset(AAsset* asset, const string& pathname, bool binary)
        : File(binary), mAsset(asset), mPathName(pathname)
    {
        const off64_t len = asset != nullptr ? AAsset_getLength64(asset) : 0;
        mSize = len > 0 ? static_cast<size_t>(len) : 0;
    }

    ~FileAsset() override
    {
        if (mAsset != nullptr)
        {
            AAsset_close(mAsset);
            mAsset = nullptr;
        }
    }

    size_t Size() const override
    {
        return mSize;
    }

    bool Read(void* data, int size) override
    {
        if (mAsset == nullptr || data == nullptr || size < 0)
        {
            return false;
        }
        if (size == 0)
        {
            return true;
        }

        auto* dst = static_cast<char*>(data);
        int remaining = size;
        while (remaining > 0)
        {
            const int rd = AAsset_read(mAsset, dst, static_cast<size_t>(remaining));
            if (rd <= 0)
            {
                return false;
            }
            dst += rd;
            remaining -= rd;
        }
        return true;
    }

    void Seek(size_t pos) override
    {
        if (mAsset != nullptr)
        {
            AAsset_seek64(mAsset, static_cast<off64_t>(pos), SEEK_SET);
        }
    }

    void Close() override
    {
        delete this;
    }

    const string& Pathname() const override
    {
        return mPathName;
    }

private:
    AAsset* mAsset = nullptr;
    size_t mSize = 0;
    string mPathName;
};

class AndroidFileSystem : public FileSystem
{
public:
    void SetRootPath(const string& path, bool addPak) override
    {
        std::lock_guard<std::mutex> lock(g_fsMutex);
        mRootPath = NormalizePath(path);
        if (!mRootPath.empty() && mRootPath.back() != '/')
        {
            mRootPath.push_back('/');
        }
        if (addPak && GLog != nullptr)
        {
            GLog->Warning("AndroidFileSystem: addPak is ignored in lightweight mode (%s)", path.c_str());
        }
    }

    bool AddPakFile(const string& pathname) override
    {
        if (GLog != nullptr)
        {
            GLog->Warning("AndroidFileSystem: AddPakFile is not supported in lightweight mode (%s)", pathname.c_str());
        }
        return false;
    }

    File* OpenFile(const string& Pathname, bool Binary = true) override
    {
        const String normalized = NormalizePath(Pathname);
        if (normalized.empty())
        {
            return nullptr;
        }

        // 1. Check direct/absolute local file or internal writable directory first.
        if (normalized[0] == '/')
        {
            if (File* local = FileSystem::OpenLocalFileRaw(normalized, Binary))
            {
                return local;
            }
        }
        else
        {
            String internalCandidate;
            String rootCandidate;
            {
                std::lock_guard<std::mutex> lock(g_fsMutex);
                if (!g_internalDataPath.empty())
                {
                    internalCandidate = FileSystem::CombinePath(g_internalDataPath, normalized);
                }
                if (!mRootPath.empty())
                {
                    rootCandidate = mRootPath + normalized;
                }
            }

            if (!internalCandidate.empty())
            {
                if (File* local = FileSystem::OpenLocalFileRaw(internalCandidate, Binary))
                {
                    return local;
                }
            }
            if (!rootCandidate.empty())
            {
                if (File* local = FileSystem::OpenLocalFileRaw(rootCandidate, Binary))
                {
                    return local;
                }
            }
        }

        // 2. Fallback to read-only APK assets via AAssetManager.
        ::AAssetManager* mgr = GetAndroidAssetManager();
        if (mgr == nullptr)
        {
            if (GLog != nullptr)
            {
                GLog->Error("AndroidFileSystem::OpenFile: AAssetManager is null (%s)", Pathname.c_str());
            }
            return nullptr;
        }

        const String assetRel = StripAssetsPrefix(normalized);
        AAsset* asset = AAssetManager_open(mgr, assetRel.c_str(), AASSET_MODE_RANDOM);
        if (asset == nullptr && !mRootPath.empty())
        {
            const String rootedAsset = StripAssetsPrefix(mRootPath + assetRel);
            if (rootedAsset != assetRel)
            {
                asset = AAssetManager_open(mgr, rootedAsset.c_str(), AASSET_MODE_RANDOM);
            }
        }
        if (asset == nullptr)
        {
            if (GLog != nullptr)
            {
                GLog->Error("AndroidFileSystem::OpenFile failed: %s", assetRel.c_str());
            }
            return nullptr;
        }

        return new FileAsset(asset, Pathname, Binary);
    }

    bool FileExist(const string& pathname) override
    {
        const String normalized = NormalizePath(pathname);
        if (normalized.empty())
        {
            return false;
        }

        if (normalized[0] == '/')
        {
            if (access(normalized.c_str(), F_OK) == 0)
            {
                return true;
            }
        }
        else
        {
            String internalCandidate;
            String rootCandidate;
            {
                std::lock_guard<std::mutex> lock(g_fsMutex);
                if (!g_internalDataPath.empty())
                {
                    internalCandidate = FileSystem::CombinePath(g_internalDataPath, normalized);
                }
                if (!mRootPath.empty())
                {
                    rootCandidate = mRootPath + normalized;
                }
            }

            if (!internalCandidate.empty() && access(internalCandidate.c_str(), F_OK) == 0)
            {
                return true;
            }
            if (!rootCandidate.empty() && access(rootCandidate.c_str(), F_OK) == 0)
            {
                return true;
            }
        }

        ::AAssetManager* mgr = GetAndroidAssetManager();
        if (mgr == nullptr)
        {
            return false;
        }

        const String assetRel = StripAssetsPrefix(normalized);
        AAsset* asset = AAssetManager_open(mgr, assetRel.c_str(), AASSET_MODE_UNKNOWN);
        if (asset != nullptr)
        {
            AAsset_close(asset);
            return true;
        }
        return false;
    }

private:
    String mRootPath;
};

AndroidFileSystem g_androidFileSystem;

}  // namespace

FileSystem* GFileSys = &g_androidFileSystem;

void SetAndroidAssetManager(::AAssetManager* mgr)
{
    std::lock_guard<std::mutex> lock(g_fsMutex);
    g_assetManager = mgr;
}

::AAssetManager* GetAndroidAssetManager()
{
    std::lock_guard<std::mutex> lock(g_fsMutex);
    return g_assetManager;
}

void SetAndroidStoragePaths(const String& internalDataPath, const String& cachePath)
{
    std::lock_guard<std::mutex> lock(g_fsMutex);
    g_internalDataPath = NormalizePath(internalDataPath);
    g_cachePath = NormalizePath(cachePath);
}

}  // namespace Aurora
