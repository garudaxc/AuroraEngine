#pragma once

#include "Core/AgentTypes.h"
#include "Math/Vector.h"
#include "Math/Quaternion.h"
#include "Scene/AABB.h"
#include "tinygltf/json.hpp"

#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace Aurora
{

struct TypeDesc;

enum class FieldType : std::uint8_t
{
    Bool = 0,
    Int32,
    UInt32,
    Int64,
    UInt64,
    Float,
    Double,
    String,
    Path,
    Enum,
    Vec2,
    Vec3,
    Vec4,
    Quat,
    Color3,
    Color4,
    AABB,
    Struct,
    StringList,
    Vec3List,
    Json,
};

const char* FieldTypeName(FieldType type);

enum class FieldFlags : std::uint32_t
{
    None = 0,
    Summary = 1u << 0,
    ReadOnly = 1u << 1,
    Color = 1u << 2,
    Hidden = 1u << 3,
};

inline constexpr FieldFlags operator|(FieldFlags a, FieldFlags b)
{
    return static_cast<FieldFlags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

inline constexpr FieldFlags operator&(FieldFlags a, FieldFlags b)
{
    return static_cast<FieldFlags>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}

inline FieldFlags& operator|=(FieldFlags& a, FieldFlags b)
{
    a = a | b;
    return a;
}

inline constexpr bool HasFieldFlag(FieldFlags flags, FieldFlags flag)
{
    return (static_cast<std::uint32_t>(flags) & static_cast<std::uint32_t>(flag)) != 0;
}

struct EnumEntry
{
    std::string name;
    std::int64_t value = 0;
};

struct EnumDesc
{
    std::string name;
    std::vector<EnumEntry> entries;

    const char* NameOf(std::int64_t value) const;
    bool ValueOf(std::string_view token, std::int64_t& outValue) const;
};

struct FieldDesc
{
    std::string name;
    std::string help;
    std::string unit;
    FieldType type = FieldType::Float;
    FieldFlags flags = FieldFlags::None;
    std::optional<double> minValue;
    std::optional<double> maxValue;
    nlohmann::json defaultJson;
    const EnumDesc* enumDesc = nullptr;
    const TypeDesc* nestedType = nullptr;
    bool isPath = false;

    std::function<nlohmann::json(const void* obj, AgentDetailLevel detail)> getJson;
    std::function<bool(void* obj, const FieldDesc& field, const nlohmann::json& value, std::string& error)> setJson;
    std::function<bool(const FieldDesc& field, const nlohmann::json& value, std::string& error)> validateJson;
    std::function<void*(void* obj)> getMutablePtr;
    std::function<const void*(const void* obj)> getConstPtr;
    std::function<void(void* obj)> onChanged;

    bool IsReadOnly() const { return HasFieldFlag(flags, FieldFlags::ReadOnly); }
    bool IsSummary() const { return HasFieldFlag(flags, FieldFlags::Summary); }
    bool IsColor() const { return HasFieldFlag(flags, FieldFlags::Color); }
    bool IsHidden() const { return HasFieldFlag(flags, FieldFlags::Hidden); }
};

struct ActionDesc
{
    std::string name;
    std::string summary;
    nlohmann::json paramsSchema = nlohmann::json::object();
    AgentPermission permission = AgentPermission::RuntimeMutate;
    std::function<nlohmann::json(void* obj, const nlohmann::json& params, bool& ok, std::string& error)> invoke;
};

struct TypeDesc
{
    std::string name;
    std::string description;
    std::vector<FieldDesc> fields;
    std::vector<ActionDesc> actions;

    const FieldDesc* FindField(std::string_view fieldName) const;
    const ActionDesc* FindAction(std::string_view actionName) const;
};

namespace ReflectionDetail
{

bool ParseBool(const nlohmann::json& v, bool& out, std::string& error);
bool ParseInt64(const nlohmann::json& v, std::int64_t& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error);
bool ParseUInt64(const nlohmann::json& v, std::uint64_t& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error);
bool ParseDouble(const nlohmann::json& v, double& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error);
bool ParseString(const nlohmann::json& v, std::string& out, std::string& error);
bool ParseStringList(const nlohmann::json& v, std::vector<std::string>& out, std::string& error);
bool ParseVec3List(const nlohmann::json& v, std::vector<Vector3f>& out, std::string& error);
bool ParseVec2(const nlohmann::json& v, Vector2f& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error);
bool ParseVec3(const nlohmann::json& v, Vector3f& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error);
bool ParseVec4(const nlohmann::json& v, Vector4f& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error);
bool ParseQuat(const nlohmann::json& v, Quaternionf& out, std::string& error);
bool ParseAABB(const nlohmann::json& v, AABB& out, std::string& error);

template <typename T>
struct FieldTraits
{
    static constexpr bool Supported = false;
};

template <> struct FieldTraits<bool>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Bool;
    static nlohmann::json ToJson(const bool& v) { return nlohmann::json(v); }
    static bool FromJson(const nlohmann::json& j, bool& out,
        std::optional<double>, std::optional<double>, std::string& err)
    {
        return ParseBool(j, out, err);
    }
};

template <> struct FieldTraits<int>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Int32;
    static nlohmann::json ToJson(const int& v) { return nlohmann::json(v); }
    static bool FromJson(const nlohmann::json& j, int& out,
        std::optional<double> minV, std::optional<double> maxV, std::string& err)
    {
        std::int64_t tmp = 0;
        const double effMin = minV ? (std::max)(*minV, static_cast<double>((std::numeric_limits<int>::min)()))
                                   : static_cast<double>((std::numeric_limits<int>::min)());
        const double effMax = maxV ? (std::min)(*maxV, static_cast<double>((std::numeric_limits<int>::max)()))
                                   : static_cast<double>((std::numeric_limits<int>::max)());
        if (!ParseInt64(j, tmp, effMin, effMax, err))
            return false;
        out = static_cast<int>(tmp);
        return true;
    }
};

template <> struct FieldTraits<unsigned>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::UInt32;
    static nlohmann::json ToJson(const unsigned& v) { return nlohmann::json(v); }
    static bool FromJson(const nlohmann::json& j, unsigned& out,
        std::optional<double> minV, std::optional<double> maxV, std::string& err)
    {
        std::uint64_t tmp = 0;
        const double effMin = minV ? (std::max)(*minV, 0.0) : 0.0;
        const double effMax = maxV ? (std::min)(*maxV, static_cast<double>((std::numeric_limits<unsigned>::max)()))
                                   : static_cast<double>((std::numeric_limits<unsigned>::max)());
        if (!ParseUInt64(j, tmp, effMin, effMax, err))
            return false;
        if (tmp > static_cast<std::uint64_t>((std::numeric_limits<unsigned>::max)()))
        {
            err = "Value exceeds unsigned 32-bit maximum.";
            return false;
        }
        out = static_cast<unsigned>(tmp);
        return true;
    }
};

