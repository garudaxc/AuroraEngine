#include "FbxTextureRouting.h"

#include "tinygltf/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace FbxViewer
{
namespace
{
using nlohmann::json;
using ChannelScript::Bindings;
using ChannelScript::Value;
using ChannelScript::ValueType;

constexpr std::size_t TextureBudget = 128u * 1024u * 1024u;
constexpr unsigned MaxTextureSide = 8192;

Value ReadValue(const json& value, const std::string& field)
{
    Value result;
    if (value.is_number())
        result.components[0] = value.get<float>();
    else if (value.is_array() && value.size() >= 2 && value.size() <= 4)
    {
        result.type = static_cast<ValueType>(value.size());
        for (std::size_t i = 0; i < value.size(); ++i)
            result.components[i] = value[i].get<float>();
    }
    else
        throw std::runtime_error(field + " requires a number or a vector with 2 to 4 components");
    if (!std::all_of(result.components.begin(), result.components.end(), [](float v) { return std::isfinite(v); }))
        throw std::runtime_error(field + " requires finite values");
    return result;
}

std::string MaterialPattern(std::string pattern, std::string_view material)
{
    constexpr std::string_view token = "{material}";
    constexpr std::string_view specials = R"(\.^$|()[]{}*+?)";
    std::string escaped;
    for (const auto ch : material)
    {
        if (specials.find(ch) != std::string_view::npos)
            escaped.push_back('\\');
        escaped.push_back(ch);
    }
    for (std::size_t pos = 0; (pos = pattern.find(token, pos)) != std::string::npos; pos += escaped.size())
        pattern.replace(pos, token.size(), escaped);
    return pattern;
}

ValueType OutputType(std::size_t slot)
{
    return slot == RouteBase || slot == RouteNormal || slot == RouteEmissive ? ValueType::Vec3 : ValueType::Scalar;
}

std::vector<Value> DefaultParameters(const TextureRoutePreset& preset)
{
    std::vector<Value> values;
    values.reserve(preset.parameters.size());
    for (const auto& parameter : preset.parameters)
        values.push_back(parameter.initial);
    return values;
}

void AddKey(std::string& key, std::string_view value)
{
    key += std::to_string(value.size());
    key += ':';
    key.append(value.data(), value.size());
}

void AddKey(std::string& key, const Value& value)
{
    AddKey(key, std::string_view(reinterpret_cast<const char*>(value.components.data()),
        static_cast<std::size_t>(value.type) * sizeof(float)));
}

Value Scalar(float value) { return {ValueType::Scalar, {value}}; }

Value DefaultOutput(const TextureRouteDraw& draw, std::size_t slot)
{
    switch (slot)
    {
    case RouteBase:
    {
        const auto rgb = draw.baseColor.value_or(std::array<float, 3>{0.32f, 0.32f, 0.32f});
        return {ValueType::Vec3, {rgb[0], rgb[1], rgb[2]}};
    }
    case RouteNormal: return {ValueType::Vec3, {0.0f, 0.0f, 1.0f}};
    case RouteMetallic: return Scalar(draw.metallic.value_or(0.0f));
    case RouteRoughness: return Scalar(draw.roughness.value_or(0.5f));
    case RouteOpacity:
    case RouteAo: return Scalar(1.0f);
    default: return {ValueType::Vec3, {}};
    }
}

Value Texel(const TextureImage& image, unsigned x, unsigned y, bool srgb)
{
    static const auto linear = [] {
        std::array<float, 256> lut{};
        for (std::size_t i = 0; i < lut.size(); ++i)
        {
            const float value = static_cast<float>(i) / 255.0f;
            lut[i] = value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
        }
        return lut;
    }();
    const auto* rgba = &image.rgba[(static_cast<std::size_t>(y) * image.width + x) * 4];
    Value result{ValueType::Vec4, {}};
    for (std::size_t i = 0; i < 4; ++i)
        result.components[i] = srgb && i < 3 ? linear[rgba[i]] : rgba[i] / 255.0f;
    return result;
}

Value Sample(const TextureImage& image, unsigned x, unsigned y, unsigned width, unsigned height, bool srgb)
{
    if (width == static_cast<unsigned>(image.width) && height == static_cast<unsigned>(image.height))
        return Texel(image, x, y, srgb);
    const auto cx = (static_cast<double>(x) + 0.5) * image.width / width - 0.5;
    const auto cy = (static_cast<double>(y) + 0.5) * image.height / height - 0.5;
    const auto ix = static_cast<int>(std::floor(cx)), iy = static_cast<int>(std::floor(cy));
    const auto wrap = [](int index, int size) { return static_cast<unsigned>((index + size) % size); };
    const auto x0 = wrap(ix, image.width), x1 = wrap(ix + 1, image.width);
    const auto y0 = wrap(iy, image.height), y1 = wrap(iy + 1, image.height);
    const auto a = Texel(image, x0, y0, srgb), b = Texel(image, x1, y0, srgb);
    const auto c = Texel(image, x0, y1, srgb), d = Texel(image, x1, y1, srgb);
    const auto tx = static_cast<float>(cx - ix), ty = static_cast<float>(cy - iy);
    Value result{ValueType::Vec4, {}};
    for (std::size_t i = 0; i < 4; ++i)
    {
        const auto top = a.components[i] + (b.components[i] - a.components[i]) * tx;
        const auto bottom = c.components[i] + (d.components[i] - c.components[i]) * tx;
        result.components[i] = top + (bottom - top) * ty;
    }
    return result;
}

Value LegacyOutput(const TextureRouteDraw& draw, std::size_t slot, const Value& sample)
{
    const auto& c = sample.components;
    switch (slot)
    {
    case RouteBase:
    {
        auto value = DefaultOutput(draw, slot);
        for (std::size_t i = 0; i < 3; ++i)
            value.components[i] *= c[i];
        return value;
    }
    case RouteNormal:
        return {ValueType::Vec3, {std::max((c[0] * 255.0f - 128.0f) / 127.0f, -1.0f),
            std::max((c[1] * 255.0f - 128.0f) / 127.0f, -1.0f), c[2] * 2.0f - 1.0f}};
    case RouteMetallic: return Scalar(draw.metallic.value_or(1.0f) * c[draw.metallicChannel]);
    default:
        return Scalar(draw.roughness.value_or(1.0f) * (draw.invertRoughness ? 1.0f - c[draw.roughnessChannel] : c[draw.roughnessChannel]));
    }
}

std::uint16_t FloatToHalf(float value)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::uint32_t absBits = bits & 0x7fffffffu;
    if (absBits >= 0x47800000u)
    {
        if (absBits > 0x7f800000u)
            return static_cast<std::uint16_t>(sign | 0x7e00u | ((absBits >> 13) & 0x01ffu));
        return static_cast<std::uint16_t>(sign | 0x7c00u);
    }
    if (absBits < 0x38800000u)
    {
        if (absBits < 0x33000000u)
            return static_cast<std::uint16_t>(sign);
        const std::uint32_t exp = (absBits >> 23) & 0xffu;
        const std::uint32_t mant = 0x00800000u | (absBits & 0x007fffffu);
        const std::uint32_t shift = 113u - exp;
        const std::uint32_t halfMant = mant >> shift;
        const std::uint32_t roundBit = (mant >> (shift - 1u)) & 1u;
        const std::uint32_t sticky = (mant & ((1u << (shift - 1u)) - 1u)) != 0u ? 1u : 0u;
        return static_cast<std::uint16_t>(sign | (halfMant + (roundBit & (sticky | (halfMant & 1u)))));
    }
    const std::uint32_t rounded = absBits + 0x00000fffu + ((absBits >> 13) & 1u);
    return static_cast<std::uint16_t>(sign | ((rounded - 0x38000000u) >> 13));
}

void WritePixel(RoutedPixels& output, std::size_t pixel, const Value& value)
{
    auto* destination = output.pixels.data() + pixel * output.channels;
    const unsigned width = output.channels == 1 ? 1u : 3u;
    for (unsigned i = 0; i < width; ++i)
    {
        const float v = width == 1 ? std::clamp(value.components[i], 0.0f, 1.0f)
            : std::clamp(value.components[i], -65504.0f, 65504.0f);
        destination[i] = FloatToHalf(v);
    }
    if (width == 3)
        destination[3] = FloatToHalf(1.0f);
}

std::vector<std::filesystem::path> TextureCandidates(const std::filesystem::path& path)
{
    std::vector<std::filesystem::path> result;
    const auto root = std::filesystem::absolute(path).parent_path();
    for (const auto& directory : {root, root / "textures", root / "materials"})
    {
        std::error_code error;
        for (std::filesystem::directory_iterator item(directory, error), end; !error && item != end; item.increment(error))
        {
            std::error_code status;
            if (item->is_regular_file(status))
                result.push_back(item->path());
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace

std::shared_ptr<const TextureRoutePreset> LoadTextureRoutePreset(const std::filesystem::path& path, std::string& error)
{
    try
    {
        if (std::filesystem::file_size(path) > 1024u * 1024u)
            throw std::runtime_error("preset exceeds 1 MiB");
        std::ifstream file(path, std::ios::binary);
        if (!file)
            throw std::runtime_error("could not read the preset file");
        const auto data = json::parse(file);
        if (data.at("version") != 1)
            throw std::runtime_error("expected texture preset version 1");
        auto preset = std::make_shared<TextureRoutePreset>();
        preset->name = data.at("name").get<std::string>();
        if (preset->name.empty())
            throw std::runtime_error("preset name must not be empty");
        const auto aliases = data.value("materialAliases", json::object());
        if (!aliases.is_object())
            throw std::runtime_error("materialAliases must be an object");
        for (const auto& [material, entry] : aliases.items())
        {
            auto alias = entry.get<std::string>();
            if (material.empty() || alias.empty())
                throw std::runtime_error("materialAliases requires nonempty material names and aliases");
            preset->materialAliases.emplace(material, std::move(alias));
        }
        Bindings bindings;
        for (std::size_t slot = 0; slot < PbrInputCount; ++slot)
            bindings.outputs.push_back({PbrInputNames[slot], OutputType(slot)});
        const auto inputs = data.value("inputs", json::object());
        if (!inputs.is_object())
            throw std::runtime_error("inputs must be an object");
        for (const auto& [name, definition] : inputs.items())
        {
            TextureRouteInput input;
            input.name = name;
            if (definition.contains("default"))
            {
                input.fallback = ReadValue(definition.at("default"), name + ".default");
                if (input.fallback->type != ValueType::Vec4)
                    throw std::runtime_error(name + ".default must contain four channels");
            }
            if (definition.contains("fbx") == definition.contains("fileRegex"))
                throw std::runtime_error(name + " requires one fbx or fileRegex source");
            if (definition.contains("fbx"))
            {
                const auto field = definition.at("fbx").get<std::string>();
                const auto found = std::find(PbrInputNames.begin(), PbrInputNames.begin() + 4, field);
                if (found == PbrInputNames.begin() + 4)
                    throw std::runtime_error("unknown FBX source '" + field + "'");
                input.imported = static_cast<std::size_t>(found - PbrInputNames.begin());
            }
            else
            {
                input.fileRegex = definition.at("fileRegex").get<std::string>();
                if (input.fileRegex.empty())
                    throw std::runtime_error(name + ".fileRegex must not be empty");
                const std::regex test(MaterialPattern(input.fileRegex, "Material"), std::regex::icase);
                if (input.fileRegex.find("{material}") == std::string::npos)
                    input.matcher = test;
            }
            const auto sample = definition.value("sample", std::string(input.imported == RouteBase ? "srgb" : "linear"));
            if (sample != "linear" && sample != "srgb")
                throw std::runtime_error(name + ".sample must be linear or srgb");
            input.srgb = sample == "srgb";
            bindings.textures.push_back(name);
            preset->inputs.push_back(std::move(input));
        }
        const auto parameters = data.value("parameters", json::object());
        if (!parameters.is_object())
            throw std::runtime_error("parameters must be an object");
        for (const auto& [name, definition] : parameters.items())
        {
            TextureRouteParameter parameter;
            parameter.name = name;
            parameter.initial = ReadValue(definition.at("default"), name + ".default");
            parameter.min = definition.value("min", 0.0f);
            parameter.max = definition.value("max", 1.0f);
            if (!std::isfinite(parameter.min) || !std::isfinite(parameter.max) || parameter.max < parameter.min ||
                !std::all_of(parameter.initial.components.begin(),
                    parameter.initial.components.begin() + static_cast<std::size_t>(parameter.initial.type),
                    [&](float v) { return v >= parameter.min && v <= parameter.max; }))
                throw std::runtime_error(name + " has an invalid range or default");
            bindings.parameters.push_back({name, parameter.initial.type});
            preset->parameters.push_back(std::move(parameter));
        }
        const auto& script = data.at("script");
        if (script.is_array())
        {
            for (const auto& line : script)
                preset->script += line.get<std::string>() + '\n';
        }
        else
            preset->script = script.get<std::string>();
        ChannelScript::Diagnostic diagnostic;
        auto program = ChannelScript::Program::Compile(preset->script, bindings, diagnostic);
        if (!program)
            throw std::runtime_error("script " + std::to_string(diagnostic.line) + ':' + std::to_string(diagnostic.column) +
                (diagnostic.output.empty() ? " " : " (" + diagnostic.output + ") ") + diagnostic.message);
        preset->program = std::move(*program);

        const auto surface = data.value("surface", json::object());
        const auto mode = surface.value("mode", std::string("opaque"));
        if (mode != "opaque" && mode != "mask")
            throw std::runtime_error("surface.mode must be opaque or mask");
        preset->masked = mode == "mask";
        if (surface.contains("cutoff"))
        {
            const auto& cutoff = surface.at("cutoff");
            if (cutoff.is_string())
            {
                const auto name = cutoff.get<std::string>();
                const auto found = std::find_if(preset->parameters.begin(), preset->parameters.end(),
                    [&](const auto& item) { return item.name == name; });
                if (found == preset->parameters.end() || found->initial.type != ValueType::Scalar)
                    throw std::runtime_error("surface.cutoff requires a scalar parameter");
                preset->cutoffParameter = static_cast<std::size_t>(found - preset->parameters.begin());
            }
            else
            {
                preset->cutoff = cutoff.get<float>();
                if (!std::isfinite(preset->cutoff) || preset->cutoff < 0.0f || preset->cutoff > 1.0f)
                    throw std::runtime_error("surface.cutoff must be between 0 and 1");
            }
        }
        if (data.contains("resolution"))
        {
            const auto& dims = data.at("resolution");
            if (!dims.is_array() || dims.size() != 2 || !dims[0].is_number_integer() || !dims[1].is_number_integer())
                throw std::runtime_error("resolution must be [width, height]");
            const auto width = dims[0].get<std::int64_t>(), height = dims[1].get<std::int64_t>();
            if (width <= 0 || height <= 0 || width > MaxTextureSide || height > MaxTextureSide)
                throw std::runtime_error("resolution is outside the supported range");
            preset->resolution = std::array<unsigned, 2>{static_cast<unsigned>(width), static_cast<unsigned>(height)};
        }
        error.clear();
        return preset;
    }
    catch (const std::exception& exception)
    {
        error = path.filename().u8string() + ": " + exception.what();
        return {};
    }
}

std::shared_ptr<const RoutedPixels> TextureRouteCache::Find(const std::string& key)
{
    const std::lock_guard lock(mutex_);
    const auto found = images_.find(key);
    if (found == images_.end())
        return {};
    found->second.lastUse = ++age_;
    return found->second.image;
}

void TextureRouteCache::Store(std::string key, std::shared_ptr<const RoutedPixels> image)
{
    const auto bytes = image->pixels.size() * sizeof(std::uint16_t);
    if (bytes > TextureBudget)
        return;
    const std::lock_guard lock(mutex_);
    const auto inserted = images_.try_emplace(std::move(key), Entry{std::move(image), ++age_});
    if (!inserted.second)
        return;
    imageBytes_ += bytes;
    while (imageBytes_ > TextureBudget)
    {
        const auto victim = std::min_element(images_.begin(), images_.end(),
            [](const auto& a, const auto& b) { return a.second.lastUse < b.second.lastUse; });
        imageBytes_ -= victim->second.image->pixels.size() * sizeof(std::uint16_t);
        images_.erase(victim);
    }
}

TextureRouteSource TextureRouteCache::ReadSource(const std::filesystem::path& path)
{
    std::error_code error;
    const auto modified = std::filesystem::last_write_time(path, error);
    if (error)
        return {};
    const auto size = std::filesystem::file_size(path, error);
    if (error)
        return {};
    {
        const std::lock_guard lock(mutex_);
        const auto existing = sources_.find(path);
        if (existing != sources_.end() && existing->second.modified == modified && existing->second.size == size)
        {
            existing->second.lastUse = ++age_;
            return {existing->second.image, existing->second.key, path};
        }
    }
    auto image = std::make_shared<TextureImage>();
    if (std::string_view(DecodeImage(path, *image)) != "ready")
        return {};
    std::uint64_t content = 14695981039346656037ull;
    for (const auto byte : image->rgba)
        content = (content ^ byte) * 1099511628211ull;
    const auto key = "file:" + path.u8string() + ':' + std::to_string(content) + ':' +
        std::to_string(image->width) + 'x' + std::to_string(image->height);
    if (image->rgba.size() <= TextureBudget)
    {
        const std::lock_guard lock(mutex_);
        if (const auto found = sources_.find(path); found != sources_.end())
            sourceBytes_ -= found->second.image->rgba.size();
        sources_[path] = {modified, size, image, key, ++age_};
        sourceBytes_ += image->rgba.size();
        while (sourceBytes_ > TextureBudget)
        {
            const auto victim = std::min_element(sources_.begin(), sources_.end(),
                [](const auto& a, const auto& b) { return a.second.lastUse < b.second.lastUse; });
            sourceBytes_ -= victim->second.image->rgba.size();
            sources_.erase(victim);
        }
    }
    return {std::move(image), key, path};
}

TextureRouteResult TextureRouteCache::Generate(const TextureRouteRequest& request) noexcept
{
    try
    {
        TextureRouteResult result;
        result.draws.reserve(request.draws.size());
        const auto* preset = request.preset.get();
        const auto candidates = preset ? TextureCandidates(request.modelPath) : std::vector<std::filesystem::path>{};
        const auto defaults = preset ? DefaultParameters(*preset) : std::vector<Value>{};
        std::array<std::optional<std::size_t>, PbrInputCount> scripts;
        std::map<std::pair<std::size_t, std::string>, std::optional<std::filesystem::path>> matches;
        std::map<std::filesystem::path, TextureRouteSource> decoded;
        const auto read = [&](const std::filesystem::path& path) -> const TextureRouteSource& {
            auto [image, load] = decoded.try_emplace(path);
            if (load)
                image->second = ReadSource(path);
            return image->second;
        };
        const auto importedFrom = [&](TextureRouteSource source) {
            if (!source.image && !source.path.empty())
            {
                const auto& loaded = read(source.path);
                source.image = loaded.image;
                source.key = loaded.key;
            }
            return source;
        };
        if (preset)
        {
            const auto& outputs = preset->program.Outputs();
            for (std::size_t i = 0; i < outputs.size(); ++i)
            {
                const auto name = std::find(PbrInputNames.begin(), PbrInputNames.end(), outputs[i].variable.name);
                scripts[static_cast<std::size_t>(name - PbrInputNames.begin())] = i;
            }
        }
        for (const auto& draw : request.draws)
        {
            auto& routed = result.draws.emplace_back();
            const std::vector<Value>* parameters = &defaults;
            if (draw.slot)
            {
                const auto values = request.overrides.find(*draw.slot);
                if (values != request.overrides.end())
                    parameters = &values->second;
            }
            if (preset && preset->masked)
                routed.cutoff = preset->cutoffParameter ?
                    std::clamp(parameters->at(*preset->cutoffParameter).components[0], 0.0f, 1.0f) : preset->cutoff;

            const auto note = [&](std::string message) {
                if (!routed.diagnostic.empty())
                    routed.diagnostic += '\n';
                routed.diagnostic += std::move(message);
            };
            if (!draw.hasUv0 && preset && std::any_of(preset->program.Outputs().begin(), preset->program.Outputs().end(),
                    [](const auto& output) { return !output.textures.empty(); }))
                note("Model UV0 unavailable; using defaults for texture-dependent outputs.");
            std::vector<TextureRouteSource> sources(preset ? preset->inputs.size() : 0);
            std::vector<Value> samples(sources.size());
            std::vector<bool> resolved(sources.size());
            std::vector<Value> stack;
            const std::string* materialName = &draw.material;
            if (preset)
            {
                const auto alias = preset->materialAliases.find(draw.material);
                if (alias != preset->materialAliases.end())
                    materialName = &alias->second;
            }
            const auto resolve = [&](std::size_t index) -> const TextureRouteSource& {
                auto& source = sources[index];
                if (resolved[index])
                    return source;
                resolved[index] = true;
                const auto& input = preset->inputs[index];
                if (input.imported)
                    source = importedFrom(draw.imported[*input.imported]);
                else
                {
                    auto [match, fresh] = matches.try_emplace({index, input.matcher ? std::string{} : *materialName});
                    if (fresh)
                    {
                        const auto matcher = input.matcher ? *input.matcher :
                            std::regex(MaterialPattern(input.fileRegex, *materialName), std::regex::icase);
                        for (const auto& file : candidates)
                        {
                            if (!std::regex_match(file.filename().u8string(), matcher))
                                continue;
                            if (match->second)
                            {
                                match->second = std::filesystem::path{};
                                break;
                            }
                            match->second = file;
                        }
                    }
                    if (match->second && !match->second->empty())
                        source = read(*match->second);
                    else if (match->second)
                        note(input.name + ": multiple files match " + input.fileRegex);
                }
                if (!source.image)
                {
                    note(input.name + ": source unavailable");
                    if (input.fallback)
                        samples[index] = *input.fallback;
                }
                else
                {
                    if (!routed.sources.empty())
                        routed.sources += '\n';
                    routed.sources += input.name + ": " + source.path.u8string();
                }
                return source;
            };

            for (std::size_t slot = 0; slot < PbrInputCount; ++slot)
            {
                const auto fallback = DefaultOutput(draw, slot);
                const auto constant = [&]() {
                    std::string key = "constant";
                    AddKey(key, fallback);
                    auto image = Find(key);
                    if (!image)
                    {
                        auto next = std::make_shared<RoutedPixels>();
                        next->width = next->height = 1;
                        next->channels = OutputType(slot) == ValueType::Scalar ? 1u : 4u;
                        next->pixels.resize(next->channels);
                        WritePixel(*next, 0, fallback);
                        Store(std::move(key), next);
                        image = std::move(next);
                    }
                    routed.images[slot] = std::move(image);
                };
                unsigned width = 1, height = 1;
                std::string key;
                TextureRouteSource imported;
                if (scripts[slot])
                {
                    const auto& output = preset->program.Outputs()[*scripts[slot]];
                    if (!draw.hasUv0 && !output.textures.empty())
                    {
                        constant();
                        continue;
                    }
                    key = "script";
                    AddKey(key, PbrInputNames[slot]);
                    AddKey(key, preset->script);
                    bool invalid = false;
                    bool hasImage = false;
                    for (const auto index : output.textures)
                    {
                        const auto& source = resolve(index);
                        const auto& input = preset->inputs[index];
                        if (!source.image)
                        {
                            if (!input.fallback)
                            {
                                invalid = true;
                                continue;
                            }
                            AddKey(key, "default");
                            AddKey(key, *input.fallback);
                            continue;
                        }
                        hasImage = true;
                        width = std::max(width, static_cast<unsigned>(source.image->width));
                        height = std::max(height, static_cast<unsigned>(source.image->height));
                        AddKey(key, input.srgb ? "srgb" : "linear");
                        AddKey(key, source.key);
                    }
                    if (invalid)
                    {
                        constant();
                        continue;
                    }
                    if (hasImage && preset->resolution)
                    {
                        width = (*preset->resolution)[0];
                        height = (*preset->resolution)[1];
                    }
                    for (auto parameter : output.parameters)
                        AddKey(key, parameters->at(parameter));
                }
                else
                {
                    if (draw.hasUv0 && slot < draw.imported.size())
                        imported = importedFrom(draw.imported[slot]);
                    if (!imported.image)
                    {
                        constant();
                        continue;
                    }
                    const auto& source = imported;
                    width = static_cast<unsigned>(source.image->width);
                    height = static_cast<unsigned>(source.image->height);
                    key = "imported";
                    AddKey(key, PbrInputNames[slot]);
                    AddKey(key, source.key);
                    if (slot == RouteBase)
                        AddKey(key, fallback);
                    if (slot == RouteMetallic)
                    {
                        AddKey(key, Scalar(draw.metallic.value_or(1.0f)));
                        AddKey(key, std::to_string(draw.metallicChannel));
                    }
                    if (slot == RouteRoughness)
                    {
                        AddKey(key, Scalar(draw.roughness.value_or(1.0f)));
                        AddKey(key, std::to_string(draw.roughnessChannel) + (draw.invertRoughness ? "i" : ""));
                    }
                }
                const unsigned channels = OutputType(slot) == ValueType::Scalar ? 1u : 4u;
                if (width > MaxTextureSide || height > MaxTextureSide ||
                    std::size_t(width) * height * channels * sizeof(std::uint16_t) > 4 * TextureBudget)
                {
                    note(std::string(PbrInputNames[slot]) + ": output texture exceeds the size limit");
                    constant();
                    continue;
                }
                AddKey(key, std::to_string(width) + 'x' + std::to_string(height));
                auto& image = routed.images[slot];
                image = Find(key);
                if (image)
                    continue;
                auto next = std::make_shared<RoutedPixels>();
                next->width = width;
                next->height = height;
                next->channels = channels;
                next->pixels.resize(std::size_t(width) * height * channels);
                if (scripts[slot])
                {
                    const auto& output = preset->program.Outputs()[*scripts[slot]];
                    bool evaluationFailed = false;
                    for (unsigned y = 0; y < height; ++y)
                    {
                        for (unsigned x = 0; x < width; ++x)
                        {
                            for (const auto index : output.textures)
                            {
                                if (sources[index].image)
                                    samples[index] = Sample(*sources[index].image, x, y, width, height, preset->inputs[index].srgb);
                            }
                            Value value;
                            if (!preset->program.Evaluate(*scripts[slot], samples, *parameters, stack, value))
                            {
                                value = fallback;
                                evaluationFailed = true;
                            }
                            WritePixel(*next, std::size_t(y) * width + x, value);
                        }
                    }
                    if (evaluationFailed)
                        note(std::string(PbrInputNames[slot]) + ": non-finite script output used the default value");
                    else
                        Store(std::move(key), next);
                }
                else
                {
                    const auto& source = *imported.image;
                    for (unsigned y = 0; y < height; ++y)
                        for (unsigned x = 0; x < width; ++x)
                            WritePixel(*next, std::size_t(y) * width + x, LegacyOutput(draw, slot, Texel(source, x, y, slot == RouteBase)));
                    Store(std::move(key), next);
                }
                image = std::move(next);
            }
        }
        return result;
    }
    catch (const std::exception& exception)
    {
        return {{}, exception.what()};
    }
}

} // namespace FbxViewer
