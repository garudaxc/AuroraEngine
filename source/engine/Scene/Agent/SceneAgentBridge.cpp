#include "Scene/Procedural/ProceduralPrefab.h"
#include "Motion/Motion.h"
#include "Scene/Procedural/ProceduralQuality.h"
#include "Scene/InstanceComponent.h"
#include "Scene/Agent/SceneAgentBridge.h"
#include "Core/Log.h"
#include "Render/MeshGen/MeshGraph.h"
#include "Render/Diagnostics/SceneDiagnostics.h"
#include "Render/Pipeline/SceneDynamicRenderer.h"
#include "Render/Particles/SceneParticlePass.h"
#include "Render/Pipeline/SceneRenderer.h"
#include "Resource/AssetCatalog.h"
#include "Scene/SceneComponents.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_map>

namespace Aurora
{
void SceneAgentHooks::BindRenderer(SceneRenderer& renderer)
{
    onSurfaceTool = [&renderer](const auto& request, auto& result, std::string& error) {
        return renderer.Dynamic().SurfaceTool(request, result, error);
    };
    onPreviewTexture = [&renderer](const auto& request, auto& result, std::string& error) {
        return renderer.Dynamic().PreviewTexture(request, result, error);
    };
    onBakeProceduralTextures = [&renderer](const auto& materials, auto& images, std::string& error) {
        return renderer.Dynamic().BakeProceduralMaterialImages(materials, images, error);
    };
    onSceneRestored = [&renderer, restore = std::move(onSceneRestored)](Scene& scene) {
        renderer.Particles().Reset();
        if (restore) restore(scene);
    };
}

namespace
{

using nlohmann::json;

std::string LowerExt(const std::filesystem::path& path)
{
    std::string ext = path.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

bool ParseNodeFlags(const json& v, SceneNodeFlags& out, std::string& error)
{
    if (!v.is_array())
    {
        error = "Expected flags array.";
        return false;
    }
    SceneNodeFlags flags = SceneNodeFlags::None;
    for (const auto& item : v)
    {
        if (!item.is_string())
        {
            error = "Expected string flag name.";
            return false;
        }
        const auto& s = item.get_ref<const std::string&>();
        if (s == "locked") flags |= SceneNodeFlags::Locked;
        else if (s == "transient") flags |= SceneNodeFlags::Transient;
        else
        {
            error = "Unknown node flag: " + s;
            return false;
        }
    }
    out = flags;
    return true;
}

// Compile explicit field paths once per request. Preserve the hierarchy in the reply.
struct NodeProjection
{
    std::vector<json::json_pointer> paths;
    bool needsFull = false;
    bool needsWorldPosition = false;

    bool Parse(const json& fields, std::string& error)
    {
        std::vector<std::string> names;
        if (!ReflectionDetail::ParseStringList(fields, names, error) || names.empty())
        {
            error = "fields must be a non-empty array of dotted paths.";
            return false;
        }
        for (const auto& name : names)
        {
            const auto dot = name.find('.');
            const auto key = name.substr(0, dot);
            const bool nested = key == "transform" || key == "components" || key == "world_bounds";
            if (name.empty() || name.back() == '.' || name.find("..") != std::string::npos ||
                name.find_first_of("/~") != std::string::npos || std::count(name.begin(), name.end(), '.') > 16 ||
                (!nested && (dot != std::string::npos ||
                    (key != "id" && key != "name" && key != "path" && key != "parent_id" &&
                     key != "active" && key != "locked" && key != "tags" && key != "flags" &&
                     key != "world_position"))))
            {
                error = "Unknown or invalid node field: " + name;
                return false;
            }
            needsFull |= nested || key == "flags" || key == "tags";
            needsWorldPosition |= key == "world_position";
            std::string pointer = "/" + name;
            std::replace(pointer.begin(), pointer.end(), '.', '/');
            paths.emplace_back(pointer);
        }
        return true;
    }

    json Select(const SceneNode& node, AgentDetailLevel detail) const
    {
        if (paths.empty())
            return node.SerializeNode(detail, false);
        json data = node.SerializeNode(needsFull ? AgentDetailLevel::Full : AgentDetailLevel::Summary, false);
        if (needsWorldPosition && !needsFull)
        {
            const Vector3f wp = node.WorldPosition();
            data["world_position"] = {wp.x, wp.y, wp.z};
        }
        json result = json::object();
        for (const auto& path : paths)
        {
            if (!data.contains(path))
                continue;
            try
            {
                result[path] = data.at(path);
            }
            catch (const std::exception&)
            {
                // Ignore conflicting nested/scalar path selections.
            }
        }
        return result;
    }
};

bool ParseQueryFilter(const json& params, SceneQueryFilter& filter, std::string& error)
{
    if (!params.is_object())
    {
        error = "Query filter must be a JSON object.";
        return false;
    }
    for (const auto* key : {"name", "path_prefix", "tag"})
        if (params.contains(key) && !params[key].is_string())
        {
            error = std::string(key) + " must be a string.";
            return false;
        }
    if (params.contains("active_only") && !params["active_only"].is_boolean())
    {
        error = "active_only must be a boolean.";
        return false;
    }
    filter.namePattern = params.value("name", std::string{});
    filter.pathPrefix = params.value("path_prefix", std::string{});
    filter.activeOnly = params.value("active_only", false);
    if (params.contains("tag"))
        filter.requiredTags.push_back(params["tag"].get<std::string>());
    if (params.contains("components") &&
        !ReflectionDetail::ParseStringList(params["components"], filter.requiredComponents, error))
        return false;
    if (params.contains("bounds_contains_point") && !ReflectionDetail::ParseVec3(
            params["bounds_contains_point"], filter.boundsContainsPoint.emplace(), std::nullopt, std::nullopt, error))
        return false;
    if (params.contains("bounds_intersects"))
    {
        AABB& box = filter.boundsIntersects.emplace();
        if (!ReflectionDetail::ParseAABB(params["bounds_intersects"], box, error))
            return false;
        if (box.vMin.x > box.vMax.x || box.vMin.y > box.vMax.y || box.vMin.z > box.vMax.z)
        {
            error = "bounds_intersects must have min <= max on each axis.";
            return false;
        }
    }
    return true;
}

bool IsValidAabb(const AABB& b)
{
    return b.vMin.x <= b.vMax.x && b.vMin.y <= b.vMax.y && b.vMin.z <= b.vMax.z &&
        std::isfinite(b.vMin.x) && std::isfinite(b.vMin.y) && std::isfinite(b.vMin.z) &&
        std::isfinite(b.vMax.x) && std::isfinite(b.vMax.y) && std::isfinite(b.vMax.z);
}

AgentResponse QueryOverlaps(const Scene& scene, const json& params, const AgentRequestContext& ctx)
{
    if (params.contains("ignore_hierarchy") && !params["ignore_hierarchy"].is_boolean())
        return AgentResponse::Fail("invalid_params", "ignore_hierarchy must be a boolean.");
    if (params.contains("count_only") && !params["count_only"].is_boolean())
        return AgentResponse::Fail("invalid_params", "count_only must be a boolean.");
    double minPenetration = 1e-4;
    std::string error;
    if (params.contains("min_penetration") &&
        !ReflectionDetail::ParseDouble(params["min_penetration"], minPenetration, 0.0, std::nullopt, error))
        return AgentResponse::Fail("invalid_params", error);
    for (const auto* key : {"offset", "limit"})
    {
        if (!params.contains(key))
            continue;
        const auto& value = params[key];
        if (!value.is_number_integer() || value < 0 ||
            value.get<std::uint64_t>() > (std::numeric_limits<std::size_t>::max)())
            return AgentResponse::Fail("invalid_params", std::string(key) + " must be a nonnegative integer.");
    }
    const bool ignoreHierarchy = params.value("ignore_hierarchy", true);
    const bool countOnly = params.value("count_only", false);

    // Flush the incremental dynamic BVH and use O(N log N + K) broadphase overlap detection.
    const_cast<SceneSpatialIndex&>(scene.SpatialIndex()).FlushDirty(scene);
    const std::size_t checkedCount = scene.SpatialIndex().Stats().indexedNodes;

    std::unordered_set<NodeId> primaryIds;
    bool hasExplicitPrimary = false;
    if (params.contains("node") || params.contains("nodes"))
    {
        if (params.contains("node") && params.contains("nodes"))
            return AgentResponse::Fail("invalid_params", "Use node or nodes.");
        hasExplicitPrimary = true;
        const json tokens = params.contains("node") ? json::array({params["node"]}) : params["nodes"];
        if (!tokens.is_array() || tokens.empty() || tokens.size() > 4096)
            return AgentResponse::Fail("invalid_params", "Expected 1 to 4096 nodes.");
        for (const auto& tok : tokens)
        {
            const SceneNode* n = scene.ResolveNode(tok, error);
            if (!n)
                return AgentResponse::Fail("node_not_found", error);
            primaryIds.insert(n->Id());
        }
    }

    SceneQueryFilter againstFilter;
    const bool hasAgainst = params.contains("against");
    if (hasAgainst && !ParseQueryFilter(params["against"], againstFilter, error))
        return AgentResponse::Fail("invalid_params", error);
    std::unordered_set<NodeId> againstIds;
    if (hasAgainst)
    {
        for (const SceneNode* n : scene.QueryNodes(againstFilter))
            if (n) againstIds.insert(n->Id());
    }

    struct OverlapPair
    {
        const SceneNode* a;
        const SceneNode* b;
        float penetration;
        Vector3f size;
        AABB box;
    };
    std::vector<OverlapPair> pairs;
    const NodeId rootId = scene.Root().Id();
    scene.SpatialIndex().QueryAllOverlaps(static_cast<float>(minPenetration),
        SPATIAL_MODEL | SPATIAL_INSTANCED | SPATIAL_TERRAIN,
        [&](NodeId idA, NodeId idB, const AABB& overlapBox, float pen) {
            if (idA == rootId || idB == rootId)
                return;
            const SceneNode* na = scene.FindById(idA);
            const SceneNode* nb = scene.FindById(idB);
            if (!na || !nb)
                return;
            if (ignoreHierarchy && (na->IsAncestorOf(*nb) || nb->IsAncestorOf(*na)))
                return;
            const bool aPrimary = !hasExplicitPrimary || primaryIds.count(idA) > 0;
            const bool bPrimary = !hasExplicitPrimary || primaryIds.count(idB) > 0;
            const bool aAgainst = !hasAgainst || againstIds.count(idA) > 0;
            const bool bAgainst = !hasAgainst || againstIds.count(idB) > 0;
            if (!((aPrimary && bAgainst) || (bPrimary && aAgainst)))
                return;
            const Vector3f size = overlapBox.vMax - overlapBox.vMin;
            pairs.push_back({na, nb, pen, size, overlapBox});
        });
    std::sort(pairs.begin(), pairs.end(), [](const OverlapPair& x, const OverlapPair& y) {
        return x.penetration > y.penetration;
    });

    const std::size_t total = pairs.size();
    if (countOnly)
        return AgentResponse::Ok(json{{"count", total}, {"total", total}, {"checked_nodes", checkedCount}},
            ctx.detail, true, {"overlaps"});

    const auto offset = params.value("offset", std::size_t{0});
    const auto limit = params.value("limit", ctx.detail == AgentDetailLevel::Full ? std::size_t{0} : std::size_t{64});
    const auto first = (std::min)(offset, total);
    const auto end = limit ? first + (std::min)(limit, total - first) : total;
    json rows = json::array();
    for (std::size_t i = first; i < end; ++i)
    {
        const auto& p = pairs[i];
        json row{
            {"a_id", p.a->Id()}, {"a_path", p.a->Path()},
            {"b_id", p.b->Id()}, {"b_path", p.b->Path()},
            {"penetration", p.penetration},
        };
        if (ctx.detail == AgentDetailLevel::Full)
        {
            row["overlap_size"] = {p.size.x, p.size.y, p.size.z};
            row["overlap_bounds"] = {
                {"min", {p.box.vMin.x, p.box.vMin.y, p.box.vMin.z}},
                {"max", {p.box.vMax.x, p.box.vMax.y, p.box.vMax.z}},
            };
        }
        rows.push_back(std::move(row));
    }
    json result{
        {"count", rows.size()},
        {"total", total},
        {"offset", offset},
        {"checked_nodes", checkedCount},
        {"overlaps", std::move(rows)},
    };
    std::vector<std::string> omitted;
    if (first > 0 || end < total)
        omitted.push_back("overlaps.outside_page");
    if (end < total)
        result["next_offset"] = end;
    return AgentResponse::Ok(std::move(result), ctx.detail, !omitted.empty(), std::move(omitted));
}

AgentResponse QuerySpatial(const Scene& scene, const json& params, const AgentRequestContext& ctx)
{
    if (!params.contains("shape") || !params["shape"].is_string())
        return AgentResponse::Fail("invalid_params", "Expected 'shape' ('aabb' | 'sphere' | 'frustum' | 'ray').");
    const std::string shape = params["shape"].get<std::string>();
    if (params.contains("count_only") && !params["count_only"].is_boolean())
        return AgentResponse::Fail("invalid_params", "count_only must be a boolean.");
    for (const auto* key : {"offset", "limit"})
    {
        if (!params.contains(key))
            continue;
        const auto& value = params[key];
        if (!value.is_number_integer() || value < 0 ||
            value.get<std::uint64_t>() > (std::numeric_limits<std::size_t>::max)())
            return AgentResponse::Fail("invalid_params", std::string(key) + " must be a nonnegative integer.");
    }

    std::uint32_t mask = SPATIAL_ALL;
    if (params.contains("categories"))
    {
        if (!params["categories"].is_array() || params["categories"].empty())
            return AgentResponse::Fail("invalid_params", "categories must be a non-empty array of strings.");
        mask = SPATIAL_NONE;
        for (const auto& item : params["categories"])
        {
            if (!item.is_string())
                return AgentResponse::Fail("invalid_params", "categories entries must be strings.");
            const std::string& cat = item.get_ref<const std::string&>();
            if (cat == "model") mask |= SPATIAL_MODEL;
            else if (cat == "instanced") mask |= SPATIAL_INSTANCED;
            else if (cat == "terrain") mask |= SPATIAL_TERRAIN;
            else if (cat == "light") mask |= SPATIAL_LIGHT;
            else if (cat == "all") mask |= SPATIAL_ALL;
            else return AgentResponse::Fail("invalid_params", "Unknown spatial category: " + cat);
        }
    }

    auto parseVec3 = [](const json& v, Vector3f& out, const char* name, std::string& err) -> bool {
        if (!v.is_array() || v.size() != 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number())
        {
            err = std::string(name) + " must be a [x, y, z] number array.";
            return false;
        }
        out = Vector3f(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
        return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
    };

    const_cast<SceneSpatialIndex&>(scene.SpatialIndex()).FlushDirty(scene);
    struct HitItem
    {
        NodeId id = InvalidNodeId;
        AABB bounds;
        float sortKey = 0.0f;
        bool hasRayT = false;
    };
    std::vector<HitItem> hits;
    std::string err;

    if (shape == "aabb")
    {
        Vector3f bMin, bMax;
        if (!params.contains("min") || !params.contains("max") ||
            !parseVec3(params["min"], bMin, "min", err) ||
            !parseVec3(params["max"], bMax, "max", err))
            return AgentResponse::Fail("invalid_params", err.empty() ? "aabb requires 'min' and 'max'." : err);
        const AABB box(
            Vector3f((std::min)(bMin.x, bMax.x), (std::min)(bMin.y, bMax.y), (std::min)(bMin.z, bMax.z)),
            Vector3f((std::max)(bMin.x, bMax.x), (std::max)(bMin.y, bMax.y), (std::max)(bMin.z, bMax.z)));
        scene.SpatialIndex().QueryAabb(box, mask, [&](NodeId id, const AABB& b) {
            hits.push_back({id, b, static_cast<float>(id), false});
        });
    }
    else if (shape == "sphere")
    {
        Vector3f center;
        if (!params.contains("center") || !parseVec3(params["center"], center, "center", err) ||
            !params.contains("radius") || !params["radius"].is_number())
            return AgentResponse::Fail("invalid_params", err.empty() ? "sphere requires 'center' and 'radius'." : err);
        const float radius = params["radius"].get<float>();
        if (!std::isfinite(radius) || radius < 0.0f)
            return AgentResponse::Fail("invalid_params", "radius must be finite and >= 0.");
        scene.SpatialIndex().QuerySphere(center, radius, mask, [&](NodeId id, const AABB& b) {
            const Vector3f mid = (b.vMin + b.vMax) * 0.5f;
            hits.push_back({id, b, (mid - center).Length(), false});
        });
    }
    else if (shape == "ray")
    {
        Vector3f origin, dir;
        if (!params.contains("origin") || !params.contains("direction") ||
            !parseVec3(params["origin"], origin, "origin", err) ||
            !parseVec3(params["direction"], dir, "direction", err))
            return AgentResponse::Fail("invalid_params", err.empty() ? "ray requires 'origin' and 'direction'." : err);
        if (dir.LengthSQ() <= 1e-12f)
            return AgentResponse::Fail("invalid_params", "direction must be non-zero.");
        float maxDist = 1000.0f;
        if (params.contains("max_distance"))
        {
            if (!params["max_distance"].is_number())
                return AgentResponse::Fail("invalid_params", "max_distance must be a positive number.");
            maxDist = params["max_distance"].get<float>();
        }
        if (!std::isfinite(maxDist) || maxDist <= 0.0f)
            return AgentResponse::Fail("invalid_params", "max_distance must be finite and > 0.");
        scene.SpatialIndex().QueryRay(origin, dir, maxDist, mask, [&](NodeId id, float tEnter) {
            AABB b;
            scene.SpatialIndex().TryGetBounds(id, b);
            hits.push_back({id, b, tEnter, true});
        });
    }
    else if (shape == "frustum")
    {
        const CameraComponent* cam = scene.FindPrimaryCamera();
        if (!cam)
            return AgentResponse::Fail("camera_not_found", "No primary camera available for frustum query.");
        float aspect = 16.0f / 9.0f;
        if (params.contains("aspect"))
        {
            if (!params["aspect"].is_number())
                return AgentResponse::Fail("invalid_params", "aspect must be a positive number.");
            aspect = params["aspect"].get<float>();
            if (!std::isfinite(aspect) || aspect <= 0.0f)
                return AgentResponse::Fail("invalid_params", "aspect must be finite and > 0.");
        }
        const SpatialFrustumPlanes frustum = SpatialFrustumPlanes::FromViewProj(
            cam->GetViewProjectionMatrix((std::max)(0.1f, aspect)));
        scene.SpatialIndex().QueryFrustum(frustum, mask, [&](NodeId id, const AABB& b) {
            hits.push_back({id, b, static_cast<float>(id), false});
        });
    }
    else
    {
        return AgentResponse::Fail("invalid_params", "Unsupported shape '" + shape + "'. Expected aabb, sphere, frustum or ray.");
    }

    std::sort(hits.begin(), hits.end(), [](const HitItem& a, const HitItem& b) {
        if (a.sortKey != b.sortKey)
            return a.sortKey < b.sortKey;
        return a.id < b.id;
    });

    const std::size_t total = hits.size();
    const bool countOnly = params.value("count_only", false);
    const auto stats = scene.SpatialIndex().Stats();
    if (countOnly)
    {
        return AgentResponse::Ok(json{
            {"shape", shape},
            {"count", total},
            {"total", total},
            {"indexed_nodes", stats.indexedNodes},
            {"pending_bounds_nodes", stats.pendingBoundsNodes},
            {"tree_height", stats.treeHeight},
        }, ctx.detail, true, {"nodes"});
    }

    const std::size_t defaultLimit = ctx.detail == AgentDetailLevel::Full ? 256u : 64u;
    const std::size_t rawLimit = params.value("limit", defaultLimit);
    const std::size_t limit = rawLimit == 0u ? defaultLimit : (std::min<std::size_t>)(rawLimit, 256u);
    const std::size_t offset = params.value("offset", std::size_t{0});
    const std::size_t first = (std::min)(offset, total);
    const std::size_t end = first + (std::min)(limit, total - first);

    json rows = json::array();
    for (std::size_t i = first; i < end; ++i)
    {
        const auto& h = hits[i];
        const SceneNode* node = scene.FindById(h.id);
        if (!node)
            continue;
        json row{
            {"id", h.id},
            {"name", node->Name()},
            {"path", node->Path()},
        };
        if (h.hasRayT)
            row["t_enter"] = h.sortKey;
        if (ctx.detail == AgentDetailLevel::Full && SceneSpatialIndex::IsValidBounds(h.bounds))
        {
            row["world_bounds"] = {
                {"min", {h.bounds.vMin.x, h.bounds.vMin.y, h.bounds.vMin.z}},
                {"max", {h.bounds.vMax.x, h.bounds.vMax.y, h.bounds.vMax.z}},
            };
        }
        rows.push_back(std::move(row));
    }

    json result{
        {"shape", shape},
        {"count", rows.size()},
        {"total", total},
        {"offset", offset},
        {"indexed_nodes", stats.indexedNodes},
        {"tree_height", stats.treeHeight},
        {"nodes", std::move(rows)},
    };
    std::vector<std::string> omitted;
    if (first > 0 || end < total)
        omitted.push_back("nodes.outside_page");
    if (end < total)
        result["next_offset"] = end;
    return AgentResponse::Ok(std::move(result), ctx.detail, !omitted.empty(), std::move(omitted));
}

AgentResponse QueryScene(const Scene& scene, const json& params, const AgentRequestContext& ctx)
{
    if (params.contains("count_only") && !params["count_only"].is_boolean())
        return AgentResponse::Fail("invalid_params", "count_only must be a boolean.");
    for (const auto* key : {"offset", "limit"})
    {
        if (!params.contains(key))
            continue;
        const auto& value = params[key];
        if (!value.is_number_integer() || value < 0 ||
            value.get<std::uint64_t>() > (std::numeric_limits<std::size_t>::max)())
            return AgentResponse::Fail("invalid_params", std::string(key) + " must be a nonnegative integer.");
    }
    SceneQueryFilter filter;
    std::string error;
    if (!ParseQueryFilter(params, filter, error))
        return AgentResponse::Fail("invalid_params", error);
    NodeProjection projection;
    if (params.contains("fields") && !projection.Parse(params["fields"], error))
        return AgentResponse::Fail("invalid_params", error);

    // Query once for the total, serializing only the requested window.
    const auto matches = scene.QueryNodes(filter);
    const auto total = matches.size();
    if (params.value("count_only", false))
        return AgentResponse::Ok(json{{"count", total}, {"total", total}}, ctx.detail, true, {"nodes"});
    const auto offset = params.value("offset", std::size_t{0});
    const auto limit = params.value("limit", std::size_t{0});
    const auto first = (std::min)(offset, total);
    const auto end = limit ? first + (std::min)(limit, total - first) : total;
    json nodes = json::array();
    for (std::size_t i = first; i < end; ++i)
        nodes.push_back(projection.Select(*matches[i], ctx.detail));
    json result{{"count", nodes.size()}, {"total", total}, {"offset", offset}, {"nodes", std::move(nodes)}};
    std::vector<std::string> omitted;
    if (first > 0 || end < total)
        omitted.push_back("nodes.outside_page");
    if (end < total)
        result["next_offset"] = end;
    if (!projection.paths.empty())
        omitted.push_back("nodes.unselected_fields");
    else if (ctx.detail == AgentDetailLevel::Summary)
    {
        omitted.push_back("nodes.transform");
        omitted.push_back("nodes.component_fields");
    }
    const bool truncated = !omitted.empty();
    return AgentResponse::Ok(std::move(result), ctx.detail, truncated, std::move(omitted));
}

} // namespace

SceneAgentBridge::SceneAgentBridge(Scene& scene, SceneAgentHooks hooks)
    : scene_(scene), hooks_(std::move(hooks))
{
    if (hooks_.onSceneRestored)
    {
        scene_.SetOnRestoredCallback(hooks_.onSceneRestored);
        installedRestoredCallback_ = true;
    }
}

SceneAgentBridge::~SceneAgentBridge()
{
    Detach();
    if (installedRestoredCallback_)
    {
        scene_.SetOnRestoredCallback({});
        installedRestoredCallback_ = false;
    }
}

nlohmann::json SceneAgentBridge::CaptureUndoState() const
{
    return scene_.Serialize(AgentDetailLevel::Full);
}

void SceneAgentBridge::CommitExternalEdit(json&& beforeSnapshot, std::string_view reason)
{
    PushUndoSnapshot(std::move(beforeSnapshot));
    NotifyMutated(reason);
}

void SceneAgentBridge::ResetForNewScene()
{
    undoStack_.clear();
    redoStack_.clear();
    if (diagnostics_)
        diagnostics_->Invalidate();
    NotifyMutated("scene.replace");
}

void SceneAgentBridge::NotifyExternalChange(std::string_view reason)
{
    NotifyMutated(reason);
}

void SceneAgentBridge::PushUndoSnapshot(json&& snapshot)
{
    undoStack_.push_back(std::move(snapshot));
    while (undoStack_.size() > MaxHistoryDepth)
        undoStack_.pop_front();
    redoStack_.clear();
}

void SceneAgentBridge::NotifyMutated(std::string_view reason)
{
    if (server_)
        server_->BumpRevision(reason);
    if (hooks_.onSceneMutated)
        hooks_.onSceneMutated(reason);
}

// A history entry is either a full scene document or a list of inverse property
// patches. Only use the latter for independent, reflected fields. Host-defined
// components, camera rigs and computed light directions can also change transforms
// or external state and require the normal scene restoration hooks.
static bool CaptureFields(const json& values, const json& patch, json& inverse)
{
    if (!patch.is_object() || !values.is_object())
        return false;
    inverse = json::object();
    for (auto it = patch.begin(); it != patch.end(); ++it)
    {
        const auto value = values.find(it.key());
        if (value == values.end())
            return false;
        if (it->is_object())
        {
            if (!CaptureFields(*value, *it, inverse[it.key()]))
                return false;
        }
        else
            inverse[it.key()] = *value;
    }
    return true;
}

json SceneAgentBridge::CaptureBeforeEdit(const json& edits) const
{
    json inverse = json::array();
    auto capture = [&](const json& edit) {
        if (!edit.is_object() || !edit.contains("node") ||
            (edits.is_array() && (!edit.contains("op") || edit["op"] != "set")))
            return false;
        const bool hasComps = edit.contains("components");
        const bool hasTx = edit.contains("transform");
        const bool hasName = edit.contains("name");
        const bool hasActive = edit.contains("active");
        const bool hasTags = edit.contains("tags");
        if (!hasComps && !hasTx && !hasName && !hasActive && !hasTags)
            return false;
        std::string error;
        auto* node = scene_.ResolveNode(edit["node"], error);
        if (!node)
            return false;
        if (hasTx && node->GetComponent<CameraComponent>())
            return false;
        json invEntry{{"op", "set"}, {"node", node->Id()}};
        if (hasName)
        {
            if (!edit["name"].is_string())
                return false;
            invEntry["name"] = node->Name();
        }
        if (hasActive)
        {
            if (!edit["active"].is_boolean())
                return false;
            invEntry["active"] = node->IsActive();
        }
        if (hasTags)
        {
            std::vector<std::string> parsed;
            if (!ReflectionDetail::ParseStringList(edit["tags"], parsed, error))
                return false;
            invEntry["tags"] = node->Tags();
        }
        if (hasTx)
        {
            if (!ApplyTransformPatch(*node, edit["transform"], true, error))
                return false;
            const Transform& local = node->LocalTransform();
            const Vector3f p = local.GetTranslation();
            const Quaternionf q = local.GetRotation();
            const Vector3f s = local.GetScale();
            invEntry["transform"] = {
                {"space", "local"},
                {"position", {p.x, p.y, p.z}},
                {"rotation_quat", {q.w, q.x, q.y, q.z}},
                {"scale", {s.x, s.y, s.z}},
            };
        }
        if (hasComps)
        {
            if (!edit["components"].is_object())
                return false;
            json fields = json::object();
            for (auto it = edit["components"].begin(); it != edit["components"].end(); ++it)
            {
                const auto& name = it.key();
                if (name != "Model" && name != "Environment" && name != "PostProcess" &&
                    !(name == "Light" && !it->contains("direction_to_light")))
                    return false;
                auto* component = node->GetComponentByType(name);
                if (!component || !component->ApplyPatch(*it, true, error) ||
                    !CaptureFields(component->Serialize(AgentDetailLevel::Full), *it, fields[name]) ||
                    !component->ApplyPatch(fields[name], true, error))
                    return false;
            }
            invEntry["components"] = std::move(fields);
        }
        inverse.push_back(std::move(invEntry));
        return true;
    };
    const bool simple = edits.is_array() ? std::all_of(edits.begin(), edits.end(), capture) : capture(edits);
    if (!simple)
        return scene_.Serialize(AgentDetailLevel::Full);
    return inverse;
}

bool SceneAgentBridge::RestoreEdit(const json& snapshot, std::string& error)
{
    if (!snapshot.is_array())
        return scene_.Deserialize(snapshot, error);
    // Validate the entire patch before touching any node, e.g. after an Inspector edit.
    for (const bool dryRun : {true, false})
    {
        for (const auto& edit : snapshot)
        {
            SceneNode* node = scene_.ResolveNode(edit.at("node"), error);
            if (!node)
                return false;
            if (const auto it = edit.find("transform"); it != edit.end())
            {
                if (!ApplyTransformPatch(*node, *it, dryRun, error))
                    return false;
            }
            if (const auto it = edit.find("components"); it != edit.end())
            {
                if (!ApplyComponentsPatch(*node, *it, false, dryRun, error))
                    return false;
            }
            if (!dryRun)
            {
                if (const auto it = edit.find("name"); it != edit.end())
                    node->SetName(it->get<std::string>());
                if (const auto it = edit.find("active"); it != edit.end())
                    node->SetActive(it->get<bool>());
                if (const auto it = edit.find("tags"); it != edit.end())
                {
                    std::vector<std::string> tags;
                    if (!ReflectionDetail::ParseStringList(*it, tags, error))
                        return false;
                    node->SetTags(std::move(tags));
                }
            }
        }
    }
    return true;
}

bool SceneAgentBridge::TransferHistory(std::deque<json>& from, std::deque<json>& to,
    std::string_view reason, std::string& error)
{
    if (from.empty())
    {
        error = reason == "scene.undo" ? "Undo stack is empty." : "Redo stack is empty.";
        return false;
    }
    const json& snapshot = from.back();
    json current = snapshot.is_array() ? CaptureBeforeEdit(snapshot) : scene_.Serialize(AgentDetailLevel::Full);
    const bool restoreSession = snapshot.contains("scene_context") && hooks_.captureSession && hooks_.restoreSession;
    if (restoreSession) current["scene_context"] = hooks_.captureSession();
    if (!RestoreEdit(snapshot, error))
        return false;
    if (restoreSession) hooks_.restoreSession(snapshot.at("scene_context"));
    from.pop_back();
    to.push_back(std::move(current));
    NotifyMutated(reason);
    return true;
}

bool SceneAgentBridge::Undo(std::string& error)
{
    return TransferHistory(undoStack_, redoStack_, "scene.undo", error);
}

bool SceneAgentBridge::Redo(std::string& error)
{
    return TransferHistory(redoStack_, undoStack_, "scene.redo", error);
}

bool SceneAgentBridge::ApplyTransformPatch(SceneNode& node, const json& txJson, bool dryRun, std::string& error)
{
    if (!txJson.is_object())
    {
        error = "transform must be a JSON object.";
        return false;
    }

    const std::string space = txJson.value("space", std::string("local"));
    if (space != "local" && space != "world")
    {
        error = "transform.space must be 'local' or 'world'.";
        return false;
    }

    const bool hasPos = txJson.contains("position");
    const bool hasEuler = txJson.contains("rotation_euler_deg");
    const bool hasQuat = txJson.contains("rotation_quat");
    const bool hasScale = txJson.contains("scale");
    const bool hasLookAt = txJson.contains("look_at");

    for (auto it = txJson.begin(); it != txJson.end(); ++it)
    {
        const std::string& k = it.key();
        if (k != "space" && k != "position" && k != "rotation_euler_deg" &&
            k != "rotation_quat" && k != "scale" && k != "look_at")
        {
            error = "Unknown transform field: " + k;
            return false;
        }
    }

    Vector3f pos, euler, scale, lookAtTarget;
    Quaternionf quat;
    if (hasPos && !ReflectionDetail::ParseVec3(txJson["position"], pos, std::nullopt, std::nullopt, error))
        return false;
    if (hasEuler && !ReflectionDetail::ParseVec3(txJson["rotation_euler_deg"], euler, std::nullopt, std::nullopt, error))
        return false;
    if (hasQuat && !ReflectionDetail::ParseQuat(txJson["rotation_quat"], quat, error))
        return false;
    if (hasScale && !ReflectionDetail::ParseVec3(txJson["scale"], scale, 1e-4, 1e5, error))
        return false;
    if (hasScale && node.GetComponent<PrefabInstance>() && (scale.x != scale.y || scale.y != scale.z))
    {
        error = "Prefab scale must be uniform.";
        return false;
    }
    if (hasLookAt && !ReflectionDetail::ParseVec3(txJson["look_at"], lookAtTarget, std::nullopt, std::nullopt, error))
        return false;

    if (dryRun)
        return true;

    if (space == "world")
    {
        if (hasPos)
            node.SetWorldPosition(pos);
        if (hasEuler)
        {
            Transform t;
            t.SetEulerDegrees(euler);
            node.SetWorldRotation(t.GetRotation());
        }
        if (hasQuat)
            node.SetWorldRotation(quat);
        if (hasScale)
            node.SetLocalScale(scale);
        if (hasLookAt)
            node.LookAt(lookAtTarget, Vector3f::UNIT_Z);
    }
    else
    {
        Transform local = node.LocalTransform();
        if (hasPos)
            local.SetTranslation(pos);
        if (hasEuler)
            local.SetEulerDegrees(euler);
        if (hasQuat)
            local.SetRotation(quat);
        if (hasScale)
            local.SetScale(scale);
        node.SetLocalTransform(local);
        if (hasLookAt)
            node.LookAt(lookAtTarget, Vector3f::UNIT_Z);
    }
    if (auto* cam = node.GetComponent<CameraComponent>())
    {
        if (hasLookAt)
        {
            cam->orbitTarget_ = cam->orbitGoalTarget_ = lookAtTarget;
            cam->SyncRigFromNode();
        }
        else if (hasPos || hasEuler || hasQuat)
        {
            cam->orbitTarget_ = cam->orbitGoalTarget_ =
                node.WorldPosition() + node.WorldForward() * cam->orbitDistance_;
            cam->SyncRigFromNode();
        }
    }
    return true;
}

bool SceneAgentBridge::ApplyComponentsPatch(SceneNode& node, const json& compsJson,
    bool createMissing, bool dryRun, std::string& error)
{
    if (!compsJson.is_object())
    {
        error = "components must be a JSON object mapping type name -> patch object.";
        return false;
    }

    // Validate all patches first.
    for (auto it = compsJson.begin(); it != compsJson.end(); ++it)
    {
        if (!it.value().is_object())
        {
            error = "Component patch for '" + it.key() + "' must be an object.";
            return false;
        }
        const SceneComponent* existing = node.GetComponentByType(it.key());
        if (!existing)
        {
            if (!createMissing)
            {
                error = "Component '" + it.key() + "' is not attached to node '" + node.Path() + "'.";
                return false;
            }
            const TypeDesc* desc = SceneComponentRegistry::Get().FindTypeDesc(it.key());
            if (!desc)
            {
                error = "Unknown component type '" + it.key() + "'.";
                return false;
            }
            // Validate against a temporary component instance via virtual ApplyPatch
            // so custom JSON properties (e.g. LODGroup.entries) are accepted consistently.
            auto temp = SceneComponentRegistry::Get().Create(it.key());
            if (!temp || !temp->ApplyPatch(it.value(), true, error))
                return false;
        }
        else
        {
            if (!const_cast<SceneComponent*>(existing)->ApplyPatch(it.value(), true, error))
                return false;
        }
        if (it.key() == "ParticleEffect")
        {
            const auto* current = node.GetComponent<ParticleEffectComponent>();
            const auto name = it->value("effect", current ? current->effect_ : std::string{});
            const bool same = current && name == current->effect_;
            if (!scene_.ProceduralAssets().CheckEffect(name,
                it->value("solo", same ? current->solo_ : std::string{}),
                it->value("mute", same ? current->mute_ : std::string{}), error))
                return false;
        }
    }

    if (dryRun)
        return true;

    for (auto it = compsJson.begin(); it != compsJson.end(); ++it)
    {
        SceneComponent* comp = node.GetComponentByType(it.key());
        if (!comp)
        {
            comp = node.AddComponentByType(it.key(), error);
            if (!comp)
                return false;
        }
        if (!comp->ApplyPatch(it.value(), false, error))
            return false;
        if (it.key() == "Model" && !CheckModelInputs(*node.GetComponent<ModelComponent>(), scene_.ProceduralAssets(), error))
            return false;
    }
    return true;
}

SceneNode* SceneAgentBridge::ResolveNodeOrRef(const json& token,
    const std::unordered_map<std::string, NodeId>& refs, std::string& error)
{
    auto editable = [&](SceneNode* node) -> SceneNode*
    {
        if (node && node->IsPrefabDerived())
        {
            error = "Edit the prefab root with set_prefab_params.";
            return nullptr;
        }
        return node;
    };
    if (token.is_string())
    {
        const std::string& s = token.get_ref<const std::string&>();
        if (!s.empty() && s.front() == '$')
        {
            // Exact names take precedence because earlier batches allowed '/' in a ref.
            auto it = refs.find(s.substr(1));
            auto slash = std::string::npos;
            if (it == refs.end())
            {
                slash = s.find('/');
                if (slash != std::string::npos)
                    it = refs.find(s.substr(1, slash - 1));
            }
            if (it == refs.end())
            {
                error = "Unknown batch node reference: " + s;
                return nullptr;
            }
            SceneNode* found = scene_.FindById(it->second);
            if (!found)
            {
                error = "Referenced node no longer exists: " + s;
                return nullptr;
            }
            while (slash != std::string::npos)
            {
                const auto start = slash + 1;
                slash = s.find('/', start);
                const auto segment = std::string_view(s).substr(start, slash - start);
                if (segment.empty() || segment == "." || segment == "..")
                {
                    error = "Invalid child path in batch reference: " + s;
                    return nullptr;
                }
                SceneNode* match = nullptr;
                for (SceneNode* child : found->Children())
                {
                    if (!child || child->Name() != segment)
                        continue;
                    if (match)
                    {
                        error = "Ambiguous child in batch reference: " + s;
                        return nullptr;
                    }
                    match = child;
                }
                if (!match)
                {
                    error = "Child not found in batch reference: " + s;
                    return nullptr;
                }
                found = match;
            }
            return editable(found);
        }
    }
    return editable(scene_.ResolveNode(token, error));
}

namespace
{
// Validate even unplaced recipes. Live roots with overrides are checked separately in the
// same scene transaction. Shared children reached over multiple edges rebuild only once.
bool RelinkPrefabs(Scene& scene, const std::set<std::string>& affected, std::string& error)
{
    if (affected.empty())
        return true;
    auto unchecked = affected;
    for (auto* instance : scene.FindComponents<PrefabInstance>(false))
    {
        if (!affected.count(instance->asset))
            continue;
        if (!instance->Rebuild(error))
            return false;
        if (instance->params.empty() && instance->angles.empty() && !instance->seed)
            unchecked.erase(instance->asset);
    }
    for (const auto& name : unchecked)
    {
        PrefabInstance defaults;
        defaults.asset = name;
        PrefabAssembly plan;
        if (!defaults.Compile(scene.ProceduralAssets(), plan, error))
            return false;
    }
    return true;
}

// Consecutive definitions form one link unit. A later scene op always sees the linked result.
bool LinkPrefabRun(Scene& scene, const json& ops, size_t& index, bool compact, json& results, std::string& error)
{
    auto& library = scene.ProceduralAssets();
    auto definitions = json::object();
    size_t end = index;
    while (end < ops.size() && ops[end].is_object() && ops[end].contains("op") && ops[end]["op"] == "define_prefab")
    {
        const auto& op = ops[end];
        if (op.contains("dry_run") || op.contains("ref") || !op.contains("name") || !op.at("name").is_string() ||
            !op.contains("definition"))
        {
            error = "define_prefab requires name and definition without dry_run or ref.";
            index = end;
            return false;
        }
        const auto name = op.at("name").get<std::string>();
        if (definitions.contains(name))
        {
            error = "Duplicate prefab in definition block: " + name;
            index = end;
            return false;
        }
        definitions[name] = op.at("definition");
        ++end;
    }
    std::set<std::string> affected;
    for (auto it = definitions.begin(); it != definitions.end(); ++it)
    {
        const auto* previous = library.FindPrefab(it.key());
        if (previous && *previous == it.value())
            continue;
        const auto roots = library.AffectedPrefabs({AssetDependencyKind::Prefab, it.key()});
        affected.insert(roots.begin(), roots.end());
    }
    if (!library.DefinePrefabs(definitions, error) || !RelinkPrefabs(scene, affected, error))
        return false;
    if (!compact)
        for (auto i = index; i < end; ++i)
            results.push_back({{"op", "define_prefab"}, {"asset", ops[i].at("name")}});
    index = end - 1;
    return true;
}
} // namespace

bool SceneAgentBridge::ExecuteBatchOp(const json& op, std::unordered_map<std::string, NodeId>& refs,
    json& outOpResult, std::string& error)
{
    if (!op.is_object() || !op.contains("op") || !op["op"].is_string())
    {
        error = "Batch op must be an object with string field 'op'.";
        return false;
    }
    const std::string& kind = op["op"].get_ref<const std::string&>();
    if (const auto it = op.find("ref"); it != op.end())
    {
        if (kind != "create_node" && kind != "duplicate_node" && kind != "spawn_primitive" &&
            kind != "spawn_procedural" && kind != "spawn_prefab" && kind != "extract_prefab" && kind != "load_model")
        {
            error = "'ref' is only supported when creating or loading a node.";
            return false;
        }
        if (!it->is_string() || it->get_ref<const std::string&>().empty())
        {
            error = "ref must be a non-empty string.";
            return false;
        }
        const auto& ref = it->get_ref<const std::string&>();
        if (ref.front() == '$' || refs.count(ref))
        {
            error = "Expected a unique ref without the '$' prefix, got: " + ref;
            return false;
        }
    }
    for (const auto* field : {"active", "force", "keep_world_transform"})
    {
        if (op.contains(field) && !op[field].is_boolean())
        {
            error = std::string(field) + " must be a boolean.";
            return false;
        }
    }
    for (const auto* field : {"name", "primitive"})
    {
        if (op.contains(field) && !op[field].is_string())
        {
            error = std::string(field) + " must be a string.";
            return false;
        }
    }

    if ((kind == "add_component" || kind == "remove_component") && op.value("type", "") == "Motion")
    {
        error = "Use bind_motion or unbind_motion.";
        return false;
    }
    if ((kind == "add_component" || kind == "remove_component") && op.value("type", "") == "PrefabInstance")
    {
        error = "Use spawn_prefab or delete the prefab root.";
        return false;
    }
    if (kind == "create_node")
    {
        for (const auto* shorthand : {"mesh", "mesh_params", "material", "material_overrides", "primitive",
            "segments", "size", "pivot", "base_color", "metallic", "roughness", "emissive"})
        {
            if (op.contains(shorthand))
            {
                error = std::string("Native create_node expects components.Model. Expand '") + shorthand +
                    "' via the SDK/CLI before sending.";
                return false;
            }
        }
        json transform = op.value("transform", json::object());
        for (const auto* key : {"position", "rotation_euler_deg", "rotation_quat", "scale"})
        {
            if (!op.contains(key)) continue;
            if (!transform.is_object() || transform.contains(key))
            {
                error = std::string("Invalid or duplicate transform field: ") + key;
                return false;
            }
            transform[key] = op.at(key);
        }
        SceneNode* parent = &scene_.Root();
        if (op.contains("parent") && !op["parent"].is_null())
        {
            parent = ResolveNodeOrRef(op["parent"], refs, error);
            if (!parent)
                return false;
        }
        const std::string name = op.value("name", std::string("Node"));
        SceneNodeFlags flags = SceneNodeFlags::None;
        if (op.contains("flags") && !ParseNodeFlags(op["flags"], flags, error))
            return false;

        SceneNode& node = scene_.CreateNode(name, parent, flags);
        if (op.contains("active") && op["active"].is_boolean())
            node.SetActive(op["active"].get<bool>());
        if (op.contains("tags"))
        {
            std::vector<std::string> tags;
            if (!ReflectionDetail::ParseStringList(op["tags"], tags, error))
                return false;
            node.SetTags(std::move(tags));
        }
        if ((op.contains("transform") || !transform.empty()) && !ApplyTransformPatch(node, transform, false, error))
            return false;
        if (op.contains("components") && !ApplyComponentsPatch(node, op["components"], true, false, error))
            return false;
        if (const auto it = op.find("ref"); it != op.end() && it->is_string())
            refs[it->get<std::string>()] = node.Id();
        outOpResult = json{{"op", kind}, {"id", node.Id()}, {"path", node.Path()}};
        return true;
    }
    if (kind == "spawn_primitive")
    {
        SceneNode* parent = &scene_.Root();
        if (op.contains("parent") && !op["parent"].is_null())
        {
            parent = ResolveNodeOrRef(op["parent"], refs, error);
            if (!parent)
                return false;
        }
        const std::string primName = op.value("primitive", std::string("box"));
        std::int64_t primVal = 0;
        if (!GetPrimitiveKindEnum().ValueOf(primName, primVal))
        {
            error = "Unknown primitive kind: " + primName;
            return false;
        }
        const std::string name = op.value("name", primName);
        SceneNode& node = scene_.CreateNode(name, parent);
        auto& model = node.AddComponent<ModelComponent>();
        model.source_ = ModelSource::Primitive;
        model.primitiveKind_ = static_cast<PrimitiveKind>(primVal);
        model.overrideMaterial_ = true;
        if (op.contains("size") && !ReflectionDetail::ParseVec3(op["size"], model.primitiveSize_, 0.001, 10000.0, error))
            return false;
        if (op.contains("segments"))
        {
            std::uint64_t seg = 24;
            if (!ReflectionDetail::ParseUInt64(op["segments"], seg, 3.0, 128.0, error))
                return false;
            model.primitiveSegments_ = static_cast<unsigned>(seg);
        }
        if (op.contains("base_color") && !ReflectionDetail::ParseVec4(op["base_color"], model.baseColor_, 0.0, 1.0, error))
            return false;
        if (op.contains("metallic"))
        {
            double m = 0.0;
            if (!ReflectionDetail::ParseDouble(op["metallic"], m, 0.0, 1.0, error))
                return false;
            model.metallic_ = static_cast<float>(m);
        }
        if (op.contains("roughness"))
        {
            double r = 0.5;
            if (!ReflectionDetail::ParseDouble(op["roughness"], r, 0.04, 1.0, error))
                return false;
            model.roughness_ = static_cast<float>(r);
        }
        if (op.contains("emissive") && !ReflectionDetail::ParseVec3(op["emissive"], model.emissive_, 0.0, std::nullopt, error))
            return false;
        model.MarkGeometryDirty();

        Transform local = node.LocalTransform();
        if (op.contains("position"))
        {
            Vector3f p;
            if (!ReflectionDetail::ParseVec3(op["position"], p, std::nullopt, std::nullopt, error))
                return false;
            local.SetTranslation(p);
        }
        if (op.contains("rotation_euler_deg"))
        {
            Vector3f e;
            if (!ReflectionDetail::ParseVec3(op["rotation_euler_deg"], e, std::nullopt, std::nullopt, error))
                return false;
            local.SetEulerDegrees(e);
        }
        if (op.contains("scale"))
        {
            Vector3f s;
            if (!ReflectionDetail::ParseVec3(op["scale"], s, 1e-4, 1e5, error))
                return false;
            local.SetScale(s);
        }
        node.SetLocalTransform(local);

        if (const auto it = op.find("ref"); it != op.end() && it->is_string())
            refs[it->get<std::string>()] = node.Id();
        outOpResult = json{{"op", kind}, {"id", node.Id()}, {"path", node.Path()}};
        return true;
    }
    if (kind == "define_effect")
    {
        if (!op.contains("name") || !op.contains("definition"))
        {
            error = "define_effect requires name and definition.";
            return false;
        }
        const auto& name = op.at("name").get_ref<const std::string&>();
        auto& library = scene_.ProceduralAssets();
        if (!library.DefineEffect(name, op.at("definition"), error))
            return false;
        auto instances = json::array();
        if (const auto* ids = scene_.ComponentNodes("ParticleEffect"))
        {
            for (const auto id : *ids)
            {
                const auto* node = scene_.FindById(id);
                const auto* effect = node ? node->GetComponent<ParticleEffectComponent>() : nullptr;
                if (!effect || effect->effect_ != name)
                    continue;
                if (!library.CheckEffect(name, effect->solo_, effect->mute_, error))
                {
                    error = node->Path() + ": " + error + " Clear isolation before replacing layers.";
                    return false;
                }
                instances.push_back(id);
            }
        }
        const auto* asset = library.FindEffect(name);
        outOpResult = {{"op", kind}, {"name", name}, {"revision", asset->revision},
            {"peak_candidates", asset->peakCandidates}, {"instances", std::move(instances)}};
        return true;
    }
    if (kind == "define_material")
    {
        std::string name;
        if (!op.contains("name") || !op["name"].is_string())
        {
            error = "define_material requires string 'name'.";
            return false;
        }
        name = op["name"].get<std::string>();
        if (!op.contains("material") || !op["material"].is_object())
        {
            error = "define_material requires object 'material'.";
            return false;
        }
        auto& library = scene_.ProceduralAssets();
        const auto before = library.Revision();
        if (!library.DefineMaterial(name, op["material"], error))
            return false;
        if (before != library.Revision())
        {
            for (const auto* model : scene_.FindComponents<ModelComponent>(false))
                if (!CheckModelInputs(*model, library, error))
                    return false;
            for (const auto& root : library.AffectedPrefabs({AssetDependencyKind::Material, name}))
            {
                PrefabInstance defaults;
                defaults.asset = root;
                PrefabAssembly plan;
                if (!defaults.Compile(library, plan, error))
                    return false;
            }
        }
        outOpResult = json{{"op", kind}, {"name", name}, {"kind", "material"}};
        return true;
    }
    if (kind == "define_mesh")
    {
        if (!op.contains("name") || !op["name"].is_string())
        {
            error = "define_mesh requires string 'name'.";
            return false;
        }
        const std::string name = op["name"].get<std::string>();
        json graphDoc;
        json matsDoc = op.contains("materials") ? op["materials"] : json::object();
        if (op.contains("file") && op["file"].is_string())
        {
            std::ifstream in(std::filesystem::u8path(op["file"].get<std::string>()), std::ios::binary);
            if (!in)
            {
                error = "define_mesh: cannot open file '" + op["file"].get<std::string>() + "'.";
                return false;
            }
            std::ostringstream ss; ss << in.rdbuf();
            const json loaded = json::parse(ss.str());
            graphDoc = loaded.contains("mesh_graph") ? loaded["mesh_graph"] : loaded;
            if (matsDoc.empty() && loaded.contains("materials") && loaded["materials"].is_object())
                matsDoc = loaded["materials"];
        }
        else if (op.contains("mesh_graph") && op["mesh_graph"].is_object())
        {
            graphDoc = op["mesh_graph"];
        }
        else
        {
            error = "define_mesh requires 'mesh_graph' object or 'file' path.";
            return false;
        }
        MeshGen::MeshGraph graph;
        if (!MeshGen::MeshGraph::FromJson(graphDoc, graph, error))
            return false;
        auto& library = scene_.ProceduralAssets();
        const auto before = library.Revision();
        if (!library.DefineMesh(name, graphDoc, matsDoc, error))
            return false;
        if (before != library.Revision())
        {
            if (!RelinkPrefabs(scene_, library.AffectedPrefabs({AssetDependencyKind::Mesh, name}), error))
                return false;
            for (auto* model : scene_.FindComponents<ModelComponent>(false))
            {
                if (model->prefabGeometry_ || model->source_ != ModelSource::Procedural || model->proceduralAsset_ != name)
                    continue;
                if (!CheckModelInputs(*model, library, error))
                    return false;
                model->MarkGeometryDirty();
            }
        }
        outOpResult = json{{"op", kind}, {"name", name}, {"kind", "mesh"}};
        return true;
    }
    if (kind == "define_motion")
    {
        const auto name = op.at("name").get<std::string>();
        if (!Motion::Define(scene_, name, op.at("definition"), error)) return false;
        outOpResult = {{"op",kind},{"name",name}};
        return true;
    }
    if (kind == "bind_motion" || kind == "set_motion_controls" || kind == "unbind_motion")
    {
        auto* root = ResolveNodeOrRef(op.at("node"), refs, error);
        if (!root) return false;
        if (kind == "bind_motion")
        {
            if (!Motion::Bind(*root, op.at("motion").get<std::string>(), op.value("values",json::object()),error))
                return false;
        }
        else if (kind == "unbind_motion")
        {
            if (!root->RemoveComponent<Motion::Binding>()) {error="No motion binding";return false;}
            if (auto* prefab = root->GetComponent<PrefabInstance>(); prefab && !prefab->Rebuild(error)) return false;
        }
        else if (!Motion::SetControls(*root,op.at("values"),error))
            return false;
        outOpResult={{"op",kind},{"id",root->Id()}};
        if (auto* b=root->GetComponent<Motion::Binding>()) outOpResult["instance_id"]=b->identity;
        return true;
    }
    if (kind == "set_prefab_params" || kind == "extract_prefab")
    {
        auto* node = ResolveNodeOrRef(op.at("node"), refs, error);
        if (!node)
            return false;
        auto* component = node->GetComponent<PrefabInstance>();
        if (!component)
        {
            error = "Expected a prefab root.";
            return false;
        }
        if (Motion::Conflicts(*node,op,error)) return false;
        if (kind == "extract_prefab")
        {
            const auto& index = op.at("index");
            if (!index.is_number_integer() || index < 0 || index >= InstanceComponent::kMaxInstances)
            {
                error = "Invalid prefab instance index.";
                return false;
            }
            auto* result = component->Extract(index.get<std::uint32_t>(), op.at("name").get<std::string>(), error);
            if (!result)
                return false;
            if (op.contains("ref"))
                refs[op.at("ref").get<std::string>()] = result->Id();
            outOpResult = {{"op", kind}, {"id", result->Id()}, {"path", result->Path()}};
            return true;
        }
        if (!component->excluded.empty() && op.contains("instances"))
        {
            error = "Cannot replace distribution with detached placements.";
            return false;
        }
        auto next = component->Serialize(AgentDetailLevel::Full);
        for (const auto* field : {"params", "angles", "offsets"})
        {
            if (!op.contains(field))
                continue;
            if (!op[field].is_object())
            {
                error = "Expected an object for prefab changes.";
                return false;
            }
            next[field].update(op[field]);
        }
        for (const auto* field : {"seed", "instances", "forced_lod", "variant"})
            if (op.contains(field))
                next[field] = op[field];
        if (!component->Deserialize(next, error) || !component->Rebuild(error))
            return false;
        if (node->GetComponent<Motion::Binding>() && !Motion::ValidateScene(scene_, error))
            return false;
        outOpResult = {{"op", kind}, {"id", node->Id()}};
        return true;
    }
    if (kind == "spawn_prefab" || kind == "spawn_procedural")
    {
        if (!op.contains("asset") || !op["asset"].is_string())
        {
            error = kind + " requires string 'asset'.";
            return false;
        }
        SceneNode* parent = &scene_.Root();
        if (op.contains("parent") && !op["parent"].is_null())
        {
            parent = ResolveNodeOrRef(op["parent"], refs, error);
            if (!parent)
                return false;
        }
        const std::string asset = op["asset"].get<std::string>();
        const std::string name = op.value("name", asset);
        SceneNode& node = scene_.CreateNode(name, parent);
        if (kind == "spawn_prefab")
        {
            auto& instance = node.AddComponent<PrefabInstance>();
            if (!instance.Deserialize(op, error) || !instance.Rebuild(error))
                return false;
        }
        else
        {
            auto& model = node.AddComponent<ModelComponent>();
            model.source_ = ModelSource::Procedural;
            model.proceduralAsset_ = asset;
            model.overrideMaterial_ = false;
            if (op.contains("params") && op["params"].is_object())
                model.proceduralParams_ = op["params"];
            if (op.contains("material") && op["material"].is_string())
                model.proceduralMaterial_ = op["material"].get<std::string>();
            if (op.contains("material_overrides") && op["material_overrides"].is_object())
                model.proceduralMaterialOverrides_ = op["material_overrides"];
            if (!CheckModelInputs(model, scene_.ProceduralAssets(), error))
                return false;
            model.MarkGeometryDirty();
        }

        Transform local = node.LocalTransform();
        if (op.contains("position"))
        {
            Vector3f p;
            if (!ReflectionDetail::ParseVec3(op["position"], p, std::nullopt, std::nullopt, error))
                return false;
            local.SetTranslation(p);
        }
        if (op.contains("rotation_euler_deg"))
        {
            Vector3f e;
            if (!ReflectionDetail::ParseVec3(op["rotation_euler_deg"], e, std::nullopt, std::nullopt, error))
                return false;
            local.SetEulerDegrees(e);
        }
        if (op.contains("scale"))
        {
            Vector3f s;
            if (!ReflectionDetail::ParseVec3(op["scale"], s, 1e-4, 1e5, error))
                return false;
            if (kind == "spawn_prefab" && (s.x != s.y || s.y != s.z))
            {
                error = "Prefab scale must be uniform.";
                return false;
            }
            local.SetScale(s);
        }
        node.SetLocalTransform(local);
        if (const auto it = op.find("ref"); it != op.end() && it->is_string())
            refs[it->get<std::string>()] = node.Id();
        outOpResult = json{{"op", kind}, {"id", node.Id()}, {"path", node.Path()}, {"asset", asset}};
        return true;
    }
    if (kind == "delete_node")
    {
        if (!op.contains("node"))
        {
            error = "delete_node requires 'node'.";
            return false;
        }
        SceneNode* node = ResolveNodeOrRef(op["node"], refs, error);
        if (!node)
            return false;
        const NodeId id = node->Id();
        if (!scene_.DeleteNode(id, op.value("force", false), error))
            return false;
        outOpResult = json{{"op", kind}, {"id", id}};
        return true;
    }
    if (kind == "reparent_node" || kind == "reparent")
    {
        if (!op.contains("node") || !op.contains("parent"))
        {
            error = "reparent_node requires 'node' and 'parent'.";
            return false;
        }
        SceneNode* node = ResolveNodeOrRef(op["node"], refs, error);
        SceneNode* parent = node ? ResolveNodeOrRef(op["parent"], refs, error) : nullptr;
        if (!node || !parent)
            return false;
        if (!scene_.ReparentNode(node->Id(), parent->Id(), op.value("keep_world_transform", true), error))
            return false;
        outOpResult = json{{"op", kind}, {"id", node->Id()}, {"path", node->Path()}};
        return true;
    }
    if (kind == "add_component")
    {
        if (!op.contains("node") || !op.contains("type") || !op["type"].is_string())
        {
            error = "add_component requires 'node' and string 'type'.";
            return false;
        }
        SceneNode* node = ResolveNodeOrRef(op["node"], refs, error);
        if (!node)
            return false;
        SceneComponent* comp = node->AddComponentByType(op["type"].get_ref<const std::string&>(), error);
        if (!comp)
            return false;
        if (op.contains("props") && !comp->ApplyPatch(op["props"], false, error))
            return false;
        if (comp->TypeName() == std::string_view("Model") &&
            !CheckModelInputs(*node->GetComponent<ModelComponent>(), scene_.ProceduralAssets(), error))
            return false;
        if (comp->TypeName() == std::string_view("ParticleEffect"))
        {
            const auto& effect = *node->GetComponent<ParticleEffectComponent>();
            if (!scene_.ProceduralAssets().CheckEffect(effect.effect_, effect.solo_, effect.mute_, error))
                return false;
        }
        outOpResult = json{{"op", kind}, {"id", node->Id()}, {"type", std::string(comp->TypeName())}};
        return true;
    }
    if (kind == "remove_component")
    {
        if (!op.contains("node") || !op.contains("type") || !op["type"].is_string())
        {
            error = "remove_component requires 'node' and string 'type'.";
            return false;
        }
        SceneNode* node = ResolveNodeOrRef(op["node"], refs, error);
        if (!node)
            return false;
        if (!node->RemoveComponentByType(op["type"].get_ref<const std::string&>()))
        {
            error = "Component not found on node.";
            return false;
        }
        outOpResult = json{{"op", kind}, {"id", node->Id()}};
        return true;
    }
    if (kind == "set" || kind == "duplicate_node")
    {
        if (kind == "set" && !op.contains("name") && !op.contains("tags") && !op.contains("active") &&
            !op.contains("components") && !op.contains("transform"))
        {
            error = "set requires at least one node property, transform or component patch.";
            return false;
        }
        if (!op.contains("node"))
        {
            error = kind + " requires 'node'.";
            return false;
        }
        SceneNode* node = ResolveNodeOrRef(op["node"], refs, error);
        if (!node)
            return false;
        if (kind == "duplicate_node")
        {
            SceneNode* parent = nullptr;
            if (op.contains("parent") && !op["parent"].is_null())
            {
                parent = ResolveNodeOrRef(op["parent"], refs, error);
                if (!parent)
                    return false;
            }
            node = scene_.DuplicateNode(node->Id(), parent, error);
            if (!node)
                return false;
            if (const auto it = op.find("ref"); it != op.end())
                refs.emplace(it->get<std::string>(), node->Id());
        }
        if (const auto it = op.find("name"); it != op.end())
            node->SetName(it->get<std::string>());
        if (const auto it = op.find("active"); it != op.end())
            node->SetActive(it->get<bool>());
        if (const auto it = op.find("tags"); it != op.end())
        {
            std::vector<std::string> tags;
            if (!ReflectionDetail::ParseStringList(*it, tags, error))
                return false;
            node->SetTags(std::move(tags));
        }
        if (const auto it = op.find("transform"); it != op.end())
        {
            if (!ApplyTransformPatch(*node, *it, false, error))
                return false;
        }
        if (const auto it = op.find("components"); it != op.end())
        {
            if (!ApplyComponentsPatch(*node, *it, false, false, error))
                return false;
        }
        outOpResult = json{{"op", kind}, {"id", node->Id()}, {"path", node->Path()}};
        return true;
    }
    if (kind == "load_model")
    {
        if (!op.contains("path") || !op["path"].is_string())
        {
            error = "load_model requires string 'path'.";
            return false;
        }
        const std::string pathStr = op["path"].get<std::string>();
        const bool isAssetUri = pathStr.rfind("asset://", 0) == 0;
        const bool isCatalogId = !isAssetUri && AssetCatalog::Global().FindById(pathStr) != nullptr;
        std::filesystem::path path;
        bool isCatalogAsset = isAssetUri || isCatalogId;
        std::string defaultName;
        if (isAssetUri)
        {
            std::string trimmed = pathStr.substr(8);
            const auto slash = trimmed.find_last_of('/');
            defaultName = (slash == std::string::npos) ? trimmed : trimmed.substr(slash + 1);
            if (defaultName.empty())
                defaultName = "Asset";
        }
        else if (isCatalogId)
        {
            defaultName = pathStr;
        }
        else
        {
            path = std::filesystem::absolute(std::filesystem::u8path(pathStr));
            std::string filename = path.filename().u8string();
            std::transform(filename.begin(), filename.end(), filename.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::error_code ec;
            if (filename == "asset.json")
            {
                isCatalogAsset = true;
                defaultName = path.parent_path().filename().u8string();
                if (defaultName.empty())
                    defaultName = "Asset";
            }
            else if (std::filesystem::is_directory(path, ec) &&
                std::filesystem::is_regular_file(path / "asset.json", ec))
            {
                isCatalogAsset = true;
                defaultName = path.filename().u8string();
                if (defaultName.empty())
                    defaultName = "Asset";
            }
            else
            {
                defaultName = path.stem().u8string();
            }
        }

        SceneNode* node = nullptr;
        if (op.contains("node"))
        {
            node = ResolveNodeOrRef(op["node"], refs, error);
            if (!node)
                return false;
        }
        else
        {
            SceneNode* parent = &scene_.Root();
            if (op.contains("parent") && !op["parent"].is_null())
            {
                parent = ResolveNodeOrRef(op["parent"], refs, error);
                if (!parent)
                    return false;
            }
            node = &scene_.CreateNode(op.value("name", defaultName), parent);
        }
        if (isCatalogAsset)
        {
            auto& model = node->AddComponent<ModelComponent>();
            model.source_ = ModelSource::CatalogAsset;
            model.assetPath_ = isAssetUri ? pathStr : (isCatalogId ? ("asset://" + pathStr) : path.u8string());
            model.MarkGeometryDirty();
        }
        else
        {
            const std::string ext = LowerExt(path);
            if (ext != ".gltf" && ext != ".glb" && hooks_.onLoadCustomModel)
            {
                if (!hooks_.onLoadCustomModel(*node, path, error))
                    return false;
            }
            else
            {
                auto& model = node->AddComponent<ModelComponent>();
                model.source_ = ModelSource::GltfStatic;
                model.assetPath_ = path.u8string();
                model.MarkGeometryDirty();
            }
        }
        if (const auto it = op.find("ref"); it != op.end() && it->is_string())
            refs[it->get<std::string>()] = node->Id();
        outOpResult = json{{"op", kind}, {"id", node->Id()}, {"path", node->Path()}};
        return true;
    }

    if (kind == "set_where")
    {
        if (!op.contains("where") || !op["where"].is_object())
        {
            error = "set_where requires object 'where'.";
            return false;
        }
        if (!op.contains("active") && !op.contains("tags") && !op.contains("transform") && !op.contains("components"))
        {
            error = "set_where requires at least one of active, tags, transform, or components.";
            return false;
        }
        if (op.contains("create_missing_components") && !op["create_missing_components"].is_boolean())
        {
            error = "create_missing_components must be a boolean.";
            return false;
        }
        SceneQueryFilter filter;
        if (!ParseQueryFilter(op["where"], filter, error))
            return false;
        const bool createMissing = op.value("create_missing_components", false);
        const auto matches = scene_.QueryNodes(filter);
        json updatedIds = json::array();
        for (SceneNode* node : matches)
        {
            if (!node || node->IsPrefabDerived() || node->Id() == scene_.Root().Id())
                continue;
            if (const auto it = op.find("active"); it != op.end())
                node->SetActive(it->get<bool>());
            if (const auto it = op.find("tags"); it != op.end())
            {
                std::vector<std::string> tags;
                if (!ReflectionDetail::ParseStringList(*it, tags, error))
                    return false;
                node->SetTags(std::move(tags));
            }
            if (const auto it = op.find("transform"); it != op.end())
            {
                if (!ApplyTransformPatch(*node, *it, false, error))
                    return false;
            }
            if (const auto it = op.find("components"); it != op.end())
            {
                if (!ApplyComponentsPatch(*node, *it, createMissing, false, error))
                    return false;
            }
            updatedIds.push_back(node->Id());
        }
        outOpResult = json{{"op", kind}, {"matched", updatedIds.size()}, {"updated_ids", std::move(updatedIds)}};
        return true;
    }
    if (kind == "delete_where")
    {
        if (!op.contains("where") || !op["where"].is_object())
        {
            error = "delete_where requires object 'where'.";
            return false;
        }
        SceneQueryFilter filter;
        if (!ParseQueryFilter(op["where"], filter, error))
            return false;
        const bool force = op.value("force", false);
        const auto matches = scene_.QueryNodes(filter);
        std::vector<NodeId> candidateIds;
        candidateIds.reserve(matches.size());
        for (const SceneNode* node : matches)
        {
            if (node && !node->IsPrefabDerived() && node->Id() != scene_.Root().Id())
                candidateIds.push_back(node->Id());
        }
        json deletedIds = json::array();
        for (NodeId id : candidateIds)
        {
            if (!scene_.FindById(id))
                continue;
            if (!scene_.DeleteNode(id, force, error))
                return false;
            deletedIds.push_back(id);
        }
        outOpResult = json{{"op", kind}, {"deleted_count", deletedIds.size()}, {"deleted_ids", std::move(deletedIds)}};
        return true;
    }
    error = "Unsupported batch op: " + kind;
    return false;
}

json SceneAgentBridge::BuildInspectValue(AgentDetailLevel detail, std::string_view subPath) const
{
    const auto rootField = subPath.substr(0, subPath.find_first_of("./"));
    const bool wantNodes = rootField.empty() || rootField == "by_name";
    const bool wantCamera = rootField.empty() || rootField == "primary_camera";
    const auto first = subPath.find_first_not_of("./", rootField.size());
    const auto name = first == std::string_view::npos ? std::string_view{} :
        subPath.substr(first, subPath.find_first_of("./", first) - first);

    json byName = json::object();
    auto addNode = [&](const SceneNode& node) {
        const Vector3f wp = node.WorldPosition();
        json comps = json::object();
        for (const auto& c : node.Components())
        {
            if (c)
                comps[std::string(c->TypeName())] = c->Serialize(detail);
        }
        byName[node.Name()] = json{
            {"id", node.Id()},
            {"path", node.Path()},
            {"active", node.IsActive()},
            {"world_position", json::array({wp.x, wp.y, wp.z})},
            {"components", std::move(comps)},
        };
    };

    std::string primaryCamPath;
    if (wantNodes || wantCamera)
    {
        const SceneNode* match = nullptr;
        scene_.VisitPreOrder([&](const SceneNode& node) {
            if (node.Id() == scene_.Root().Id())
                return;
            if (wantCamera && primaryCamPath.empty())
            {
                if (const auto* cam = node.GetComponent<CameraComponent>(); cam && cam->isPrimary_)
                    primaryCamPath = node.Path();
            }
            if (wantNodes)
            {
                if (name.empty())
                    addNode(node);
                else if (node.Name() == name)
                    match = &node; // by_name historically keeps the last node with that name.
            }
        });
        if (match)
            addNode(*match);
    }

    return json{
        {"revision", scene_.Revision()},
        {"node_count", scene_.NodeCount()},
        {"primary_camera", primaryCamPath.empty() ? json(nullptr) : json(primaryCamPath)},
        {"undo_depth", undoStack_.size()},
        {"redo_depth", redoStack_.size()},
        {"by_name", std::move(byName)},
    };
}

void SceneAgentBridge::Attach(AgentServer& server)
{
    Detach();
    server_ = &server;
    diagnostics_ = std::make_unique<SceneDiagnostics>(server, scene_, registeredCommands_);

    auto registerCmd = [&](AgentCommandSpec spec, AgentCommandHandler handler) {
        registeredCommands_.push_back(spec.name);
        server.RegisterCommand(std::move(spec), std::move(handler));
    };

    registerCmd(
        AgentCommandSpec{"vfx.schema", "vfx", "Describe effect layers, units, limits and a runnable definition.",
            R"({"type":"object","properties":{"module":{"type":"string"}}})"_schema,
            AgentPermission::ReadOnly, true},
        [](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            auto result = ParticleEffectSchema();
            if (params.contains("module"))
            {
                if (!params["module"].is_string())
                    return AgentResponse::Fail("invalid_params", "module must be a string.");
                const auto module = params["module"].get<std::string>();
                if (!result.at("modules").contains(module))
                    return AgentResponse::Fail("not_found", "Unknown vfx module: " + module);
                return AgentResponse::Ok({{"module", module}, {"fields", result.at("modules").at(module)},
                    {"example", result.at("example")}}, ctx.detail);
            }
            if (ctx.detail == AgentDetailLevel::Summary)
            {
                result.erase("modules");
                return AgentResponse::Ok(std::move(result), ctx.detail, true, {"modules"});
            }
            return AgentResponse::Ok(std::move(result), ctx.detail);
        });
    registerCmd(
        AgentCommandSpec{"vfx.validate", "vfx", "Compile a particle effect on CPU without modifying the scene.",
            R"({"type":"object","properties":{"definition":{"type":"object"}},"required":["definition"]})"_schema,
            AgentPermission::ReadOnly, true},
        [](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            if (!params.contains("definition"))
                return AgentResponse::Fail("invalid_params", "Expected an effect definition.");
            ParticleEffectAsset compiled;
            std::string err;
            if (!CompileParticleEffect(params.at("definition"), compiled, err))
                return AgentResponse::Fail("validation_failed", err, "Check vfx.schema for field limits.",
                    {{"valid", false}, {"path", err.substr(0, err.find(':'))}});
            json dependencies = json::array(), layers = json::array();
            for (const auto& layer : compiled.layers)
            {
                layers.push_back(layer.id);
                if (!layer.mask.empty())
                {
                    const char* kind = layer.mask.contains("file") ? "file" :
                        layer.mask.contains("recipe") ? "recipe" : "graph";
                    json dep = {{"layer", layer.id}, {"kind", kind},
                        {"requires_runtime_resolution", !layer.mask.contains("graph")}};
                    if (!layer.mask.contains("graph"))
                        dep["name"] = layer.mask.at(kind);
                    if (layer.mask.contains("node"))
                        dep["node"] = layer.mask.at("node");
                    dependencies.push_back(std::move(dep));
                }
            }
            return AgentResponse::Ok({{"valid", true}, {"layers", std::move(layers)},
                {"peak_candidates", compiled.peakCandidates}, {"peak_is_upper_bound", true},
                {"dependencies", std::move(dependencies)}}, ctx.detail);
        });

    registerCmd(
        AgentCommandSpec{"scene.schema", "scene", "Return JSON schemas for registered scene components.",
            R"({"properties":{"component":{"type":"string"}},"type":"object"})"_schema,
            AgentPermission::ReadOnly, true},
        [](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            if (params.contains("component") && !params["component"].is_string())
                return AgentResponse::Fail("invalid_params", "component must be a string.");
            const std::string filter = params.value("component", std::string{});
            json schemas = SceneComponentRegistry::Get().DescribeAllSchemas(filter, ctx.detail);
            if (!filter.empty() && schemas.empty())
                return AgentResponse::Fail("not_found", "Unknown component type: " + filter);
            const bool summary = ctx.detail == AgentDetailLevel::Summary;
            std::vector<std::string> omitted;
            if (summary)
                omitted = {"components.non_summary_fields", "fields.constraints", "actions.params_schema"};
            return AgentResponse::Ok(json{{"components", std::move(schemas)}}, ctx.detail, summary, std::move(omitted));
        });

    registerCmd(
        AgentCommandSpec{"scene.tree", "scene", "Return scene hierarchy tree (summary omits transforms/props).",
            R"({"properties":{"max_depth":{"type":"integer"},"root":null},"type":"object"})"_schema,
            AgentPermission::ReadOnly, true},
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            const SceneNode* root = &scene_.Root();
            if (params.contains("root") && !params["root"].is_null())
            {
                std::string err;
                root = scene_.ResolveNode(params["root"], err);
                if (!root)
                    return AgentResponse::Fail("node_not_found", err);
            }
            const int maxDepth = (params.contains("max_depth") && params["max_depth"].is_number_integer())
                ? params["max_depth"].get<int>() : -1;
            if (params.contains("max_depth") && !params["max_depth"].is_number_integer())
                return AgentResponse::Fail("invalid_params", "max_depth must be an integer.");
            const bool truncated = (ctx.detail == AgentDetailLevel::Summary);
            std::vector<std::string> omitted;
            if (truncated)
                omitted = {"nodes.transform", "nodes.component_fields"};
            return AgentResponse::Ok(json{
                {"revision", scene_.Revision()},
                {"node_count", scene_.NodeCount()},
                {"root", root->SerializeNode(ctx.detail, true, maxDepth)},
            }, ctx.detail, truncated, std::move(omitted));
        });

    registerCmd(
        AgentCommandSpec{"scene.query", "scene", "Query scene nodes by name, path prefix, tags, components, or limit.",
            R"({
                "properties":{
                    "active_only":{"type":"boolean"},
                    "bounds_contains_point":{"type":"array"},
                    "bounds_intersects":{"type":"object"},
                    "components":{"type":"array"},
                    "count_only":{"type":"boolean"},
                    "fields":{"items":{"type":"string"},"type":"array"},
                    "limit":{"type":"integer"},
                    "name":{"type":"string"},
                    "offset":{"type":"integer"},
                    "path_prefix":{"type":"string"},
                    "tag":{"type":"string"}
                },
                "type":"object"
            })"_schema,
            AgentPermission::ReadOnly, true},
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            return QueryScene(scene_, params, ctx);
        });