template <> struct FieldTraits<std::int64_t>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Int64;
    static nlohmann::json ToJson(const std::int64_t& v) { return nlohmann::json(v); }
    static bool FromJson(const nlohmann::json& j, std::int64_t& out,
        std::optional<double> minV, std::optional<double> maxV, std::string& err)
    {
        return ParseInt64(j, out, minV, maxV, err);
    }
};

template <> struct FieldTraits<std::uint64_t>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::UInt64;
    static nlohmann::json ToJson(const std::uint64_t& v) { return nlohmann::json(v); }
    static bool FromJson(const nlohmann::json& j, std::uint64_t& out,
        std::optional<double> minV, std::optional<double> maxV, std::string& err)
    {
        return ParseUInt64(j, out, minV, maxV, err);
    }
};

template <> struct FieldTraits<float>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Float;
    static nlohmann::json ToJson(const float& v) { return nlohmann::json(v); }
    static bool FromJson(const nlohmann::json& j, float& out,
        std::optional<double> minV, std::optional<double> maxV, std::string& err)
    {
        double tmp = 0.0;
        if (!ParseDouble(j, tmp, minV, maxV, err))
            return false;
        const float f = static_cast<float>(tmp);
        if (!std::isfinite(f))
        {
            err = "Expected finite 32-bit float value.";
            return false;
        }
        out = f;
        return true;
    }
};

