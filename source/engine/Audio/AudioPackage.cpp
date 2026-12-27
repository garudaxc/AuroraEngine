#include "Audio/AudioDetail.h"
#include "zip/unzip.h"
#if defined(_WIN32)
#include "zip/iowin32.h"
#endif

namespace Aurora::Audio
{
namespace
{
struct Zip
{
    unzFile handle = nullptr;
    ~Zip()
    {
        if (handle)
            unzClose(handle);
    }
};
} // namespace

// Read the central directory once. Only the manifest is copied. Every stream
// opens an independent, bounded view of its STORE entry on the I/O thread.
Catalog OpenPackage(const fs::path& path)
{
    Zip zip;
#if defined(_WIN32)
    zlib_filefunc64_def api{};
    fill_win32_filefunc64W(&api);
    zip.handle = unzOpen2_64(path.c_str(), &api);
#else
    zip.handle = unzOpen64(path.c_str());
#endif
    auto file = zip.handle;
    Require(file != nullptr, "cannot open audio package");
    const uint64_t size = fs::file_size(path);
    PackageIndex entries;
    std::string manifest;
    int status = unzGoToFirstFile(file);
    while (status == UNZ_OK)
    {
        unz_file_info64 info{};
        std::array<char, 4096> name;
        Require(unzGetCurrentFileInfo64(file, &info, name.data(), uLong(name.size()), nullptr, 0, nullptr, 0) ==
                        UNZ_OK &&
                    info.size_filename < name.size(),
                "invalid archive entry");
        std::string key(name.data(), info.size_filename);
        if (key.compare(0, 6, "audio/") == 0 && key.back() != '/')
        {
            key.erase(0, 6);
            Require(key.find('\0') == std::string::npos && !(info.flag & 1) && info.compression_method == 0 &&
                        info.compressed_size == info.uncompressed_size && info.uncompressed_size > 0,
                    "audio package requires unencrypted STORE entries");
            Require(unzOpenCurrentFile(file) == UNZ_OK, "cannot open audio entry: " + key);
            const uint64_t start = unzGetCurrentFileZStreamPos64(file);
            const uint64_t bytes = info.uncompressed_size;
            Require(start > 0 && start <= size && bytes <= size - start, "audio entry outside archive");
            if (key == "catalog.json")
            {
                Require(manifest.empty() && bytes <= 4 * 1024 * 1024, "duplicate or oversized audio catalog");
                manifest.resize(size_t(bytes));
                Require(unzReadCurrentFile(file, manifest.data(), unsigned(bytes)) == int(bytes),
                        "short audio catalog");
            }
            else
            {
                Require(entries.size() < 4096 &&
                            entries.emplace(key, FileSpan{path, fs::u8path(key).extension().u8string(), start, bytes})
                                .second,
                        "duplicate or excessive packaged audio entries");
            }
            Require(unzCloseCurrentFile(file) == UNZ_OK, "invalid audio package entry: " + key);
        }
        status = unzGoToNextFile(file);
    }
    Require(status == UNZ_END_OF_LIST_OF_FILE && !manifest.empty(), "missing audio/catalog.json or broken archive");
    return Compile(Json::parse(manifest), {}, &entries);
}
} // namespace Aurora::Audio
