#include "Resource/AssetValidation.h"
#include "Resource/FileSystem.h"
#include "Render/TextureGen/TextureGraph.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <fstream>
#include <sstream>
#include <utility>

namespace Aurora
{
namespace
{

using nlohmann::json;

bool IsNumberArray3(const json& node)
{
    return node.is_array() && node.size() == 3 &&
        node[0].is_number() && node[1].is_number() && node[2].is_number() &&
        std::isfinite(node[0].get<double>()) &&
        std::isfinite(node[1].get<double>()) &&
        std::isfinite(node[2].get<double>());
}

bool IsOneOf(std::string_view value, std::initializer_list<std::string_view> allowed)
{
    for (std::string_view item : allowed)
    {
        if (value == item)
            return true;
    }
    return false;
}

std::vector<std::string> SplitPath(std::string_view path)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start < path.size())
    {
        while (start < path.size() && (path[start] == '.' || path[start] == '/'))
            ++start;
        if (start >= path.size())
            break;
        std::size_t end = start;
        while (end < path.size() && path[end] != '.' && path[end] != '/')
            ++end;
        parts.emplace_back(path.substr(start, end - start));
        start = end;
    }
    return parts;
}

bool ReadTextFile(const std::filesystem::path& path, std::string& outText, std::string& error)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        error = "Could not open file for reading: " + path.u8string();
        return false;
    }
    std::ostringstream ss;
    ss << file.rdbuf();
    outText = ss.str();
    return true;
}

bool ReplaceTextFile(const std::filesystem::path& path, const std::string& text, std::string& error)
try
{
    FileReplacement replacement(path);
    std::ofstream file(replacement.TemporaryPath(), std::ios::binary);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.close();
    if (!file)
    {
        error = "Failed writing temporary file for: " + path.u8string();
        return false;
    }
    replacement.Commit();
    return true;
}
catch (const std::exception& ex)
{
    error = "Failed replacing asset " + path.u8string() + ": " + ex.what();
    return false;
}

bool ApplyPatchOp(json& root, const AssetPatchOp& op, json& outDiff, std::string& error)
{
    const auto parts = SplitPath(op.path);
    if (parts.empty())
    {
        error = "Patch op path must be nonempty.";
        return false;
    }
    if (op.op != "set" && op.op != "remove")
    {
        error = "Unsupported patch op: " + op.op + " (expected set or remove).";
        return false;
    }

    json* cursor = &root;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i)
    {
        if (!cursor->is_object())
        {
            error = "Cannot traverse non-object at path segment: " + parts[i];
            return false;
        }
        if (op.op == "set" && !cursor->contains(parts[i]))
            (*cursor)[parts[i]] = json::object();
        else if (!cursor->contains(parts[i]))
        {
            error = "Path segment not found: " + parts[i];
            return false;
        }
        cursor = &((*cursor)[parts[i]]);
    }

    if (!cursor->is_object())
    {
        error = "Target parent is not a JSON object for path: " + op.path;
        return false;
    }

    const std::string& leaf = parts.back();
    const bool existed = cursor->contains(leaf);
    const json before = existed ? (*cursor)[leaf] : json(nullptr);

    if (op.op == "set")
    {
        (*cursor)[leaf] = op.value;
        outDiff = json{{"op", "set"}, {"path", op.path}, {"before", before}, {"after", op.value}};
    }
    else
    {
        if (!existed)
        {
            error = "Cannot remove missing path: " + op.path;
            return false;
        }
        cursor->erase(leaf);
        outDiff = json{{"op", "remove"}, {"path", op.path}, {"before", before}, {"after", nullptr}};
    }
    return true;
}

AssetValidationReport ValidateByKind(std::string_view kind, const json& doc, const std::filesystem::path& baseDir)
{
    if (kind == "scene_preset")
        return ValidateScenePresetJson(doc, baseDir);
    if (kind == "texture_graph")
        return ValidateTextureGraphJson(doc.dump(), false);
    AssetValidationReport report;
    report.valid = true;
    return report;
}

} // namespace

json AssetValidationReport::ToJson() const
{
    return json{
        {"valid", valid},
        {"errors", errors},
        {"warnings", warnings},
    };
}