template <> struct FieldTraits<double>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Double;
    static nlohmann::json ToJson(const double& v) { return nlohmann::json(v); }
    static bool FromJson(const nlohmann::json& j, double& out,
        std::optional<double> minV, std::optional<double> maxV, std::string& err)
    {
        return ParseDouble(j, out, minV, maxV, err);
    }
};

template <> struct FieldTraits<std::string>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::String;
    static nlohmann::json ToJson(const std::string& v) { return nlohmann::json(v); }
    static bool FromJson(const nlohmann::json& j, std::string& out,
        std::optional<double>, std::optional<double>, std::string& err)
    {
        return ParseString(j, out, err);
    }
};

template <> struct FieldTraits<std::vector<std::string>>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::StringList;
    static nlohmann::json ToJson(const std::vector<std::string>& v) { return nlohmann::json(v); }
    static bool FromJson(const nlohmann::json& j, std::vector<std::string>& out,
        std::optional<double>, std::optional<double>, std::string& err)
    {
        return ParseStringList(j, out, err);
    }
};

template <> struct FieldTraits<std::vector<Vector3f>>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Vec3List;
    static nlohmann::json ToJson(const std::vector<Vector3f>& v)
    {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& p : v)
            arr.push_back(nlohmann::json::array({p.x, p.y, p.z}));
        return arr;
    }
    static bool FromJson(const nlohmann::json& j, std::vector<Vector3f>& out,
        std::optional<double>, std::optional<double>, std::string& err)
    {
        return ParseVec3List(j, out, err);
    }
};

template <> struct FieldTraits<Vector2f>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Vec2;
    static nlohmann::json ToJson(const Vector2f& v) { return nlohmann::json::array({v.x, v.y}); }
    static bool FromJson(const nlohmann::json& j, Vector2f& out,
        std::optional<double> minV, std::optional<double> maxV, std::string& err)
    {
        return ParseVec2(j, out, minV, maxV, err);
    }
};

template <> struct FieldTraits<Vector3f>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Vec3;
    static nlohmann::json ToJson(const Vector3f& v) { return nlohmann::json::array({v.x, v.y, v.z}); }
    static bool FromJson(const nlohmann::json& j, Vector3f& out,
        std::optional<double> minV, std::optional<double> maxV, std::string& err)
    {
        return ParseVec3(j, out, minV, maxV, err);
    }
};

template <> struct FieldTraits<Vector4f>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Vec4;
    static nlohmann::json ToJson(const Vector4f& v) { return nlohmann::json::array({v.x, v.y, v.z, v.w}); }
    static bool FromJson(const nlohmann::json& j, Vector4f& out,
        std::optional<double> minV, std::optional<double> maxV, std::string& err)
    {
        return ParseVec4(j, out, minV, maxV, err);
    }
};

template <> struct FieldTraits<Quaternionf>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Quat;
    static nlohmann::json ToJson(const Quaternionf& q) { return nlohmann::json::array({q.w, q.x, q.y, q.z}); }
    static bool FromJson(const nlohmann::json& j, Quaternionf& out,
        std::optional<double>, std::optional<double>, std::string& err)
    {
        return ParseQuat(j, out, err);
    }
};

