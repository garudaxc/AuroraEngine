#include "PakFile.h"

#include "zip/unzip.h"
#include "zip/zip.h"
#if defined(_WIN32)
#include "zip/iowin32.h"
#endif

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace Aurora
{
PakReader::PakReader(const std::filesystem::path& path)
{
#if defined(_WIN32)
    zlib_filefunc64_def files{};
    fill_win32_filefunc64W(&files);
    archive_ = unzOpen2_64(path.c_str(), &files);
#else
    archive_ = unzOpen64(path.c_str());
#endif
    if (!archive_)
        throw std::runtime_error("cannot open pack: " + path.u8string());
}

PakReader::~PakReader()
{
    unzClose(archive_);
}

std::vector<uint8_t> PakReader::Read(const std::string& name, size_t limit)
{
    unz_file_info64 info{};
    if (unzLocateFile(archive_, name.c_str(), 1) != UNZ_OK ||
        unzGetCurrentFileInfo64(archive_, &info, nullptr, 0, nullptr, 0, nullptr, 0) != UNZ_OK ||
        info.uncompressed_size > limit)
        throw std::runtime_error("invalid or missing pack entry '" + name + "'");

    std::vector<uint8_t> bytes(static_cast<size_t>(info.uncompressed_size));
    if (unzOpenCurrentFile(archive_) != UNZ_OK)
        throw std::runtime_error("cannot open pack entry '" + name + "'");
    size_t offset = 0;
    while (offset < bytes.size())
    {
        const size_t length = (std::min)(bytes.size() - offset, static_cast<size_t>((std::numeric_limits<int>::max)()));
        const int count = unzReadCurrentFile(archive_, bytes.data() + offset, static_cast<unsigned>(length));
        if (count <= 0)
            break;
        offset += count;
    }
    if (unzCloseCurrentFile(archive_) != UNZ_OK || offset != bytes.size())
        throw std::runtime_error("damaged pack entry '" + name + "'");
    return bytes;
}

PakWriter::PakWriter(const std::filesystem::path& path)
{
#if defined(_WIN32)
    zlib_filefunc64_def files{};
    fill_win32_filefunc64W(&files);
    archive_ = zipOpen2_64(path.c_str(), APPEND_STATUS_CREATE, nullptr, &files);
#else
    archive_ = zipOpen64(path.c_str(), APPEND_STATUS_CREATE);
#endif
    if (!archive_)
        throw std::runtime_error("cannot create pack: " + path.u8string());
}

PakWriter::~PakWriter()
{
    if (archive_)
        zipClose(archive_, nullptr);
}

void PakWriter::Write(const std::string& name, const void* data, size_t size)
{
    zip_fileinfo info{};
    // Stable entry timestamps keep regenerated packs reproducible.
    info.tmz_date.tm_year = 1980;
    info.tmz_date.tm_mday = 1;
    if (!archive_ || size > (std::numeric_limits<unsigned>::max)() ||
        zipOpenNewFileInZip(archive_, name.c_str(), &info, nullptr, 0, nullptr, 0, nullptr, 0, 0) != ZIP_OK)
        throw std::runtime_error("cannot create pack entry '" + name + "'");
    const int status = size ? zipWriteInFileInZip(archive_, data, static_cast<unsigned>(size)) : ZIP_OK;
    if (zipCloseFileInZip(archive_) != ZIP_OK || status != ZIP_OK)
        throw std::runtime_error("cannot write pack entry '" + name + "'");
}

void PakWriter::Finish()
{
    if (!archive_ || zipClose(std::exchange(archive_, nullptr), nullptr) != ZIP_OK)
        throw std::runtime_error("cannot finish pack");
}
}
