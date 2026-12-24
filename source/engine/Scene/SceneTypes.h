#pragma once

#include "Scene/AABB.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Aurora
{

using NodeId = std::uint64_t;
inline constexpr NodeId InvalidNodeId = 0;

enum class SceneNodeFlags : std::uint32_t
{
    None = 0,
    Locked = 1u << 0,
    Transient = 1u << 1,
};

inline constexpr SceneNodeFlags operator|(SceneNodeFlags a, SceneNodeFlags b)
{
    return static_cast<SceneNodeFlags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

inline constexpr SceneNodeFlags operator&(SceneNodeFlags a, SceneNodeFlags b)
{
    return static_cast<SceneNodeFlags>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}

inline constexpr SceneNodeFlags operator~(SceneNodeFlags a)
{
    return static_cast<SceneNodeFlags>(~static_cast<std::uint32_t>(a));
}

inline SceneNodeFlags& operator|=(SceneNodeFlags& a, SceneNodeFlags b)
{
    a = a | b;
    return a;
}

inline constexpr bool HasNodeFlag(SceneNodeFlags flags, SceneNodeFlags flag)
{
    return (static_cast<std::uint32_t>(flags) & static_cast<std::uint32_t>(flag)) != 0;
}

struct SceneQueryFilter
{
    std::string namePattern;
    std::string pathPrefix;
    std::vector<std::string> requiredTags;
    std::vector<std::string> requiredComponents;
    bool activeOnly = false;
    std::optional<Vector3f> boundsContainsPoint;
    std::optional<AABB> boundsIntersects;
    std::size_t limit = 0; // 0 = unlimited
};

} // namespace Aurora