template <> struct FieldTraits<AABB>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::AABB;
    static nlohmann::json ToJson(const AABB& b)
    {
        if (b.vMin.x > b.vMax.x || b.vMin.y > b.vMax.y || b.vMin.z > b.vMax.z)
            return nlohmann::json(nullptr);
        return nlohmann::json{
            {"min", nlohmann::json::array({b.vMin.x, b.vMin.y, b.vMin.z})},
            {"max", nlohmann::json::array({b.vMax.x, b.vMax.y, b.vMax.z})},
        };
    }
    static bool FromJson(const nlohmann::json& j, AABB& out,
        std::optional<double>, std::optional<double>, std::string& err)
    {
        return ParseAABB(j, out, err);
    }
};

template <> struct FieldTraits<nlohmann::json>
{
    static constexpr bool Supported = true;
    static constexpr FieldType Type = FieldType::Json;
    static nlohmann::json ToJson(const nlohmann::json& v) { return v; }
    static bool FromJson(const nlohmann::json& j, nlohmann::json& out,
        std::optional<double>, std::optional<double>, std::string&)
    {
        out = j;
        return true;
    }
};

} // namespace ReflectionDetail

template <typename T>
class TypeBuilder
{
public:
    TypeBuilder(std::string name, std::string description = {})
    {
        desc_.name = std::move(name);
        desc_.description = std::move(description);
    }

    template <typename MemberT, typename OwnerT, typename = std::enable_if_t<std::is_base_of_v<OwnerT, T>>>
    TypeBuilder& Field(std::string name, MemberT OwnerT::* member)
    {
        static_assert(ReflectionDetail::FieldTraits<MemberT>::Supported,
            "Unsupported member type for TypeBuilder::Field");
        FieldDesc f;
        f.name = std::move(name);
        f.type = ReflectionDetail::FieldTraits<MemberT>::Type;
        f.getConstPtr = [member](const void* obj) -> const void* {
            return &(static_cast<const T*>(obj)->*member);
        };
        f.getMutablePtr = [member](void* obj) -> void* {
            return &(static_cast<T*>(obj)->*member);
        };
        f.getJson = [member](const void* obj, AgentDetailLevel) -> nlohmann::json {
            return ReflectionDetail::FieldTraits<MemberT>::ToJson(static_cast<const T*>(obj)->*member);
        };
        f.setJson = [member](void* obj, const FieldDesc& fd, const nlohmann::json& val, std::string& err) -> bool {
            MemberT tmp{};
            if (!ReflectionDetail::FieldTraits<MemberT>::FromJson(val, tmp, fd.minValue, fd.maxValue, err))
                return false;
            static_cast<T*>(obj)->*member = std::move(tmp);
            return true;
        };
        f.validateJson = [](const FieldDesc& fd, const nlohmann::json& val, std::string& err) -> bool {
            MemberT tmp{};
            return ReflectionDetail::FieldTraits<MemberT>::FromJson(val, tmp, fd.minValue, fd.maxValue, err);
        };
        desc_.fields.push_back(std::move(f));
        return *this;
    }

    template <typename EnumT, typename OwnerT, typename = std::enable_if_t<std::is_base_of_v<OwnerT, T>>>
    TypeBuilder& EnumField(std::string name, EnumT OwnerT::* member, const EnumDesc* enumDesc)
    {
        static_assert(std::is_enum_v<EnumT>, "EnumField expects an enum member");
        FieldDesc f;
        f.name = std::move(name);
        f.type = FieldType::Enum;
        f.enumDesc = enumDesc;
        f.getConstPtr = [member](const void* obj) -> const void* {
            return &(static_cast<const T*>(obj)->*member);
        };
        f.getMutablePtr = [member](void* obj) -> void* {
            return &(static_cast<T*>(obj)->*member);
        };
        f.getJson = [member, enumDesc](const void* obj, AgentDetailLevel) -> nlohmann::json {
            const auto v = static_cast<std::int64_t>(static_cast<const T*>(obj)->*member);
            if (const char* s = enumDesc ? enumDesc->NameOf(v) : nullptr)
                return nlohmann::json(s);
            return nlohmann::json(v);
        };
        f.setJson = [member, enumDesc](void* obj, const FieldDesc&, const nlohmann::json& val, std::string& err) -> bool {
            if (!enumDesc)
            {
                err = "Missing enum descriptor.";
                return false;
            }
            if (!val.is_string())
            {
                err = "Expected enum string value.";
                return false;
            }
            std::int64_t parsed = 0;
            if (!enumDesc->ValueOf(val.get_ref<const std::string&>(), parsed))
            {
                err = "Invalid enum value '" + val.get_ref<const std::string&>() + "' for " + enumDesc->name + ".";
                return false;
            }
            static_cast<T*>(obj)->*member = static_cast<EnumT>(parsed);
            return true;
        };
        f.validateJson = [enumDesc](const FieldDesc&, const nlohmann::json& val, std::string& err) -> bool {
            if (!enumDesc || !val.is_string())
            {
                err = "Expected enum string value.";
                return false;
            }
            std::int64_t parsed = 0;
            if (!enumDesc->ValueOf(val.get_ref<const std::string&>(), parsed))
            {
                err = "Invalid enum value '" + val.get_ref<const std::string&>() + "' for " + enumDesc->name + ".";
                return false;
            }
            return true;
        };
        desc_.fields.push_back(std::move(f));
        return *this;
    }

