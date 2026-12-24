#pragma once

#include "Core/Reflection.h"

#include <string>

namespace Aurora
{

struct SerializeOptions
{
    AgentDetailLevel detail = AgentDetailLevel::Full;
    bool skipDefaults = false;
    bool includeReadOnly = true;
    bool includeHidden = false;
};

struct PatchOptions
{
    bool dryRun = false;
    bool rejectUnknownFields = true;
    bool allowReadOnly = false;
};

// Serialization interface boundary (currently implemented by JSON; binary formats can plug in cleanly).
class IArchive
{
public:
    virtual ~IArchive() = default;
    virtual nlohmann::json Serialize(const void* obj, const TypeDesc& desc, const SerializeOptions& options) const = 0;
    virtual bool Deserialize(void* obj, const TypeDesc& desc, const nlohmann::json& data, std::string& error) const = 0;
    virtual bool ApplyPatch(void* obj, const TypeDesc& desc, const nlohmann::json& patch,
        const PatchOptions& options, std::string& error) const = 0;
};

class JsonArchive final : public IArchive
{
public:
    nlohmann::json Serialize(const void* obj, const TypeDesc& desc, const SerializeOptions& options) const override;
    bool Deserialize(void* obj, const TypeDesc& desc, const nlohmann::json& data, std::string& error) const override;
    bool ApplyPatch(void* obj, const TypeDesc& desc, const nlohmann::json& patch,
        const PatchOptions& options, std::string& error) const override;
};

nlohmann::json SerializeJson(const void* obj, const TypeDesc& desc, const SerializeOptions& options = {});
bool DeserializeJson(void* obj, const TypeDesc& desc, const nlohmann::json& data, std::string& error);
bool ApplyPatchJson(void* obj, const TypeDesc& desc, const nlohmann::json& patch,
    const PatchOptions& options, std::string& error);
nlohmann::json BuildJsonSchema(const TypeDesc& desc);

} // namespace Aurora
