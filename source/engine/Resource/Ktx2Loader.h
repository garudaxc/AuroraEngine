#pragma once

#include "Resource/Texture.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

struct Ktx2ImageData
{
    uint32 width = 0;
    uint32 height = 0;
    uint32 mipLevels = 0;
    Surface::Format format = Surface::FMT_NULL;
    std::vector<std::vector<uint8_t>> mips;
};

struct TextureMipPayload;
bool EncodeLinearKtx2(const TextureMipPayload& payload,std::vector<uint8_t>& bytes,std::string& error);
bool ParseKtx2Memory(const uint8_t* bytes, size_t byteCount, Ktx2ImageData& outImage, std::string& error);
bool LoadKtx2File(const std::filesystem::path& path, Ktx2ImageData& outImage, std::string& error);
std::unique_ptr<Texture> LoadKtx2Texture(const std::filesystem::path& path, std::string& error);

} // namespace Aurora