    template <typename StructT, typename OwnerT, typename = std::enable_if_t<std::is_base_of_v<OwnerT, T>>>
    TypeBuilder& StructField(std::string name, StructT OwnerT::* member, const TypeDesc* nestedDesc)
    {
        FieldDesc f;
        f.name = std::move(name);
        f.type = FieldType::Struct;
        f.nestedType = nestedDesc;
        f.getConstPtr = [member](const void* obj) -> const void* {
            return &(static_cast<const T*>(obj)->*member);
        };
        f.getMutablePtr = [member](void* obj) -> void* {
            return &(static_cast<T*>(obj)->*member);
        };
        desc_.fields.push_back(std::move(f));
        return *this;
    }

    template <typename ValueT>
    TypeBuilder& Property(std::string name,
        std::function<ValueT(const T&)> getter,
        std::function<bool(T&, const ValueT&, std::string&)> setter = {})
    {
        static_assert(ReflectionDetail::FieldTraits<ValueT>::Supported,
            "Unsupported value type for TypeBuilder::Property");
        FieldDesc f;
        f.name = std::move(name);
        f.type = ReflectionDetail::FieldTraits<ValueT>::Type;
        if (!setter)
            f.flags |= FieldFlags::ReadOnly;
        f.getJson = [getter](const void* obj, AgentDetailLevel) -> nlohmann::json {
            return ReflectionDetail::FieldTraits<ValueT>::ToJson(getter(*static_cast<const T*>(obj)));
        };
        if (setter)
        {
            f.setJson = [setter](void* obj, const FieldDesc& fd, const nlohmann::json& val, std::string& err) -> bool {
                ValueT tmp{};
                if (!ReflectionDetail::FieldTraits<ValueT>::FromJson(val, tmp, fd.minValue, fd.maxValue, err))
                    return false;
                return setter(*static_cast<T*>(obj), tmp, err);
            };
        }
        f.validateJson = [](const FieldDesc& fd, const nlohmann::json& val, std::string& err) -> bool {
            ValueT tmp{};
            return ReflectionDetail::FieldTraits<ValueT>::FromJson(val, tmp, fd.minValue, fd.maxValue, err);
        };
        desc_.fields.push_back(std::move(f));
        return *this;
    }