    registerCmd(
        AgentCommandSpec{"scene.overlaps", "scene", "Detect overlapping 3D world AABBs between scene nodes.",
            R"({
                "properties":{
                    "against":{"type":"object"},
                    "count_only":{"type":"boolean"},
                    "ignore_hierarchy":{"type":"boolean"},
                    "limit":{"type":"integer"},
                    "min_penetration":{"type":"number"},
                    "node":null,
                    "nodes":{"type":"array"},
                    "offset":{"type":"integer"}
                },
                "type":"object"
            })"_schema,
            AgentPermission::ReadOnly, true},
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            return QueryOverlaps(scene_, params, ctx);
        });

    registerCmd(
        AgentCommandSpec{"scene.query_spatial", "scene", "Query scene nodes via the incremental dynamic BVH (aabb, sphere, frustum or ray).",
            R"({
                "properties":{
                    "aspect":{"type":"number"},
                    "categories":{"type":"array"},
                    "center":{"type":"array"},
                    "count_only":{"type":"boolean"},
                    "direction":{"type":"array"},
                    "limit":{"type":"integer"},
                    "max":{"type":"array"},
                    "max_distance":{"type":"number"},
                    "min":{"type":"array"},
                    "offset":{"type":"integer"},
                    "origin":{"type":"array"},
                    "radius":{"type":"number"},
                    "shape":{"enum":["aabb","sphere","frustum","ray"],"type":"string"}
                },
                "required":["shape"],
                "type":"object"
            })"_schema,
            AgentPermission::ReadOnly, true},
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            return QuerySpatial(scene_, params, ctx);
        });

    registerCmd(
        AgentCommandSpec{"scene.get_node", "scene", "Inspect a single scene node by id or path.",
            R"({"properties":{"node":null},"required":["node"],"type":"object"})"_schema,
            AgentPermission::ReadOnly, true},
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            if (!params.contains("node"))
                return AgentResponse::Fail("invalid_params", "Expected 'node' (id or path).");
            std::string err;
            const SceneNode* node = scene_.ResolveNode(params["node"], err);
            if (!node)
                return AgentResponse::Fail("node_not_found", err);
            return AgentResponse::Ok(node->SerializeNode(ctx.detail, false), ctx.detail);
        });

    const auto rollback = [this](const json& before, std::string& error) {
        try
        {
            return RestoreEdit(before, error);
        }
        catch (const std::exception& e)
        {
            error = e.what();
            return false;
        }
    };

    // Node-producing commands share the same validation and mutation path as a batch.
    // A failed override (including a throwing component) must not leave a partial subtree.
    const auto singleNodeOp = [this, rollback](json op, const char* kind, const char* failure) -> AgentResponse {
        if (op.contains("dry_run") && op["dry_run"] != false)
            return AgentResponse::Fail("invalid_params", "This operation does not support dry_run.");
        op["op"] = kind;
        const auto initialCount = scene_.NodeCount();
        json before = scene_.Serialize(AgentDetailLevel::Full);
        std::unordered_map<std::string, NodeId> refs;
        json result;
        std::string err;
        bool ok = false;
        try
        {
            if (ExecuteBatchOp(op, refs, result, err) && Motion::ValidateScene(scene_, err))
            {
                const SceneNode* node = scene_.FindById(result.at("id").get<NodeId>());
                if (node)
                    result = node->SerializeNode(AgentDetailLevel::Full, false);
                ok = true;
            }
        }
        catch (const std::exception& e)
        {
            err = e.what();
        }
        if (!ok)
        {
            // A duplicate rejected before allocation has not touched the source or its hierarchy.
            if (op["op"] == "duplicate_node" && scene_.NodeCount() == initialCount)
                return AgentResponse::Fail(failure, err);
            std::string rbErr;
            if (!rollback(before, rbErr))
            {
                NotifyMutated("scene.rollback_failed");
                return AgentResponse::Fail("rollback_failed", err, "Refresh scene state before editing.",
                    json{{"rollback_error", rbErr}});
            }
            return AgentResponse::Fail(failure, err);
        }
        PushUndoSnapshot(std::move(before));
        NotifyMutated(std::string("scene.") + kind);
        return AgentResponse::Ok(std::move(result), AgentDetailLevel::Full);
    };

    registerCmd(
        AgentCommandSpec{"scene.create_node", "scene", "Create a node with optional transform and components.",
            R"({
                "properties":{
                    "active":{"type":"boolean"},
                    "components":{"type":"object"},
                    "name":{"type":"string"},
                    "parent":null,
                    "tags":{"type":"array"},
                    "transform":{"type":"object"}
                },
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [singleNodeOp](const json& params, const AgentRequestContext&) -> AgentResponse {
            return singleNodeOp(params, "create_node", "scene_edit_failed");
        });

    registerCmd(
        AgentCommandSpec{"scene.delete_node", "scene", "Delete a node and its descendants.",
            R"({"properties":{"force":{"type":"boolean"},"node":null},"required":["node"],"type":"object"})"_schema,
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("node"))
                return AgentResponse::Fail("invalid_params", "Expected 'node'.");
            if (params.contains("force") && !params["force"].is_boolean())
                return AgentResponse::Fail("invalid_params", "force must be a boolean.");
            std::string err;
            SceneNode* node = scene_.ResolveNode(params["node"], err);
            if (node && node->IsPrefabDerived())
                return AgentResponse::Fail("invalid_params", "Edit the prefab root with set_prefab_params.");
            if (!node)
                return AgentResponse::Fail("node_not_found", err);
            json before = scene_.Serialize(AgentDetailLevel::Full);
            const NodeId id = node->Id();
            if (!scene_.DeleteNode(id, params.value("force", false), err))
                return AgentResponse::Fail("scene_edit_failed", err);
            PushUndoSnapshot(std::move(before));
            NotifyMutated("scene.delete_node");
            return AgentResponse::Ok(json{{"deleted_id", id}, {"node_count", scene_.NodeCount()}});
        });

    registerCmd(
        AgentCommandSpec{"scene.duplicate_node", "scene", "Deep-copy a subtree and override properties of the copy's root.",
            R"({
                "properties":{
                    "active":{"type":"boolean"},
                    "components":{"type":"object"},
                    "name":{"type":"string"},
                    "node":null,
                    "parent":null,
                    "tags":{"type":"array"},
                    "transform":{"type":"object"}
                },
                "required":["node"],
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [this, singleNodeOp](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            SceneNode* src = params.contains("node") ? scene_.ResolveNode(params["node"], err) : nullptr;
            if (!src)
                return AgentResponse::Fail("node_not_found", err.empty() ? "Expected 'node'." : err);
            json op = params;
            op["node"] = src->Id();
            if (params.contains("parent") && !params["parent"].is_null())
            {
                const SceneNode* parent = scene_.ResolveNode(params["parent"], err);
                if (!parent)
                    return AgentResponse::Fail("node_not_found", err);
                op["parent"] = parent->Id();
            }
            return singleNodeOp(std::move(op), "duplicate_node", "scene_edit_failed");
        });

    registerCmd(
        AgentCommandSpec{"scene.reparent_node", "scene", "Move a node under another parent.",
            R"({
                "properties":{"keep_world_transform":{"type":"boolean"},"node":null,"parent":null},
                "required":["node","parent"],
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (params.contains("keep_world_transform") && !params["keep_world_transform"].is_boolean())
                return AgentResponse::Fail("invalid_params", "keep_world_transform must be a boolean.");
            std::string err;
            SceneNode* node = params.contains("node") ? scene_.ResolveNode(params["node"], err) : nullptr;
            SceneNode* parent = (node && params.contains("parent")) ? scene_.ResolveNode(params["parent"], err) : nullptr;
            if (!node || !parent)
                return AgentResponse::Fail("node_not_found", err.empty() ? "Expected 'node' and 'parent'." : err);
            json before = scene_.Serialize(AgentDetailLevel::Full);
            if (!scene_.ReparentNode(node->Id(), parent->Id(), params.value("keep_world_transform", true), err))
                return AgentResponse::Fail("scene_edit_failed", err);
            PushUndoSnapshot(std::move(before));
            NotifyMutated("scene.reparent_node");
            return AgentResponse::Ok(node->SerializeNode(AgentDetailLevel::Full, false), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.add_component", "scene", "Attach a component to a node with optional initial props.",
            R"({
                "properties":{"node":null,"props":{"type":"object"},"type":{"type":"string"}},
                "required":["node","type"],
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [this, rollback](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            SceneNode* node = params.contains("node") ? scene_.ResolveNode(params["node"], err) : nullptr;
            if (node && node->IsPrefabDerived())
                return AgentResponse::Fail("invalid_params", "Edit the prefab root with set_prefab_params.");
            if (params.value("type", "") == "PrefabInstance")
                return AgentResponse::Fail("invalid_params", "Use spawn_prefab or delete the prefab root.");
            if (params.value("type", "") == "Motion")
                return AgentResponse::Fail("invalid_params", "Use bind_motion or unbind_motion.");
            if (!node || !params.contains("type") || !params["type"].is_string())
                return AgentResponse::Fail("invalid_params", err.empty() ? "Expected 'node' and string 'type'." : err);
            if (params.contains("props") && !params["props"].is_object())
                return AgentResponse::Fail("invalid_params", "props must be a JSON object.");
            const std::string& typeName = params["type"].get_ref<const std::string&>();
            if (typeName == "ParticleEffect" &&
                !ApplyComponentsPatch(*node, {{typeName, params.value("props", json::object())}}, true, true, err))
                return AgentResponse::Fail("invalid_patch", err);
            if (params.contains("props"))
            {
                auto temp = SceneComponentRegistry::Get().Create(typeName);
                if (!temp)
                    return AgentResponse::Fail("unknown_component", "Unknown component type: " + typeName);
                if (!temp->ApplyPatch(params["props"], true, err))
                    return AgentResponse::Fail("invalid_patch", err);
            }
            json before = scene_.Serialize(AgentDetailLevel::Full);
            SceneComponent* comp = node->AddComponentByType(typeName, err);
            if (!comp)
                return AgentResponse::Fail("unknown_component", err);
            if ((params.contains("props") && !comp->ApplyPatch(params["props"], false, err)) ||
                (typeName == "Model" && !CheckModelInputs(*node->GetComponent<ModelComponent>(), scene_.ProceduralAssets(), err)))
            {
                std::string rbErr;
                if (!rollback(before, rbErr))
                {
                    NotifyMutated("scene.rollback_failed");
                    return AgentResponse::Fail("rollback_failed", err, "Refresh scene state before editing.",
                        json{{"rollback_error", rbErr}});
                }
                return AgentResponse::Fail("invalid_patch", err);
            }
            PushUndoSnapshot(std::move(before));
            NotifyMutated("scene.add_component");
            return AgentResponse::Ok(node->SerializeNode(AgentDetailLevel::Full, false), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.remove_component", "scene", "Remove a component from a node.",
            R"({"properties":{"node":null,"type":{"type":"string"}},"required":["node","type"],"type":"object"})"_schema,
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            SceneNode* node = params.contains("node") ? scene_.ResolveNode(params["node"], err) : nullptr;
            if (node && node->IsPrefabDerived())
                return AgentResponse::Fail("invalid_params", "Edit the prefab root with set_prefab_params.");
            if (params.value("type", "") == "PrefabInstance")
                return AgentResponse::Fail("invalid_params", "Use spawn_prefab or delete the prefab root.");
            if (params.value("type", "") == "Motion")
                return AgentResponse::Fail("invalid_params", "Use bind_motion or unbind_motion.");
            if (!node || !params.contains("type") || !params["type"].is_string())
                return AgentResponse::Fail("invalid_params", err.empty() ? "Expected 'node' and string 'type'." : err);
            json before = scene_.Serialize(AgentDetailLevel::Full);
            if (!node->RemoveComponentByType(params["type"].get_ref<const std::string&>()))
                return AgentResponse::Fail("component_not_found", "Component not attached to node.");
            PushUndoSnapshot(std::move(before));
            NotifyMutated("scene.remove_component");
            return AgentResponse::Ok(node->SerializeNode(AgentDetailLevel::Full, false), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.set", "scene", "Patch a node's metadata, local/world transform, and component fields.",
            R"({
                "properties":{
                    "active":{"type":"boolean"},
                    "components":{"type":"object"},
                    "dry_run":{"type":"boolean"},
                    "name":{"type":"string"},
                    "node":null,
                    "tags":{"type":"array"},
                    "transform":{"type":"object"}
                },
                "required":["node"],
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [this, rollback](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("node"))
                return AgentResponse::Fail("invalid_params", "Expected 'node'.");
            if (params.contains("dry_run") && !params["dry_run"].is_boolean())
                return AgentResponse::Fail("invalid_params", "dry_run must be a boolean.");
            std::string err;
            SceneNode* node = scene_.ResolveNode(params["node"], err);
            if (node && node->IsPrefabDerived())
                return AgentResponse::Fail("invalid_params", "Edit the prefab root with set_prefab_params.");
            if (!node)
                return AgentResponse::Fail("node_not_found", err);
            const bool dryRun = params.value("dry_run", false);

            // Validate before mutating.
            if (params.contains("name") && !params["name"].is_string())
                return AgentResponse::Fail("invalid_params", "name must be a string.");
            if (params.contains("active") && !params["active"].is_boolean())
                return AgentResponse::Fail("invalid_params", "active must be a boolean.");
            std::vector<std::string> parsedTags;
            if (params.contains("tags") && !ReflectionDetail::ParseStringList(params["tags"], parsedTags, err))
                return AgentResponse::Fail("invalid_params", err);
            if (params.contains("transform") && !ApplyTransformPatch(*node, params["transform"], true, err))
                return AgentResponse::Fail("invalid_transform", err);
            if (params.contains("components") && !ApplyComponentsPatch(*node, params["components"], false, true, err))
                return AgentResponse::Fail("invalid_patch", err);
            if (dryRun)
                return AgentResponse::Ok(json{{"valid", true}, {"dry_run", true}, {"node", node->Path()}});

            json before = CaptureBeforeEdit(params);
            bool ok = true;
            const char* failCode = "invalid_patch";
            try
            {
                if (params.contains("name"))
                    node->SetName(params["name"].get<std::string>());
                if (params.contains("active"))
                    node->SetActive(params["active"].get<bool>());
                if (params.contains("tags"))
                    node->SetTags(std::move(parsedTags));
                if (params.contains("transform") && !ApplyTransformPatch(*node, params["transform"], false, err))
                {
                    failCode = "invalid_transform";
                    ok = false;
                }
                if (ok && params.contains("components") && !ApplyComponentsPatch(*node, params["components"], false, false, err))
                {
                    failCode = "invalid_patch";
                    ok = false;
                }
                if (ok && params.contains("transform") && !Motion::ValidateScene(scene_, err))
                {
                    failCode = "invalid_transform";
                    ok = false;
                }
            }
            catch (const std::exception& e)
            {
                err = e.what();
                ok = false;
            }
            if (!ok)
            {
                std::string rbErr;
                if (!rollback(before, rbErr))
                {
                    NotifyMutated("scene.rollback_failed");
                    return AgentResponse::Fail("rollback_failed", err, "Refresh scene state before editing.",
                        json{{"rollback_error", rbErr}});
                }
                return AgentResponse::Fail(failCode, err);
            }
            PushUndoSnapshot(std::move(before));
            NotifyMutated("scene.set");
            return AgentResponse::Ok(node->SerializeNode(AgentDetailLevel::Full, false), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.invoke", "scene", "Invoke a reflected Action on a node's component.",
            R"({
                "properties":{
                    "action":{"type":"string"},
                    "args":{"type":"object"},
                    "component":{"type":"string"},
                    "node":null
                },
                "required":["node","component","action"],
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [this, rollback](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            SceneNode* node = params.contains("node") ? scene_.ResolveNode(params["node"], err) : nullptr;
            if (node && node->IsPrefabDerived())
                return AgentResponse::Fail("invalid_params", "Edit the prefab root with set_prefab_params.");
            if (!node)
                return AgentResponse::Fail("node_not_found", err.empty() ? "Expected 'node'." : err);
            if (!params.contains("component") || !params["component"].is_string() ||
                !params.contains("action") || !params["action"].is_string())
                return AgentResponse::Fail("invalid_params", "Expected string 'component' and 'action'.");
            if (params.contains("args") && !params["args"].is_object())
                return AgentResponse::Fail("invalid_params", "args must be a JSON object.");
            const std::string compName = params["component"].get<std::string>();
            const std::string actionName = params["action"].get<std::string>();
            SceneComponent* comp = node->GetComponentByType(compName);
            if (!comp)
                return AgentResponse::Fail("component_not_found", "Component '" + compName + "' not found on " + node->Path());
            const ActionDesc* action = comp->GetTypeDesc().FindAction(actionName);
            const bool readOnly = action && action->permission == AgentPermission::ReadOnly;
            // Preview actions validate before mutation. Do not snapshot an entire scene for each sampled tick.
            const bool preview = compName == "ParticleEffect" && (actionName == "seek" || actionName == "isolate");
            json before = readOnly || preview ? json{} : scene_.Serialize(AgentDetailLevel::Full);
            bool ok = false;
            json res;
            const json args = params.contains("args") ? params["args"] : json::object();
            try
            {
                res = comp->InvokeAction(actionName, args, ok, err);
            }
            catch (const std::exception& e)
            {
                err = e.what();
                ok = false;
            }
            if (!ok && (readOnly || preview))
                return AgentResponse::Fail("action_failed", err);
            if (!ok)
            {
                std::string rbErr;
                if (!rollback(before, rbErr))
                {
                    NotifyMutated("scene.rollback_failed");
                    return AgentResponse::Fail("rollback_failed", err, "Refresh scene state before editing.",
                        json{{"rollback_error", rbErr}});
                }
                return AgentResponse::Fail("action_failed", err);
            }
            if (!readOnly)
            {
                if (!preview)
                    PushUndoSnapshot(std::move(before));
                NotifyMutated("scene.invoke:" + compName + "." + actionName);
            }
            return AgentResponse::Ok(json{
                {"node", node->Path()},
                {"component", compName},
                {"action", actionName},
                {"result", std::move(res)},
            });
        });

    registerCmd(
        AgentCommandSpec{"scene.batch", "scene", "Apply scene edits atomically, including duplicate_node, set_where, delete_where, $ref and $ref/child paths.",
            R"({
                "properties":{"compact":{"type":"boolean"},"ops":{"type":"array"}},
                "required":["ops"],
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [this, rollback](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            if (!params.contains("ops") || !params["ops"].is_array() || params["ops"].empty())
                return AgentResponse::Fail("invalid_params", "Expected non-empty array 'ops'.");
            if (params.contains("compact") && !params["compact"].is_boolean())
                return AgentResponse::Fail("invalid_params", "compact must be a boolean.");
            if (params.contains("dry_run"))
                return AgentResponse::Fail("invalid_params", "scene.batch does not support dry_run.");
            const bool compact = params.value("compact", false);
            const json& ops = params["ops"];
            json before = CaptureBeforeEdit(ops);
            std::unordered_map<std::string, NodeId> refs;
            json results = json::array();
            for (std::size_t i = 0; i < ops.size(); ++i)
            {
                json opRes;
                std::string err;
                try
                {
                    if (ops[i].contains("dry_run"))
                        err = "Batch operations do not support dry_run.";
                    else if (ops[i].is_object() && ops[i].contains("op") && ops[i]["op"] == "define_prefab")
                    {
                        if (LinkPrefabRun(scene_, ops, i, compact, results, err))
                            continue;
                    }
                    else if (ExecuteBatchOp(ops[i], refs, opRes, err))
                    {
                        if (!compact)
                            results.push_back(std::move(opRes));
                        continue;
                    }
                }
                catch (const std::exception& e)
                {
                    // Conversion failures or a throwing application hook must not commit a prefix.
                    err = e.what();
                }
                std::string rbErr;
                if (!rollback(before, rbErr))
                {
                    NotifyMutated("scene.batch.rollback_failed");
                    return AgentResponse::Fail("rollback_failed", err, "Refresh scene state before editing.",
                        json{{"failed_index", i}, {"rollback_error", rbErr}});
                }
                return AgentResponse::Fail("batch_failed", err,
                    "All operations in this batch were rolled back.", json{{"failed_index", i}});
            }
            // Hierarchy edits and prefab redefinitions can invalidate bindings
            // even when no motion operation appears in the batch.
            std::string bindingError;
            if (!Motion::ValidateScene(scene_, bindingError))
            {
                std::string rbErr;
                if (!rollback(before, rbErr))
                {
                    NotifyMutated("scene.batch.rollback_failed");
                    return AgentResponse::Fail("rollback_failed", bindingError, "Refresh scene state before editing.",
                        json{{"rollback_error", rbErr}});
                }
                return AgentResponse::Fail("batch_failed", bindingError,
                    "All operations in this batch were rolled back.", json{{"phase", "motion_bindings"}});
            }
            PushUndoSnapshot(std::move(before));
            NotifyMutated("scene.batch");
            json result{{"applied_count", ops.size()}, {"revision", scene_.Revision()}};
            if (compact)
            {
                result["refs"] = refs;
                return AgentResponse::Ok(std::move(result), ctx.detail, true, {"results"});
            }
            result["results"] = std::move(results);
            return AgentResponse::Ok(std::move(result), ctx.detail);
        });

    registerCmd(
        AgentCommandSpec{"scene.spawn_primitive", "scene", "Convenience command to spawn a procedural primitive node.",
            R"({
                "properties":{
                    "base_color":{"type":"array"},
                    "emissive":{"type":"array"},
                    "metallic":{"type":"number"},
                    "name":{"type":"string"},
                    "parent":null,
                    "position":{"type":"array"},
                    "primitive":{"enum":["box","sphere","plane","cylinder","cone"],"type":"string"},
                    "rotation_euler_deg":{"type":"array"},
                    "roughness":{"type":"number"},
                    "scale":{"type":"array"},
                    "segments":{"type":"integer"},
                    "size":{"type":"array"}
                },
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [singleNodeOp](const json& params, const AgentRequestContext&) -> AgentResponse {
            return singleNodeOp(params, "spawn_primitive", "spawn_failed");
        });

    registerCmd(
        AgentCommandSpec{"scene.load_model", "scene", "Load a glTF/GLB (or host-supported FBX) model into a node.",
            R"({
                "properties":{"name":{"type":"string"},"node":null,"parent":null,"path":{"type":"string"}},
                "required":["path"],
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [singleNodeOp](const json& params, const AgentRequestContext&) -> AgentResponse {
            return singleNodeOp(params, "load_model", "model_load_failed");
        });

    registerCmd(
        AgentCommandSpec{"scene.undo", "scene", "Undo the last scene mutation.",
            R"({"properties":{},"type":"object"})"_schema,
            AgentPermission::RuntimeMutate, false},
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            if (!Undo(err))
                return AgentResponse::Fail("undo_unavailable", err);
            return AgentResponse::Ok(json{
                {"revision", scene_.Revision()},
                {"undo_depth", undoStack_.size()},
                {"redo_depth", redoStack_.size()},
            });
        });

    registerCmd(
        AgentCommandSpec{"scene.redo", "scene", "Redo a previously undone scene mutation.",
            R"({"properties":{},"type":"object"})"_schema,
            AgentPermission::RuntimeMutate, false},
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            if (!Redo(err))
                return AgentResponse::Fail("redo_unavailable", err);
            return AgentResponse::Ok(json{
                {"revision", scene_.Revision()},
                {"undo_depth", undoStack_.size()},
                {"redo_depth", redoStack_.size()},
            });
        });

    registerCmd(
        AgentCommandSpec{"scene.export", "scene", "Export the full scene hierarchy and components as JSON.",
            R"({"properties":{},"type":"object"})"_schema,
            AgentPermission::ReadOnly, false},
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            return AgentResponse::Ok(scene_.Serialize(AgentDetailLevel::Full), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.save", "scene", "Atomically save the scene JSON document to disk.",
            R"({"properties":{"path":{"type":"string"}},"required":["path"],"type":"object"})"_schema,
            AgentPermission::AssetPersist, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("path") || !params["path"].is_string())
                return AgentResponse::Fail("invalid_params", "Expected string 'path'.");
            std::string err;
            const std::string path = params["path"].get<std::string>();
            if (!scene_.SaveToFile(path, err))
                return AgentResponse::Fail("save_failed", err);
            return AgentResponse::Ok(json{{"saved", path}, {"revision", scene_.Revision()}});
        });

    registerCmd(
        AgentCommandSpec{"scene.load", "scene", "Load and replace the scene from a JSON file or inline document.",
            R"({"properties":{"document":{"type":"object"},"path":{"type":"string"}},"type":"object"})"_schema,
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            json before = scene_.Serialize(AgentDetailLevel::Full);
            std::string err;
            bool ok = false;
            if (params.contains("document"))
                ok = scene_.Deserialize(params["document"], err);
            else if (params.contains("path") && params["path"].is_string())
                ok = scene_.LoadFromFile(params["path"].get<std::string>(), err);
            else
                return AgentResponse::Fail("invalid_params", "Expected 'path' or 'document'.");
            if (!ok)
                return AgentResponse::Fail("load_failed", err);
            PushUndoSnapshot(std::move(before));
            NotifyMutated("scene.load");
            return AgentResponse::Ok(json{
                {"node_count", scene_.NodeCount()},
                {"revision", scene_.Revision()},
            });
        });

    auto resolveMatsForValidation = [this](const json& matsDoc, json& outResolved, std::string& err) -> bool {
        outResolved = json::object();
        if (matsDoc.is_null() || (matsDoc.is_object() && matsDoc.empty()))
            return true;
        if (!matsDoc.is_object())
        {
            err = "'materials' must be a JSON object.";
            return false;
        }
        if (MeshGen::LooksLikeSingleMaterial(matsDoc))
        {
            outResolved = matsDoc;
            return true;
        }
        for (auto it = matsDoc.begin(); it != matsDoc.end(); ++it)
        {
            if (it.value().is_string())
            {
                if (const auto* named = scene_.ProceduralAssets().FindMaterial(it.value().get<std::string>()))
                    outResolved[it.key()] = named->definition;
                else
                {
                    err = "Unknown material reference: '" + it.value().get<std::string>() + "'.";
                    return false;
                }
            }
            else
            {
                outResolved[it.key()] = it.value();
            }
        }
        return true;
    };

    RegisterProceduralCommands(server);
    registerCmd(
        AgentCommandSpec{
            "prefab.dependents", "prefab", "Find affected prefab recipes and placed roots.",
            R"({
                "properties":{"asset":{"type":"string"},"kind":{"enum":["mesh","material","prefab"]}},
                "required":["asset","kind"],
                "type":"object"
            })"_schema,
            AgentPermission::ReadOnly, false},
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse
        {
            if (!params.contains("asset") || !params.at("asset").is_string() || !params.contains("kind") ||
                !params.at("kind").is_string())
                return AgentResponse::Fail("invalid_params", "Expected asset and kind.");
            const auto name = params.at("asset").get<std::string>();
            const auto kind = params.at("kind").get<std::string>();
            const auto& library = scene_.ProceduralAssets();
            AssetDependencyKind type;
            if (kind == "mesh")
                type = AssetDependencyKind::Mesh;
            else if (kind == "material")
                type = AssetDependencyKind::Material;
            else if (kind == "prefab")
                type = AssetDependencyKind::Prefab;
            else
                return AgentResponse::Fail("invalid_params", "Expected mesh, material or prefab.");
            if ((kind == "mesh" && !library.FindMesh(name)) || (kind == "material" && !library.FindMaterial(name)) ||
                (kind == "prefab" && !library.FindPrefab(name)))
                return AgentResponse::Fail("asset_not_found", "Unknown " + kind + ": " + name);
            const auto affected = library.AffectedPrefabs({type, name});
            const size_t limit = ctx.detail == AgentDetailLevel::Summary ? 32 : (std::numeric_limits<size_t>::max)();
            auto recipes = json::array();
            auto roots = json::array();
            size_t rootCount = 0;
            for (const auto& recipe : affected)
                if (recipes.size() < limit)
                    recipes.push_back(recipe);
            for (const auto* instance : scene_.FindComponents<PrefabInstance>(false))
                if (affected.count(instance->asset))
                {
                    ++rootCount;
                    if (roots.size() < limit)
                        roots.push_back({{"path", instance->Owner()->Path()}, {"asset", instance->asset}});
                }
            const auto omitted = affected.size() - recipes.size() + rootCount - roots.size();
            return AgentResponse::Ok(json{{"prefabs", std::move(recipes)},
                                          {"roots", std::move(roots)},
                                          {"prefab_count", affected.size()},
                                          {"root_count", rootCount},
                                          {"truncated", omitted > 0},
                                          {"omitted", omitted}},
                                     ctx.detail);
        });

    for (const std::string command : {"prefab.schema", "prefab.validate", "prefab.inspect"})
    {
        registerCmd(
            AgentCommandSpec{command, "prefab", "Describe or inspect a procedural assembly.", R"({"type":"object"})"_schema,
                             AgentPermission::ReadOnly, false},
            [this, command](const json& params, const AgentRequestContext& ctx) -> AgentResponse
            {
                if (command == "prefab.schema")
                {
                    static const auto schema = R"({
                        "anchor_path_example":"left/door.latch",
                        "batch_ops":["define_prefab","spawn_prefab","set_prefab_params","extract_prefab"],
                        "joint_path_example":"left/door",
                        "lod_fields":[
                            "level",
                            "screen_size",
                            "segments_scale",
                            "simplify_ratio",
                            "simplify_error",
                            "simplify_min_angle_deg",
                            "simplify_max_edge"
                        ],
                        "markings":{
                            "glyphs":"0-9 A-Z -./:+#_ space",
                            "icons":["arrow","warning","up"],
                            "max_characters":32,
                            "max_pages":4,
                            "max_segments":256,
                            "page_size":1024
                        },
                        "max_depth":8,
                        "max_lods":4,
                        "max_parts":4096,
                        "nested_part":{"id":"left","params":{"width":1.2},"prefab":"door_unit"},
                        "parts":[
                            "id",
                            "mesh",
                            "prefab",
                            "params",
                            "material",
                            "tint",
                            "anchors",
                            "attach",
                            "position",
                            "rotation_euler_deg",
                            "mesh_offset",
                            "mobility",
                            "joint",
                            "collider",
                            "repeat",
                            "when",
                            "last_lod",
                            "markings"
                        ],
                        "placement_fields":["placement_id","serial","variant","labels"],
                        "schema_version":1
                    })"_schema;
                    return AgentResponse::Ok(schema.Get(), ctx.detail);
                }
                std::string error;
                PrefabInstance local;
                const PrefabInstance* source = &local;
                if (command == "prefab.inspect")
                {
                    auto* node = params.contains("node") ? scene_.ResolveNode(params["node"], error) : nullptr;
                    if (!node || !(source = node->GetComponent<PrefabInstance>()))
                        return AgentResponse::Fail("invalid_params", "Expected a prefab root.");
                }
                else if (!local.Deserialize(params, error))
                    return AgentResponse::Fail("invalid_params", error);
                if (const auto* built = source->LastBuild())
                {
                    auto report = built->Describe(ctx.detail);
                    report["build_count"] = source->BuildCount();
                    return AgentResponse::Ok(std::move(report), ctx.detail);
                }
                PrefabAssembly plan;
                if (!source->Compile(scene_.ProceduralAssets(), plan, error))
                    return AgentResponse::Fail("invalid_params", error);
                return AgentResponse::Ok(plan.Describe(ctx.detail), ctx.detail);
            });
    }
    RegisterTerrainAndPhysicsCommands(server);

    registerCmd(
        AgentCommandSpec{"mesh.validate", "mesh", "Validate a procedural MeshGraph (and optional materials) on CPU and optionally evaluate stats.",
            R"({
                "properties":{
                    "asset":{"type":"string"},
                    "evaluate":{"type":"boolean"},
                    "file":{"type":"string"},
                    "materials":{"type":"object"},
                    "mesh_graph":{"type":"object"},
                    "params":{"type":"object"}
                },
                "type":"object"
            })"_schema,
            AgentPermission::ReadOnly, false},
        [this, resolveMatsForValidation](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            std::string err;
            json graphDoc;
            json matsDoc = params.value("materials", json::object());
            if (params.contains("asset") && params["asset"].is_string())
            {
                const auto* named = scene_.ProceduralAssets().FindMesh(params["asset"].get<std::string>());
                if (!named)
                    return AgentResponse::Fail("asset_not_found", "Procedural mesh asset not found: " + params["asset"].get<std::string>());
                graphDoc = named->meshGraph;
                if (matsDoc.empty())
                    matsDoc = named->materials;
            }
            else if (params.contains("file") && params["file"].is_string())
            {
                std::ifstream in(std::filesystem::u8path(params["file"].get<std::string>()), std::ios::binary);
                if (!in)
                    return AgentResponse::Fail("io_error", "Cannot open MeshGraph file: " + params["file"].get<std::string>());
                std::ostringstream ss; ss << in.rdbuf();
                try
                {
                    const json loaded = json::parse(ss.str());
                    graphDoc = loaded.contains("mesh_graph") ? loaded["mesh_graph"] : loaded;
                    if (matsDoc.empty() && loaded.contains("materials") && loaded["materials"].is_object())
                        matsDoc = loaded["materials"];
                }
                catch (const std::exception& e)
                {
                    return AgentResponse::Fail("parse_error", e.what());
                }
            }
            else if (params.contains("mesh_graph") && params["mesh_graph"].is_object())
            {
                graphDoc = params["mesh_graph"];
            }
            else
            {
                return AgentResponse::Fail("invalid_params", "Expected 'mesh_graph', 'file', or 'asset'.");
            }

            MeshGen::MeshGraph graph;
            const json paramOverrides = params.value("params", json::object());
            if (!MeshGen::MeshGraph::FromJson(graphDoc, graph, err) || !graph.Validate(err, paramOverrides))
                return AgentResponse::Fail("validation_failed", err);

            std::size_t texDispatches = 0;
            json resolvedMats;
            if (!resolveMatsForValidation(matsDoc, resolvedMats, err) ||
                !MeshGen::ValidateProceduralMaterials(resolvedMats, err, &texDispatches))
            {
                return AgentResponse::Fail("validation_failed", err);
            }

            json res{{"valid", true}, {"texture_dispatches", texDispatches}};
            if (params.value("evaluate", true))
            {
                MeshGen::ProceduralModelData data;
                if (!graph.Evaluate(data, err, paramOverrides))
                    return AgentResponse::Fail("evaluation_failed", err);
                json subJson = json::array();
                json slotsJson = json::array();
                for (const auto& sm : data.subMeshes)
                {
                    slotsJson.push_back(sm.materialSlot);
                    subJson.push_back(json{
                        {"material_slot", sm.materialSlot},
                        {"first_index", sm.firstIndex},
                        {"index_count", sm.indexCount},
                    });
                }
                res["vertex_count"] = data.vertices.size();
                res["triangle_count"] = data.indices.size() / 3;
                res["degenerate_removed"] = data.degenerateRemoved;
                const auto& stats = data.processing;
                ProceduralQuality::DescribeProcessing(stats, res);
                for (unsigned j = 0; j < MeshGen::MaskCount; ++j)
                {
                    if (!(stats.channels & (1u << j))) continue;
                    float lo = 1, hi = 0;
                    for (const auto& mask : data.masks)
                    {
                        lo = (std::min)(lo, mask[j]);
                        hi = (std::max)(hi, mask[j]);
                    }
                    res["masks"][MeshGen::MaskNames[j]] = {{"min", lo}, {"max", hi}};
                }
                res["eval_ms"] = data.evalTimeMs;
                res["bounds"] = json{
                    {"min", {data.bounds.vMin.x, data.bounds.vMin.y, data.bounds.vMin.z}},
                    {"max", {data.bounds.vMax.x, data.bounds.vMax.y, data.bounds.vMax.z}},
                };
                res["material_slots"] = std::move(slotsJson);
                res["submeshes"] = std::move(subJson);
            }
            return AgentResponse::Ok(std::move(res), ctx.detail);
        });

    registerCmd(
        AgentCommandSpec{"mesh.define", "mesh", "Define or update a named procedural mesh or material asset in the scene library.",
            R"({
                "properties":{
                    "file":{"type":"string"},
                    "kind":{"enum":["mesh","material"],"type":"string"},
                    "material":{"type":"object"},
                    "materials":{"type":"object"},
                    "mesh_graph":{"type":"object"},
                    "name":{"type":"string"}
                },
                "required":["name"],
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [this, rollback](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("name") || !params["name"].is_string())
                return AgentResponse::Fail("invalid_params", "Expected string 'name'.");
            const std::string kind = params.value("kind", std::string("mesh"));
            json before = scene_.Serialize(AgentDetailLevel::Full);
            std::unordered_map<std::string, NodeId> refs;
            json op{{"op", kind == "material" ? "define_material" : "define_mesh"}, {"name", params["name"]}};
            for (const char* k : {"mesh_graph", "file", "materials", "material"})
                if (params.contains(k)) op[k] = params[k];
            json outRes;
            std::string err;
            if (!ExecuteBatchOp(op, refs, outRes, err))
            {
                std::string rbErr;
                rollback(before, rbErr);
                return AgentResponse::Fail("define_failed", err);
            }
            PushUndoSnapshot(std::move(before));
            scene_.BumpRevision("mesh.define");
            NotifyMutated("mesh.define");
            return AgentResponse::Ok(std::move(outRes));
        });

    auto visitReferences = [this](auto visit) {
        auto slots = [&](const json& materials) {
            for (const auto& slot : materials)
                if (slot.is_string()) visit(true, slot.get_ref<const std::string&>());
        };
        for (const auto* asset : scene_.ProceduralAssets().ListMeshes())
            slots(asset->materials);
        scene_.VisitPreOrder([&](const SceneNode& n) {
            if (const auto* m = n.GetComponent<ModelComponent>())
            {
                if (!m->proceduralAsset_.empty()) visit(false, m->proceduralAsset_);
                if (!m->proceduralMaterial_.empty()) visit(true, m->proceduralMaterial_);
                slots(m->proceduralMaterialOverrides_);
            }
        });
    };
    registerCmd(
        AgentCommandSpec{"mesh.list", "mesh", "List named procedural meshes and materials stored in the scene.",
            R"({"properties":{},"type":"object"})"_schema,
            AgentPermission::ReadOnly, false},
        [this, visitReferences](const json&, const AgentRequestContext& ctx) -> AgentResponse {
            std::unordered_map<std::string, std::size_t> meshRefs;
            std::unordered_map<std::string, std::size_t> matRefs;
            visitReferences([&](bool material, const std::string& name) {
                ++(material ? matRefs : meshRefs)[name];
            });
            json meshes = json::array();
            for (const auto* a : scene_.ProceduralAssets().ListMeshes())
            {
                meshes.push_back(json{
                    {"name", a->name},
                    {"revision", a->revision},
                    {"ref_count", meshRefs[a->name]},
                    {"material_count", a->materials.size()},
                });
            }
            json mats = json::array();
            for (const auto* a : scene_.ProceduralAssets().ListMaterials())
            {
                mats.push_back(json{
                    {"name", a->name},
                    {"revision", a->revision},
                    {"ref_count", matRefs[a->name]},
                });
            }
            return AgentResponse::Ok(json{{"meshes", std::move(meshes)}, {"materials", std::move(mats)}}, ctx.detail);
        });

    registerCmd(
        AgentCommandSpec{"mesh.inspect", "mesh", "Inspect a named procedural mesh or material definition.",
            R"({
                "properties":{"kind":{"enum":["mesh","material"],"type":"string"},"name":{"type":"string"}},
                "required":["name"],
                "type":"object"
            })"_schema,
            AgentPermission::ReadOnly, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("name") || !params["name"].is_string())
                return AgentResponse::Fail("invalid_params", "Expected string 'name'.");
            const std::string name = params["name"].get<std::string>();
            const std::string kind = params.value("kind", std::string("mesh"));
            if (kind == "material")
            {
                const auto* m = scene_.ProceduralAssets().FindMaterial(name);
                if (!m)
                    return AgentResponse::Fail("asset_not_found", "Procedural material not found: " + name);
                return AgentResponse::Ok(json{
                    {"name", m->name}, {"kind", "material"}, {"revision", m->revision}, {"definition", m->definition},
                }, AgentDetailLevel::Full);
            }
            const auto* a = scene_.ProceduralAssets().FindMesh(name);
            if (!a)
                return AgentResponse::Fail("asset_not_found", "Procedural mesh not found: " + name);
            json refPaths = json::array();
            scene_.VisitPreOrder([&](const SceneNode& n) {
                if (const auto* m = n.GetComponent<ModelComponent>())
                    if (m->proceduralAsset_ == name) refPaths.push_back(n.Path());
            });
            return AgentResponse::Ok(json{
                {"name", a->name}, {"kind", "mesh"}, {"revision", a->revision},
                {"mesh_graph", a->meshGraph}, {"materials", a->materials}, {"referencing_nodes", std::move(refPaths)},
            }, AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"mesh.delete", "mesh", "Delete a named procedural mesh or material from the scene library.",
            R"({
                "properties":{
                    "force":{"type":"boolean"},
                    "kind":{"enum":["mesh","material"],"type":"string"},
                    "name":{"type":"string"}
                },
                "required":["name"],
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate, false},
        [this, visitReferences](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("name") || !params["name"].is_string())
                return AgentResponse::Fail("invalid_params", "Expected string 'name'.");
            const std::string name = params["name"].get<std::string>();
            const std::string kind = params.value("kind", std::string("mesh"));
            if (kind != "mesh" && kind != "material")
                return AgentResponse::Fail("invalid_params", "kind must be mesh or material.");
            const bool force = params.value("force", false);
            if (!force)
            {
                std::size_t refCount = 0;
                visitReferences([&](bool material, const std::string& ref) {
                    if (material == (kind == "material") && ref == name) ++refCount;
                });
                if (refCount > 0)
                    return AgentResponse::Fail("asset_in_use", "Asset '" + name + "' is still referenced by nodes or slots; pass force=true.");
            }
            json before = scene_.Serialize(AgentDetailLevel::Full);
            if (!scene_.ProceduralAssets().AffectedPrefabs(
                {kind == "material" ? AssetDependencyKind::Material : AssetDependencyKind::Mesh, name}).empty())
                return AgentResponse::Fail("asset_in_use", "A prefab definition depends on this asset.");
            const bool removed = kind == "material"
                ? scene_.ProceduralAssets().RemoveMaterial(name)
                : scene_.ProceduralAssets().RemoveMesh(name);
            if (!removed)
                return AgentResponse::Fail("asset_not_found", "Asset not found: " + name);
            PushUndoSnapshot(std::move(before));
            scene_.BumpRevision("mesh.delete");
            NotifyMutated("mesh.delete");
            return AgentResponse::Ok(json{{"deleted", name}, {"kind", kind}});
        });

    registerCmd(
        AgentCommandSpec{"mesh.export", "mesh", "Bake and export a procedural mesh asset or node to a standard .glb file.",
            R"({
                "properties":{
                    "asset":{"type":"string"},
                    "bake_textures":{"type":"boolean"},
                    "node":null,
                    "params":{"type":"object"},
                    "path":{"type":"string"}
                },
                "required":["path"],
                "type":"object"
            })"_schema,
            AgentPermission::AssetPersist, false},
        [this, resolveMatsForValidation](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("path") || !params["path"].is_string())
                return AgentResponse::Fail("invalid_params", "Expected string 'path'.");
            std::string err;
            std::string assetName;
            json paramOverrides = params.value("params", json::object());
            json nodeOverrides = json::object();
            std::string nodeMat;
            if (params.contains("node"))
            {
                const SceneNode* n = scene_.ResolveNode(params["node"], err);
                if (!n) return AgentResponse::Fail("node_not_found", err);
                const auto* mc = n->GetComponent<ModelComponent>();
                if (!mc || mc->source_ != ModelSource::Procedural || mc->proceduralAsset_.empty())
                    return AgentResponse::Fail("invalid_node", "Node does not have a procedural ModelComponent.");
                assetName = mc->proceduralAsset_;
                if (paramOverrides.empty()) paramOverrides = mc->proceduralParams_;
                nodeMat = mc->proceduralMaterial_;
                nodeOverrides = mc->proceduralMaterialOverrides_;
            }
            else if (params.contains("asset") && params["asset"].is_string())
            {
                assetName = params["asset"].get<std::string>();
            }
            else
            {
                return AgentResponse::Fail("invalid_params", "Expected 'asset' or 'node'.");
            }

            json graphDoc;
            json assetMats = json::object();
            if (const auto* named = scene_.ProceduralAssets().FindMesh(assetName))
            {
                graphDoc = named->meshGraph;
                assetMats = named->materials;
            }
            else
            {
                std::ifstream in(std::filesystem::u8path(assetName), std::ios::binary);
                if (!in)
                    return AgentResponse::Fail("asset_not_found", "Procedural asset not found: " + assetName);
                std::ostringstream ss; ss << in.rdbuf();
                const json loaded = json::parse(ss.str());
                graphDoc = loaded.contains("mesh_graph") ? loaded["mesh_graph"] : loaded;
                if (loaded.contains("materials") && loaded["materials"].is_object())
                    assetMats = loaded["materials"];
            }

            MeshGen::MeshGraph graph;
            MeshGen::ProceduralModelData model;
            if (!MeshGen::MeshGraph::FromJson(graphDoc, graph, err) ||
                !graph.Evaluate(model, err, paramOverrides))
            {
                return AgentResponse::Fail("export_failed", err);
            }

            json resolvedMats;
            if (!resolveMatsForValidation(assetMats, resolvedMats, err))
                return AgentResponse::Fail("export_failed", err);
            if (!nodeMat.empty())
            {
                if (const auto* nm = scene_.ProceduralAssets().FindMaterial(nodeMat))
                    resolvedMats["default"] = nm->definition;
            }
            if (nodeOverrides.is_object())
            {
                json resOv;
                if (!resolveMatsForValidation(nodeOverrides, resOv, err))
                    return AgentResponse::Fail("export_failed", err);
                for (auto it = resOv.begin(); it != resOv.end(); ++it)
                    resolvedMats[it.key()] = it.value();
            }

            MeshGen::ProceduralMaterialSet matSet;
            if (!MeshGen::ParseProceduralMaterialSet(resolvedMats, matSet, err))
                return AgentResponse::Fail("export_failed", err);

            const bool bakeTex = params.value("bake_textures", false);
            bool texturesBaked = false;
            std::unordered_map<std::string, MeshGen::BakedMaterialImages> bakedImages;
            if (bakeTex)
            {
                std::string bakeErr;
                if (!hooks_.onBakeProceduralTextures || !hooks_.onBakeProceduralTextures(matSet, bakedImages, bakeErr))
                    return AgentResponse::Fail("bake_failed", bakeErr.empty() ? "No material baker available" : bakeErr);
                texturesBaked = !bakedImages.empty();
            }

            const std::string outPath = params["path"].get<std::string>();
            if (!MeshGen::ExportProceduralGlb(std::filesystem::u8path(outPath), model, &matSet,
                    texturesBaked ? &bakedImages : nullptr, err))
            {
                return AgentResponse::Fail("export_failed", err);
            }
            return AgentResponse::Ok(json{
                {"saved", outPath},
                {"asset", assetName},
                {"vertex_count", model.vertices.size()},
                {"triangle_count", model.indices.size() / 3},
                {"submesh_count", model.subMeshes.size()},
                {"textures_baked", texturesBaked},
            });
        });

    registerCmd(
        AgentCommandSpec{"texture.list_recipes", "texture", "List built-in TextureGen JSON recipes.",
            R"({"properties":{},"type":"object"})"_schema,
            AgentPermission::ReadOnly, true},
        [](const json&, const AgentRequestContext& ctx) -> AgentResponse {
            const auto recipes = MeshGen::ListBuiltinTextureRecipes();
            json list = json::array();
            for (const auto& r : recipes)
            {
                if (ctx.detail == AgentDetailLevel::Summary)
                    list.push_back(json{{"name", r.name}, {"node_count", r.nodeCount}});
                else
                    list.push_back(json{{"name", r.name}, {"path", r.path.u8string()},
                        {"output", r.outputNode}, {"node_count", r.nodeCount}});
            }
            return AgentResponse::Ok(json{{"recipes", std::move(list)}, {"count", recipes.size()}}, ctx.detail);
        });

    registerCmd(
        AgentCommandSpec{"texture.validate", "texture", "Validate a TextureGraph recipe/JSON or ProceduralMaterial definition offline.",
            R"({
                "properties":{
                    "graph":{"type":"object"},
                    "graph_node":{"type":"string"},
                    "materials":{"type":"object"},
                    "recipe":{"type":"string"},
                    "tileable":{"type":"boolean"}
                },
                "type":"object"
            })"_schema,
            AgentPermission::ReadOnly, false},
        [resolveMatsForValidation](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            std::string err;
            std::size_t dispatches = 0;
            std::vector<std::string> requiredInputs, missingInputs;
            json plans;
            if (params.contains("materials") + params.contains("recipe") + params.contains("graph") != 1 ||
                (params.contains("graph_node") && (params.contains("materials") || !params["graph_node"].is_string())) ||
                (params.contains("tileable") && !params["tileable"].is_boolean()))
                return AgentResponse::Fail("invalid_params", "Expected graph, recipe or materials. graph_node applies to graph or recipe only.");
            const bool tileable = params.value("tileable", true);
            if (params.contains("materials"))
            {
                json resolved;
                if (!resolveMatsForValidation(params["materials"], resolved, err) ||
                    !MeshGen::ValidateProceduralMaterials(resolved, err, &dispatches, &requiredInputs, &plans,
                        ctx.detail == AgentDetailLevel::Full, &missingInputs))
                {
                    return AgentResponse::Fail("validation_failed", err);
                }
            }
            else if (!MeshGen::ValidateTextureGraphRequest(params, tileable, dispatches, err, &requiredInputs))
                return AgentResponse::Fail("validation_failed", err);
            json result = {{"valid", true}, {"dispatches", dispatches}, {"required_inputs", requiredInputs},
                {"missing_inputs", params.contains("materials") ? missingInputs : requiredInputs}};
            if (!params.contains("materials"))
                result["tileable"] = tileable;
            else
                result["plans"] = std::move(plans);
            return AgentResponse::Ok(std::move(result), ctx.detail);
        });

    inspectNode_ = ScopedInspectNode(InspectHub::Get(), "scene",
        "Unified 3D scene hierarchy, nodes, components, and world transforms.",
        [this](AgentDetailLevel detail) -> json { return BuildInspectValue(detail); },
        [this](AgentDetailLevel detail, std::string_view path) -> json { return BuildInspectValue(detail, path); });

    checkpointProvider_ = ScopedCheckpointProvider(CheckpointRegistry::Get(), "scene",
        CheckpointProvider{
            [this]() -> json { return scene_.Serialize(AgentDetailLevel::Full); },
            [this](const json& data, std::string& error) -> bool {
                if (!scene_.Deserialize(data, error))
                    return false;
                // Saved node IDs may refer to different objects after a checkpoint restore.
                undoStack_.clear();
                redoStack_.clear();
                if (hooks_.onSceneMutated)
                    hooks_.onSceneMutated("checkpoint.restore");
                return true;
            },
        });
}

void SceneAgentBridge::Detach()
{
    inspectNode_.Reset();
    checkpointProvider_.Reset();
    if (server_)
    {
        for (const auto& cmd : registeredCommands_)
            server_->UnregisterCommand(cmd);
    }
    registeredCommands_.clear();
    terrainPhysicsState_.reset();
    diagnostics_.reset();
    server_ = nullptr;
}

} // namespace Aurora
