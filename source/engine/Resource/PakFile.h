#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Aurora
{
class PakReader
{
public:
    explicit PakReader(const std::filesystem::path& path);
    ~PakReader();
    PakReader(const PakReader&) = delete;
    PakReader& operator=(const PakReader&) = delete;

    std::vector<uint8_t> Read(const std::string& name, size_t limit);

private:
    void* archive_ = nullptr;
};

class PakWriter
{
public:
    explicit PakWriter(const std::filesystem::path& path);
    ~PakWriter();
    PakWriter(const PakWriter&) = delete;
    PakWriter& operator=(const PakWriter&) = delete;

    void Write(const std::string& name, const void* data, size_t size);
    void Finish();

private:
    void* archive_ = nullptr;
};
}