    template <typename EnumT>
    TypeBuilder& EnumProperty(std::string name, const EnumDesc* enumDesc,
        std::function<EnumT(const T&)> getter,
        std::function<bool(T&, EnumT, std::string&)> setter = {})
    {
        static_assert(std::is_enum_v<EnumT>, "EnumProperty expects an enum type");
        FieldDesc f;
        f.name = std::move(name);
        f.type = FieldType::Enum;
        f.enumDesc = enumDesc;
        if (!setter)
            f.flags |= FieldFlags::ReadOnly;
        f.getJson = [getter, enumDesc](const void* obj, AgentDetailLevel) -> nlohmann::json {
            const auto v = static_cast<std::int64_t>(getter(*static_cast<const T*>(obj)));
            if (const char* s = enumDesc ? enumDesc->NameOf(v) : nullptr)
                return nlohmann::json(s);
            return nlohmann::json(v);
        };
        if (setter)
        {
            f.setJson = [setter, enumDesc](void* obj, const FieldDesc&, const nlohmann::json& val, std::string& err) -> bool {
                if (!enumDesc || !val.is_string())
                {
                    err = "Expected enum string value.";
                    return false;
                }
                std::int64_t parsed = 0;
                if (!enumDesc->ValueOf(val.get_ref<const std::string&>(), parsed))
                {
                    err = "Invalid enum value '" + val.get_ref<const std::string&>() + "' for " + enumDesc->name + ".";
                    return false;
                }
                return setter(*static_cast<T*>(obj), static_cast<EnumT>(parsed), err);
            };
        }
        f.validateJson = [enumDesc](const FieldDesc&, const nlohmann::json& val, std::string& err) -> bool {
            if (!enumDesc || !val.is_string())
            {
                err = "Expected enum string value.";
                return false;
            }
            std::int64_t parsed = 0;
            if (!enumDesc->ValueOf(val.get_ref<const std::string&>(), parsed))
            {
                err = "Invalid enum value '" + val.get_ref<const std::string&>() + "' for " + enumDesc->name + ".";
                return false;
            }
            return true;
        };
        desc_.fields.push_back(std::move(f));
        return *this;
    }

    TypeBuilder& JsonProperty(std::string name,
        std::function<nlohmann::json(const T&, AgentDetailLevel)> getter,
        std::function<bool(T&, const nlohmann::json&, std::string&)> setter = {},
        std::function<bool(const nlohmann::json&, std::string&)> validator = {})
    {
        FieldDesc f;
        f.name = std::move(name);
        f.type = FieldType::Json;
        if (!setter)
            f.flags |= FieldFlags::ReadOnly;
        f.getJson = [getter](const void* obj, AgentDetailLevel detail) -> nlohmann::json {
            return getter(*static_cast<const T*>(obj), detail);
        };
        if (setter)
        {
            f.setJson = [setter](void* obj, const FieldDesc&, const nlohmann::json& val, std::string& err) -> bool {
                return setter(*static_cast<T*>(obj), val, err);
            };
        }
        if (validator)
        {
            f.validateJson = [validator](const FieldDesc&, const nlohmann::json& val, std::string& err) -> bool {
                return validator(val, err);
            };
        }
        else
        {
            f.validateJson = [](const FieldDesc&, const nlohmann::json&, std::string&) -> bool {
                return true;
            };
        }
        desc_.fields.push_back(std::move(f));
        return *this;
    }

    TypeBuilder& Summary()
    {
        if (!desc_.fields.empty())
            desc_.fields.back().flags |= FieldFlags::Summary;
        return *this;
    }

    TypeBuilder& ReadOnly()
    {
        if (!desc_.fields.empty())
            desc_.fields.back().flags |= FieldFlags::ReadOnly;
        return *this;
    }

    TypeBuilder& Hidden()
    {
        if (!desc_.fields.empty())
            desc_.fields.back().flags |= FieldFlags::Hidden;
        return *this;
    }

    TypeBuilder& AsColor()
    {
        if (!desc_.fields.empty())
        {
            auto& f = desc_.fields.back();
            f.flags |= FieldFlags::Color;
            if (f.type == FieldType::Vec3)
                f.type = FieldType::Color3;
            else if (f.type == FieldType::Vec4)
                f.type = FieldType::Color4;
        }
        return *this;
    }

    TypeBuilder& AsPath()
    {
        if (!desc_.fields.empty())
        {
            auto& f = desc_.fields.back();
            f.type = FieldType::Path;
            f.isPath = true;
        }
        return *this;
    }

