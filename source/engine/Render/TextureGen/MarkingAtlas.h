#pragma once
#include "tinygltf/json.hpp"
#include <map>
#include <memory>

namespace Aurora::TextureGen
{
// Cells remain independent down to the last 4x4 cell. The outer two
// texels of each full-size cell are always clear.
struct MarkingPage
{
    static constexpr uint32_t Cell = 64, MaxColumns = 16, Capacity = MaxColumns * MaxColumns;
    uint32_t size = 0;
    std::string key;
    std::vector<std::vector<uint8_t>> mips;
    uint64_t Bytes() const;
};
struct MarkingAtlas
{
    std::map<std::string,uint32_t> glyphs;
    std::vector<std::shared_ptr<const MarkingPage>> pages;
    static MarkingAtlas Build(const std::map<std::string,nlohmann::json>& icons);
    static void ValidateText(const std::string& text);
    static std::string Icon(const nlohmann::json& spec);
};
} // namespace Aurora::TextureGen
