#include "Core/Serialization.h"

namespace Aurora
{
namespace
{

using nlohmann::json;

bool ValidatePatchRecursive(const TypeDesc& desc, const json& patch, const PatchOptions& options,
    const std::string& prefix, std::string& error)
{
    if (!patch.is_object())
    {
        error = (prefix.empty() ? desc.name : prefix) + ": expected JSON object.";
        return false;
    }

    for (auto it = patch.begin(); it != patch.end(); ++it)
    {
        const std::string fullPath = prefix.empty() ? it.key() : (prefix + "." + it.key());
        const FieldDesc* field = desc.FindField(it.key());
        if (!field)
        {
            if (options.rejectUnknownFields)
            {
                error = "Unknown field '" + fullPath + "' on type '" + desc.name + "'.";
                return false;
            }
            continue;
        }
        if (field->IsReadOnly() && !options.allowReadOnly)
        {
            if (options.rejectUnknownFields)
            {
                error = "Field '" + fullPath + "' is read-only.";
                return false;
            }
            continue;
        }
        if (field->type == FieldType::Struct)
        {
            if (!field->nestedType)
            {
                error = "Nested type missing for field '" + fullPath + "'.";
                return false;
            }
            if (!ValidatePatchRecursive(*field->nestedType, it.value(), options, fullPath, error))
                return false;
            continue;
        }
        if (field->validateJson)
        {
            std::string fieldErr;
            if (!field->validateJson(*field, it.value(), fieldErr))
            {
                error = "Invalid value for '" + fullPath + "': " + fieldErr;
                return false;
            }
        }
    }
    return true;
}

bool ApplyPatchRecursive(void* obj, const TypeDesc& desc, const json& patch, const PatchOptions& options,
    const std::string& prefix, bool& changedAny, std::string& error)
{
    if (prefix.empty())
    {
        if (!ValidatePatchRecursive(desc, patch, options, prefix, error))
            return false;
        if (options.dryRun)
            return true;
    }

    for (auto it = patch.begin(); it != patch.end(); ++it)
    {
        const std::string fullPath = prefix.empty() ? it.key() : (prefix + "." + it.key());
        const FieldDesc* field = desc.FindField(it.key());
        if (!field || (field->IsReadOnly() && !options.allowReadOnly))
            continue;

        if (field->type == FieldType::Struct)
        {
            void* nestedPtr = field->getMutablePtr ? field->getMutablePtr(obj) : nullptr;
            if (!nestedPtr || !field->nestedType)
            {
                error = "Cannot access nested struct '" + fullPath + "'.";
                return false;
            }
            bool nestedChanged = false;
            if (!ApplyPatchRecursive(nestedPtr, *field->nestedType, it.value(), options, fullPath, nestedChanged, error))
                return false;
            if (nestedChanged)
            {
                changedAny = true;
                if (field->onChanged)
                    field->onChanged(obj);
            }
            continue;
        }

        if (!field->setJson)
        {
            error = "Field '" + fullPath + "' is not writable.";
            return false;
        }
        std::string fieldErr;
        if (!field->setJson(obj, *field, it.value(), fieldErr))
        {
            error = "Failed to set '" + fullPath + "': " + fieldErr;
            return false;
        }
        changedAny = true;
        if (field->onChanged)
            field->onChanged(obj);
    }
    return true;
}

} // namespace

json JsonArchive::Serialize(const void* obj, const TypeDesc& desc, const SerializeOptions& options) const
{
    json result = json::object();
    if (!obj)
        return result;

    for (const auto& field : desc.fields)
    {
        if (field.IsHidden() && !options.includeHidden)
            continue;
        if (field.IsReadOnly() && !options.includeReadOnly)
            continue;
        if (options.detail == AgentDetailLevel::Summary && !field.IsSummary())
            continue;

        json value;
        if (field.type == FieldType::Struct)
        {
            const void* nestedPtr = field.getConstPtr ? field.getConstPtr(obj) : nullptr;
            if (!nestedPtr || !field.nestedType)
                continue;
            value = Serialize(nestedPtr, *field.nestedType, options);
        }
        else if (field.getJson)
        {
            value = field.getJson(obj, options.detail);
        }
        else
        {
            continue;
        }

        if (options.skipDefaults && !field.defaultJson.is_null() && value == field.defaultJson)
            continue;
        result[field.name] = std::move(value);
    }
    return result;
}

bool JsonArchive::Deserialize(void* obj, const TypeDesc& desc, const json& data, std::string& error) const
{
    if (!obj)
    {
        error = "Target object is null.";
        return false;
    }
    PatchOptions opt;
    opt.dryRun = false;
    opt.rejectUnknownFields = false;
    opt.allowReadOnly = false;
    return ApplyPatch(obj, desc, data, opt, error);
}

bool JsonArchive::ApplyPatch(void* obj, const TypeDesc& desc, const json& patch,
    const PatchOptions& options, std::string& error) const
{
    if (!obj)
    {
        error = "Target object is null.";
        return false;
    }
    bool changedAny = false;
    return ApplyPatchRecursive(obj, desc, patch, options, {}, changedAny, error);
}

json SerializeJson(const void* obj, const TypeDesc& desc, const SerializeOptions& options)
{
    static const JsonArchive archive;
    return archive.Serialize(obj, desc, options);
}

bool DeserializeJson(void* obj, const TypeDesc& desc, const json& data, std::string& error)
{
    static const JsonArchive archive;
    return archive.Deserialize(obj, desc, data, error);
}

bool ApplyPatchJson(void* obj, const TypeDesc& desc, const json& patch,
    const PatchOptions& options, std::string& error)
{
    static const JsonArchive archive;
    return archive.ApplyPatch(obj, desc, patch, options, error);
}

json BuildJsonSchema(const TypeDesc& desc)
{
    json fields = json::array();
    for (const auto& f : desc.fields)
    {
        json entry{
            {"name", f.name},
            {"type", FieldTypeName(f.type)},
            {"read_only", f.IsReadOnly()},
            {"summary", f.IsSummary()},
        };
        if (!f.help.empty())
            entry["help"] = f.help;
        if (!f.unit.empty())
            entry["unit"] = f.unit;
        if (!f.defaultJson.is_null())
            entry["default"] = f.defaultJson;
        if (f.minValue)
            entry["min"] = *f.minValue;
        if (f.maxValue)
            entry["max"] = *f.maxValue;
        if (f.enumDesc)
        {
            json values = json::array();
            for (const auto& e : f.enumDesc->entries)
                values.push_back(e.name);
            entry["enum"] = std::move(values);
        }
        if (f.type == FieldType::Struct && f.nestedType)
            entry["struct"] = BuildJsonSchema(*f.nestedType);
        fields.push_back(std::move(entry));
    }

    json actions = json::array();
    for (const auto& a : desc.actions)
    {
        actions.push_back(json{
            {"name", a.name},
            {"summary", a.summary},
            {"permission", AgentPermissionName(a.permission)},
            {"params_schema", a.paramsSchema.Get()},
        });
    }

    return json{
        {"name", desc.name},
        {"description", desc.description},
        {"fields", std::move(fields)},
        {"actions", std::move(actions)},
    };
}

} // namespace Aurora