AssetValidationReport ValidateScenePresetJson(const json& doc, const std::filesystem::path& baseDir)
{
    AssetValidationReport report;
    auto addError = [&report](std::string msg) {
        report.valid = false;
        report.errors.push_back(std::move(msg));
    };

    if (!doc.is_object())
    {
        addError("Scene preset root must be a JSON object.");
        return report;
    }

    if (!doc.contains("schema_version") || !doc["schema_version"].is_number_integer() ||
        doc["schema_version"].get<int>() != 1)
    {
        addError("schema_version must be integer 1.");
    }

    if (const auto it = doc.find("name"); it != doc.end())
    {
        if (!it->is_string() || it->get_ref<const std::string&>().empty())
            addError("name must be a nonempty string.");
    }

    if (const auto it = doc.find("model_path"); it != doc.end())
    {
        if (!it->is_string() || it->get_ref<const std::string&>().empty())
        {
            addError("model_path must be a nonempty string.");
        }
        else if (!baseDir.empty())
        {
            std::error_code ec;
            const std::filesystem::path resolved = std::filesystem::path(std::filesystem::u8path(it->get<std::string>()));
            const std::filesystem::path full = resolved.is_absolute() ? resolved : (baseDir / resolved);
            if (!std::filesystem::exists(full, ec))
                report.warnings.push_back("model_path does not exist: " + full.u8string());
        }
    }

    if (const auto camIt = doc.find("camera"); camIt != doc.end())
    {
        if (!camIt->is_object())
        {
            addError("camera must be an object.");
        }
        else
        {
            if (const auto a = camIt->find("axis"); a != camIt->end())
            {
                if (!a->is_string() || !IsOneOf(a->get_ref<const std::string&>(), {"front", "back", "top", "bottom", "left", "right"}))
                    addError("camera.axis must be front, back, top, bottom, left, or right.");
            }
            if (const auto f = camIt->find("fov_deg"); f != camIt->end())
            {
                if (!f->is_number() || f->get<double>() < 10.0 || f->get<double>() > 140.0)
                    addError("camera.fov_deg must be in [10, 140].");
            }
            if (const auto p = camIt->find("position"); p != camIt->end() && !IsNumberArray3(*p))
                addError("camera.position must be a finite [x, y, z] array.");
            if (const auto t = camIt->find("target"); t != camIt->end() && !IsNumberArray3(*t))
                addError("camera.target must be a finite [x, y, z] array.");
        }
    }

    if (const auto lightIt = doc.find("lighting"); lightIt != doc.end())
    {
        if (!lightIt->is_object())
        {
            addError("lighting must be an object.");
        }
        else
        {
            if (const auto d = lightIt->find("direction"); d != lightIt->end())
            {
                if (!IsNumberArray3(*d))
                {
                    addError("lighting.direction must be a finite [x, y, z] array.");
                }
                else
                {
                    const double lenSq = (*d)[0].get<double>() * (*d)[0].get<double>() +
                        (*d)[1].get<double>() * (*d)[1].get<double>() +
                        (*d)[2].get<double>() * (*d)[2].get<double>();
                    if (lenSq < 1e-10)
                        addError("lighting.direction must not be zero.");
                }
            }
            if (const auto c = lightIt->find("color"); c != lightIt->end())
            {
                if (!IsNumberArray3(*c) || (*c)[0].get<double>() < 0.0 || (*c)[1].get<double>() < 0.0 || (*c)[2].get<double>() < 0.0)
                    addError("lighting.color must be a nonnegative [r, g, b] array.");
            }
            if (const auto i = lightIt->find("intensity"); i != lightIt->end())
            {
                if (!i->is_number() || !std::isfinite(i->get<double>()) || i->get<double>() < 0.0)
                    addError("lighting.intensity must be a nonnegative finite number.");
            }
            if (const auto s = lightIt->find("shadows"); s != lightIt->end() && !s->is_boolean())
                addError("lighting.shadows must be a boolean.");
        }
    }

    if (const auto envIt = doc.find("environment"); envIt != doc.end())
    {
        if (!envIt->is_object())
        {
            addError("environment must be an object.");
        }
        else
        {
            if (const auto e = envIt->find("exposure_ev"); e != envIt->end())
            {
                if (!e->is_number() || !std::isfinite(e->get<double>()) || e->get<double>() < -8.0 || e->get<double>() > 8.0)
                    addError("environment.exposure_ev must be in [-8, 8].");
            }
            for (const char* key : {"show_sky", "bloom", "fxaa"})
            {
                if (const auto b = envIt->find(key); b != envIt->end() && !b->is_boolean())
                    addError(std::string("environment.") + key + " must be a boolean.");
            }
        }
    }

    if (const auto dispIt = doc.find("display"); dispIt != doc.end())
    {
        if (!dispIt->is_object())
        {
            addError("display must be an object.");
        }
        else
        {
            if (const auto s = dispIt->find("surface"); s != dispIt->end())
            {
                if (!s->is_string() || !IsOneOf(s->get_ref<const std::string&>(), {"material", "solid", "checker", "vertex-color"}))
                    addError("display.surface must be material, solid, checker, or vertex-color.");
            }
            if (const auto w = dispIt->find("wireframe"); w != dispIt->end())
            {
                if (!w->is_string() || !IsOneOf(w->get_ref<const std::string&>(), {"off", "overlay", "only"}))
                    addError("display.wireframe must be off, overlay, or only.");
            }
        }
    }

    return report;
}