    TypeBuilder& Range(double minVal, double maxVal)
    {
        if (!desc_.fields.empty())
        {
            desc_.fields.back().minValue = minVal;
            desc_.fields.back().maxValue = maxVal;
        }
        return *this;
    }

    TypeBuilder& Min(double minVal)
    {
        if (!desc_.fields.empty())
            desc_.fields.back().minValue = minVal;
        return *this;
    }

    TypeBuilder& Max(double maxVal)
    {
        if (!desc_.fields.empty())
            desc_.fields.back().maxValue = maxVal;
        return *this;
    }

    TypeBuilder& Unit(std::string unit)
    {
        if (!desc_.fields.empty())
            desc_.fields.back().unit = std::move(unit);
        return *this;
    }

    TypeBuilder& Help(std::string help)
    {
        if (!desc_.fields.empty())
            desc_.fields.back().help = std::move(help);
        return *this;
    }

    TypeBuilder& Validate(std::function<bool(const FieldDesc&, const nlohmann::json&, std::string&)> validator)
    {
        if (!desc_.fields.empty() && validator)
            desc_.fields.back().validateJson = std::move(validator);
        return *this;
    }

    template <typename DefaultT>
    TypeBuilder& Default(const DefaultT& value)
    {
        if (!desc_.fields.empty())
        {
            auto& f = desc_.fields.back();
            if constexpr (std::is_enum_v<DefaultT>)
            {
                if (f.enumDesc)
                {
                    if (const char* name = f.enumDesc->NameOf(static_cast<std::int64_t>(value)))
                        f.defaultJson = nlohmann::json(name);
                }
            }
            else if constexpr (ReflectionDetail::FieldTraits<DefaultT>::Supported)
            {
                f.defaultJson = ReflectionDetail::FieldTraits<DefaultT>::ToJson(value);
            }
            else if constexpr (std::is_convertible_v<DefaultT, std::string_view>)
            {
                f.defaultJson = nlohmann::json(std::string(value));
            }
        }
        return *this;
    }

    TypeBuilder& OnChanged(std::function<void(T&)> fn)
    {
        if (!desc_.fields.empty() && fn)
        {
            desc_.fields.back().onChanged = [fn = std::move(fn)](void* obj) {
                fn(*static_cast<T*>(obj));
            };
        }
        return *this;
    }

    TypeBuilder& Action(std::string name, std::string summary, nlohmann::json paramsSchema,
        AgentPermission permission,
        std::function<nlohmann::json(T&, const nlohmann::json&, bool& ok, std::string& error)> fn)
    {
        ActionDesc a;
        a.name = std::move(name);
        a.summary = std::move(summary);
        a.paramsSchema = std::move(paramsSchema);
        a.permission = permission;
        a.invoke = [fn = std::move(fn)](void* obj, const nlohmann::json& params, bool& ok, std::string& err) -> nlohmann::json {
            return fn(*static_cast<T*>(obj), params, ok, err);
        };
        desc_.actions.push_back(std::move(a));
        return *this;
    }

    TypeDesc Build() { return std::move(desc_); }

private:
    TypeDesc desc_;
};

class TypeRegistry
{
public:
    static TypeRegistry& Get();

    void Register(const TypeDesc* desc);
    const TypeDesc* Find(std::string_view name) const;
    std::vector<const TypeDesc*> All() const;

private:
    std::map<std::string, const TypeDesc*, std::less<>> types_;
};

// Built-in engine settings reflection descriptors.
const EnumDesc& GetRenderVisualizationModeEnum();
const TypeDesc& GetBloomSettingsTypeDesc();
const TypeDesc& GetFogSettingsTypeDesc();
const TypeDesc& GetEnvironmentSettingsTypeDesc();
const TypeDesc& GetInfiniteGroundSettingsTypeDesc();
const TypeDesc& GetRtaoSettingsTypeDesc();
const TypeDesc& GetRtShadowSettingsTypeDesc();

} // namespace Aurora
