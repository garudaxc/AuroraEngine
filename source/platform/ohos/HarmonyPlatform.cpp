#include "HarmonyPlatform.h"

#include "Core/Log.h"
#include "Core/LogBackend.h"
#include "Resource/FileSystem.h"
#include "System/Platform.h"

#include <hilog/log.h>
#include <rawfile/raw_file_manager.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <fnmatch.h>
#include <stdexcept>

namespace Aurora
{
namespace
{
namespace fs = std::filesystem;
CPlatform platform;
std::string filesPath;
std::string cachePath;
NativeResourceManager* resourceManager = nullptr;

std::string RawName(const std::string& path)
{
    auto name = fs::u8path(path).lexically_normal().generic_u8string();
    if (name == "assets" || name == ".")
        return {};
    if (name.compare(0, 7, "assets/") == 0)
        name.erase(0, 7);
    return name;
}

class HarmonyRawFile final : public File
{
public:
    HarmonyRawFile(RawFile* file, std::string name, bool binary)
        : File(binary), file_(file), name_(std::move(name)) {}
    ~HarmonyRawFile() override { OH_ResourceManager_CloseRawFile(file_); }

    size_t Size() const override
    {
        const auto size = OH_ResourceManager_GetRawFileSize(file_);
        return size > 0 ? static_cast<size_t>(size) : 0;
    }
    bool Read(void* data, int size) override
    {
        return size >= 0 && (size == 0 || OH_ResourceManager_ReadRawFile(file_, data, size) == size);
    }
    void Seek(size_t pos) override { OH_ResourceManager_SeekRawFile(file_, static_cast<long>(pos), SEEK_SET); }
    void Close() override { delete this; }
    const std::string& Pathname() const override { return name_; }

private:
    RawFile* file_;
    std::string name_;
};

class HarmonyFileSystem final : public FileSystem
{
public:
    void SetRootPath(const std::string& path, bool) override { root_ = fs::u8path(path); }
    bool AddPakFile(const std::string&) override { return false; }
    File* OpenFile(const std::string& name, bool binary) override
    {
        if (name.empty())
            return nullptr;
        const auto path = fs::u8path(name);
        const auto local = path.is_absolute() ? path : root_ / path;
        if (auto* file = OpenLocalFileRaw(local.u8string(), binary))
            return file;
        const auto raw = RawName(name);
        if (resourceManager && !path.is_absolute() && !raw.empty())
        {
            if (auto* file = OH_ResourceManager_OpenRawFile(resourceManager, raw.c_str()))
                return new HarmonyRawFile(file, name, binary);
        }
        return nullptr;
    }
    bool FileExist(const std::string& name) override { return static_cast<bool>(FilePtr(OpenFile(name, true))); }

private:
    fs::path root_;
};

HarmonyFileSystem fileSystem;
}

CPlatform* GPlatform = &platform;
CScreen* CPlatform::MainScreen = nullptr;
FileSystem* GFileSys = &fileSystem;

void InitPlatform()
{
    GLog->Info("InitPlatform: HarmonyOS (files=%s, cache=%s)", filesPath.c_str(), cachePath.c_str());
}

std::filesystem::path GetExecutableDirectory()
{
    std::error_code error;
    return fs::read_symlink("/proc/self/exe", error).parent_path();
}

String CPlatform::GetWorkingPath() const { return filesPath; }
String CPlatform::GetInternalDataPath() const { return filesPath; }
String CPlatform::GetCachePath() const { return cachePath; }
String CPlatform::GetShaderFilePath() const { return "fbxviewer.vulkan"; }

void CPlatform::SetAppPaths(const String& files, const String& cache)
{
    filesPath = files;
    cachePath = cache;
    GFileSys->SetRootPath(files, false);
}

bool CPlatform::IsFileExist(const String& name) const { return GFileSys->FileExist(name); }

Array<String> CPlatform::ListFile(const String& directory, const String& filter) const
{
    Array<String> files;
    const char* pattern = filter.empty() ? "*" : filter.c_str();
    const auto add = [&](const String& name) {
        if (fnmatch(pattern, name.c_str(), 0) == 0 &&
            std::find(files.begin(), files.end(), name) == files.end())
            files.push_back(name);
    };
    const auto path = fs::u8path(directory);
    const auto local = path.is_absolute() ? path : fs::u8path(filesPath) / path;
    std::error_code error;
    for (fs::directory_iterator it(local, error), end; !error && it != end; it.increment(error))
    {
        if (it->is_regular_file(error))
            add(it->path().filename().u8string());
    }
    if (resourceManager && !path.is_absolute())
    {
        const auto raw = RawName(directory);
        if (auto* dir = OH_ResourceManager_OpenRawDir(resourceManager, raw.c_str()))
        {
            const int count = OH_ResourceManager_GetRawFileCount(dir);
            for (int index = 0; index < count; ++index)
            {
                if (const auto* file = OH_ResourceManager_GetRawFileName(dir, index))
                    add(fs::u8path(file).filename().u8string());
            }
            OH_ResourceManager_CloseRawDir(dir);
        }
    }
    return files;
}

void SetHarmonyResources(NativeResourceManager* resources) { resourceManager = resources; }

bool CopyHarmonyAsset(const char* name, const fs::path& destination)
{
    try
    {
        const auto rawName = RawName(name);
        auto* raw = resourceManager ? OH_ResourceManager_OpenRawFile(resourceManager, rawName.c_str()) : nullptr;
        FilePtr file(raw ? new HarmonyRawFile(raw, name, true) : nullptr);
        if (!file || file->Size() == 0)
        {
            GLog->Error("Missing HAP sample: %s", name);
            return false;
        }
        fs::create_directories(destination.parent_path());
        FileReplacement replacement(destination);
        std::ofstream out(replacement.TemporaryPath(), std::ios::binary | std::ios::trunc);
        std::array<char, 64 * 1024> buffer;
        for (size_t remaining = file->Size(); remaining != 0;)
        {
            const auto count = static_cast<int>(std::min(remaining, buffer.size()));
            if (!file->Read(buffer.data(), count) || !out.write(buffer.data(), count))
                throw std::runtime_error("could not copy sample data");
            remaining -= count;
        }
        out.close();
        if (!out)
            throw std::runtime_error("could not close sample file");
        replacement.Commit();
        return true;
    }
    catch (const std::exception& error)
    {
        GLog->Error("Could not stage HAP sample %s: %s", name, error.what());
        return false;
    }
}

void LogBackendOpen() {}
void LogBackendClose() {}

void LogBackendWrite(LogSeverity level, const char* messageUtf8)
{
    const LogLevel priority = level == LogSeverity::Error ? LOG_ERROR :
        (level == LogSeverity::Warning ? LOG_WARN : LOG_INFO);
    if (messageUtf8)
        OH_LOG_Print(LOG_APP, priority, 0x0031, "GaEngine", "%{public}s", messageUtf8);
}
}