AssetValidationReport ValidateTextureGraphJson(const std::string& jsonText, bool tileable)
{
    AssetValidationReport report;
    try
    {
        TextureGraph graph = TextureGraph::FromJson(jsonText);
        graph.Validate(tileable);
    }
    catch (const std::exception& ex)
    {
        report.valid = false;
        report.errors.emplace_back(ex.what());
    }
    return report;
}

AssetPatchJournal& AssetPatchJournal::Get()
{
    static AssetPatchJournal journal;
    return journal;
}

bool AssetPatchJournal::PatchJsonFile(const std::filesystem::path& filePath, std::string_view kind,
    const std::vector<AssetPatchOp>& ops, bool dryRun, json& outResult, std::string& error)
{
    std::string originalText;
    if (!ReadTextFile(filePath, originalText, error))
        return false;

    json document = json::parse(originalText, nullptr, false);
    if (!document.is_object())
    {
        error = "Target file is not a valid JSON object: " + filePath.u8string();
        return false;
    }

    json diffs = json::array();
    for (const auto& op : ops)
    {
        json diff;
        if (!ApplyPatchOp(document, op, diff, error))
            return false;
        diffs.push_back(std::move(diff));
    }

    const AssetValidationReport validation = ValidateByKind(kind, document, filePath.parent_path());
    if (!validation.valid)
    {
        error = "Patched document failed validation.";
        outResult = json{
            {"path", filePath.u8string()},
            {"dry_run", dryRun},
            {"validation", validation.ToJson()},
            {"diffs", std::move(diffs)},
        };
        return false;
    }

    std::string token;
    if (!dryRun)
    {
        const std::string updatedText = document.dump(2) + '\n';
        if (!ReplaceTextFile(filePath, updatedText, error))
            return false;
        token = "patch-" + std::to_string(nextTokenId_++);
        entries_[token] = Entry{filePath, std::move(originalText)};
    }

    outResult = json{
        {"path", filePath.u8string()},
        {"kind", kind},
        {"dry_run", dryRun},
        {"token", token.empty() ? json(nullptr) : json(token)},
        {"validation", validation.ToJson()},
        {"diffs", std::move(diffs)},
    };
    return true;
}

bool AssetPatchJournal::Rollback(std::string_view token, json& outResult, std::string& error)
{
    const auto it = entries_.find(token);
    if (it == entries_.end())
    {
        error = "Unknown rollback token: " + std::string(token);
        return false;
    }

    if (!ReplaceTextFile(it->second.path, it->second.previousContent, error))
        return false;

    const std::string pathStr = it->second.path.u8string();
    entries_.erase(it);
    outResult = json{
        {"rolled_back", true},
        {"token", token},
        {"path", pathStr},
    };
    return true;
}

} // namespace Aurora
