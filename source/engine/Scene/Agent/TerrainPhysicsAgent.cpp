#include "Core/stdheader.h"
#include "Scene/Agent/SceneAgentBridge.h"

#include "Core/Reflection.h"
#include "Physics/PhysicsTypes.h"
#include "Physics/PhysicsWorld.h"
#include "Render/Terrain/TerrainGenerator.h"
#include "Render/Terrain/TerrainFeatures.h"
#include "Resource/AssetCatalog.h"
#include "Resource/TextureSource.h"
#include "Scene/ColliderComponent.h"
#include "Scene/SceneComponents.h"
#include "Scene/TerrainComponent.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Aurora
{

struct SceneAgentBridge::TerrainPhysicsState
{
    struct CachedTerrainField
    {
        std::uint64_t signature = 0;
        std::shared_ptr<const TerrainCpuField> field;
    };

    std::unique_ptr<PhysicsWorld> fallbackPhysicsWorld;
    std::unordered_map<NodeId, CachedTerrainField> cpuFieldCache;
};

void SceneAgentBridge::TerrainPhysicsStateDeleter::operator()(TerrainPhysicsState* ptr) const noexcept
{
    delete ptr;
}

namespace
{

using nlohmann::json;

constexpr std::size_t kMaxTerrainSamples = 4096u;
// Reserve space for protocol metadata when returning generated path profiles.
constexpr std::size_t kTerrainReplyBudget = 4u * 1024u * 1024u - 4096u;
constexpr const char* kTerrainMasks[] = {
    "mountain", "ridge", "road", "road_shoulder", "riverbed", "riverbank",
    "flow", "channel", "divide", "erosion", "deposition", "vegetation_exclusion",
};
constexpr std::size_t kMaxPhysicsBatchRays = 1024u;
constexpr std::size_t kMaxDropPoints = 1024u;

std::string ToLowerAscii(std::string_view input)
{
    std::string out(input);
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

const char* SourceKindName(TextureSourceKind kind)
{
    switch (kind)
    {
    case TextureSourceKind::Constant: return "constant";
    case TextureSourceKind::File: return "file";
    case TextureSourceKind::CatalogAsset: return "catalog";
    case TextureSourceKind::Procedural: return "procedural";
    default: return "unknown";
    }
}

std::uint64_t HashCombine64(std::uint64_t seed, std::uint64_t v)
{
    seed ^= v + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    return seed;
}

std::uint64_t HashFloatBits(float f)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    return static_cast<std::uint64_t>(bits);
}

std::uint64_t ComputeTerrainSignature(const SceneNode& node, const TerrainComponent& terrain)
{
    const Vector3f wp = node.WorldPosition();
    std::uint64_t sig = 0x54524E31ULL;
    sig = HashCombine64(sig, terrain.terrainRevision_);
    sig = HashCombine64(sig, HashFloatBits(wp.x));
    sig = HashCombine64(sig, HashFloatBits(wp.y));
    sig = HashCombine64(sig, HashFloatBits(wp.z));
    return sig;
}

json Vec3ToJson(const Vector3f& v)
{
    return json::array({v.x, v.y, v.z});
}

json QuatToJson(const Quaternionf& q)
{
    return json::array({q.x, q.y, q.z, q.w});
}

bool ParseVec2Json(const json& v, Vector2f& out, std::string& error)
{
    if (!v.is_array() || v.size() < 2 || !v[0].is_number() || !v[1].is_number())
    {
        error = "Expected [x, y] numeric array.";
        return false;
    }
    const double x = v[0].get<double>();
    const double y = v[1].get<double>();
    if (!std::isfinite(x) || !std::isfinite(y))
    {
        error = "Vector2 components must be finite.";
        return false;
    }
    out = Vector2f(static_cast<float>(x), static_cast<float>(y));
    return true;
}

bool ParseLayerMask(const json& params, std::uint32_t defaultMask, std::uint32_t& outMask, std::string& error)
{
    outMask = defaultMask;
    if (!params.contains("layers") || params["layers"].is_null())
        return true;
    const auto& v = params["layers"];
    if (!v.is_array() || v.empty())
    {
        error = "layers must be a non-empty array of layer names (terrain, static, character, all).";
        return false;
    }
    std::uint32_t mask = 0u;
    for (const auto& item : v)
    {
        if (!item.is_string())
        {
            error = "layers items must be strings.";
            return false;
        }
        const std::string name = ToLowerAscii(item.get<std::string>());
        if (name == "terrain") mask |= kPhysicsMaskTerrain;
        else if (name == "static" || name == "static_prop" || name == "prop") mask |= kPhysicsMaskStatic;
        else if (name == "kinematic") mask |= kPhysicsMaskKinematic;
        else if (name == "character") mask |= kPhysicsMaskCharacter;
        else if (name == "world") mask |= kPhysicsMaskWorld;
        else if (name == "all") mask |= kPhysicsMaskAll;
        else
        {
            error = "Unknown physics layer: " + name;
            return false;
        }
    }
    if (mask == 0u)
    {
        error = "Resolved physics layer mask is empty.";
        return false;
    }
    outMask = mask;
    return true;
}

json SerializeHeightOp(const TerrainHeightOp& op)
{
    json j{{"op", op.op}};
    if (!op.blend.empty() && op.blend != "add")
        j["blend"] = op.blend;
    if (op.op == "domain_warp")
    {
        j["frequency"] = op.frequency;
        j["octaves"] = op.octaves;
        j["strength"] = op.strength;
        if (op.seedOffset != 0) j["seed_offset"] = op.seedOffset;
    }
    else if (op.op == "fbm")
    {
        j["frequency"] = op.frequency;
        j["octaves"] = op.octaves;
        j["lacunarity"] = op.lacunarity;
        j["gain"] = op.gain;
        j["amplitude"] = op.amplitude;
        j["offset"] = op.offset;
        if (op.seedOffset != 0) j["seed_offset"] = op.seedOffset;
    }
    else if (op.op == "ridged")
    {
        j["frequency"] = op.frequency;
        j["octaves"] = op.octaves;
        j["lacunarity"] = op.lacunarity;
        j["gain"] = op.gain;
        j["amplitude"] = op.amplitude;
        j["sharpness"] = op.sharpness;
        if (op.seedOffset != 0) j["seed_offset"] = op.seedOffset;
    }
    else if (op.op == "voronoi")
    {
        j["frequency"] = op.frequency;
        j["amplitude"] = op.amplitude;
        if (op.seedOffset != 0) j["seed_offset"] = op.seedOffset;
    }
    else if (op.op == "terrace")
    {
        j["steps"] = op.steps;
        j["smoothness"] = op.smoothness;
    }
    else if (op.op == "thermal_erosion")
    {
        j["iterations"] = op.iterations;
        j["talus_angle_deg"] = op.talusAngleDeg;
        j["strength"] = op.strength;
    }
    else if (op.op == "flatten_disk")
    {
        j["center_xy"] = {op.centerXY.x, op.centerXY.y};
        j["radius"] = op.radius;
        j["falloff"] = op.falloff;
        j["target_height"] = op.targetHeight;
    }
    else if (op.op == "stamp_hill")
    {
        j["center_xy"] = {op.centerXY.x, op.centerXY.y};
        j["radius"] = op.radius;
        j["falloff"] = op.falloff;
        j["delta_height"] = op.deltaHeight;
    }
    else if (op.op == "flatten_path")
    {
        json pts = json::array();
        for (const auto& pt : op.pointsXY)
            pts.push_back({pt.x, pt.y});
        j["points_xy"] = std::move(pts);
        j["width"] = op.width;
        j["falloff"] = op.falloff;
        j["target_height"] = op.targetHeight;
    }
    else if (op.op == "clamp_remap")
    {
        j["min"] = op.minVal;
        j["max"] = op.maxVal;
        j["exponent"] = op.exponent;
    }
    return j;
}

SceneNode* FindTerrainNode(Scene& scene, const json& params, bool allowCreate, std::string& error)
{
    if (params.contains("node") && !params["node"].is_null())
    {
        SceneNode* node = scene.ResolveNode(params["node"], error);
        if (!node)
        {
            if (allowCreate && params["node"].is_string())
            {
                std::string path = params["node"].get<std::string>();
                if (!path.empty() && path.front() == '/')
                    path.erase(path.begin());
                if (!path.empty() && path.find('/') == std::string::npos)
                {
                    error.clear();
                    SceneNode& created = scene.CreateNode(path);
                    created.AddComponent<TerrainComponent>();
                    return &created;
                }
            }
            return nullptr;
        }
        if (!node->GetComponent<TerrainComponent>())
        {
            if (allowCreate)
            {
                node->AddComponent<TerrainComponent>();
                return node;
            }
            error = "Node does not have a Terrain component: " + node->Path();
            return nullptr;
        }
        return node;
    }

    SceneNode* firstEnabled = nullptr;
    SceneNode* firstAny = nullptr;
    scene.VisitPreOrder([&](SceneNode& node) {
        if (const auto* tc = node.GetComponent<TerrainComponent>())
        {
            if (!firstAny)
                firstAny = &node;
            if (!firstEnabled && node.IsActiveInHierarchy() && tc->IsEnabled())
                firstEnabled = &node;
        }
    });
    if (firstEnabled)
        return firstEnabled;
    if (firstAny)
        return firstAny;
    error = "No Terrain node found in scene.";
    return nullptr;
}

std::vector<SceneNode*> CollectTerrainNodes(Scene& scene, const json& params, std::string& error)
{
    std::vector<SceneNode*> nodes;
    if (params.contains("node") && !params["node"].is_null())
    {
        SceneNode* n = FindTerrainNode(scene, params, false, error);
        if (n)
            nodes.push_back(n);
        return nodes;
    }
    scene.VisitPreOrder([&](SceneNode& node) {
        if (node.GetComponent<TerrainComponent>())
            nodes.push_back(&node);
    });
    return nodes;
}

std::shared_ptr<const TerrainCpuField> BuildCpuTerrainField(const Vector3f& origin,
    TerrainComponent& terrain, std::string& error)
{
    TerrainRecipe recipe;
    if (!ParseTerrainRecipe(terrain, origin, recipe, error))
        return nullptr;

    std::shared_ptr<const TerrainCpuField> field;
    if (recipe.HasLandforms())
    {
        field = BuildSharedTerrainField(recipe, nullptr, error);
        if (!field)
            return nullptr;
    }
    else
    {
        auto base = std::make_shared<TerrainCpuField>();
        if (!GenerateTerrainHeightFieldFromSource(recipe, *base, nullptr, error) ||
            !GenerateTerrainSplatFromSource(recipe, *base, nullptr, error))
            return nullptr;
        field = std::move(base);
    }

    terrain.UpdateRuntimeBounds(field->actualMinZ, field->actualMaxZ, origin.z);
    terrain.buildState_ = "cpu_ready";
    terrain.buildProgress_ = 1.0f;
    return field;
}

json SerializeHit(const Scene& scene, const PhysicsHit& hit)
{
    json res{{"hit", hit.hit}};
    if (!hit.hit)
        return res;

    res["fraction"] = hit.fraction;
    res["distance"] = hit.distance;
    res["point"] = Vec3ToJson(hit.point);
    res["normal"] = Vec3ToJson(hit.normal);
    res["slope_deg"] = hit.slopeDeg;
    res["layer"] = PhysicsLayerName(hit.layer);
    if (hit.nodeId != InvalidNodeId)
    {
        res["node_id"] = hit.nodeId;
        if (const SceneNode* n = scene.FindById(hit.nodeId))
            res["node_path"] = n->Path();
    }
    else
    {
        res["node_id"] = nullptr;
        res["node_path"] = nullptr;
    }
    return res;
}

} // namespace

void SceneAgentBridge::RegisterTerrainAndPhysicsCommands(AgentServer& server)
{
    terrainPhysicsState_.reset(new TerrainPhysicsState());

    auto add = [&](const char* name, const char* category, const char* description, AgentSchema schema,
                   AgentPermission permission, bool supportsDetail, AgentCommandHandler handler) {
        registeredCommands_.push_back(name);
        server.RegisterCommand(
            AgentCommandSpec{name, category, description, std::move(schema), permission, supportsDetail},
            [handler = std::move(handler)](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
                try
                {
                    return handler(params, ctx);
                }
                catch (const json::exception& e)
                {
                    return AgentResponse::Fail("invalid_params", e.what());
                }
                catch (const std::exception& e)
                {
                    return AgentResponse::Fail("command_failed", e.what());
                }
            });
    };

    auto getOrBuildTerrainField = [this](SceneNode& node, TerrainComponent& terrain, bool preferHostFlush,
        std::string& error, bool allowBuild = true) -> std::shared_ptr<const TerrainCpuField> {
        if (hooks_.onGetTerrainField)
        {
            auto field = hooks_.onGetTerrainField(node.Id());
            if (!field && preferHostFlush && hooks_.onFlushTerrain)
            {
                if (!hooks_.onFlushTerrain(true, error))
                    return nullptr;
                field = hooks_.onGetTerrainField(node.Id());
            }
            if (field && field->IsValid())
                return field;
        }
        const std::uint64_t sig = ComputeTerrainSignature(node, terrain);
        auto& cache = terrainPhysicsState_->cpuFieldCache;
        if (const auto it = cache.find(node.Id());
            it != cache.end() && it->second.signature == sig && it->second.field && it->second.field->IsValid())
        {
            return it->second.field;
        }
        if (!allowBuild)
            return nullptr;
        auto built = BuildCpuTerrainField(node.WorldPosition(), terrain, error);
        if (built)
            cache[node.Id()] = {sig, built};
        return built;
    };

    auto makeTerrainFieldProvider = [this, getOrBuildTerrainField]() -> TerrainFieldProvider {
        return [this, getOrBuildTerrainField](NodeId id) -> std::shared_ptr<const TerrainCpuField> {
            SceneNode* node = scene_.FindById(id);
            if (!node)
                return nullptr;
            auto* tc = node->GetComponent<TerrainComponent>();
            if (!tc)
                return nullptr;
            std::string ignoredErr;
            return getOrBuildTerrainField(*node, *tc, false, ignoredErr);
        };
    };

    auto ensurePhysicsWorld = [this, makeTerrainFieldProvider](std::string& error,
        bool usePreparedField = false) -> PhysicsWorld* {
        if (hooks_.onGetPhysicsWorld)
        {
            if (PhysicsWorld* hostWorld = hooks_.onGetPhysicsWorld(); hostWorld && hostWorld->IsInitialized())
            {
                if (hooks_.onSyncPhysics && !usePreparedField)
                {
                    if (!hooks_.onSyncPhysics(error))
                        return nullptr;
                }
                else if (!hostWorld->SyncFromScene(scene_, makeTerrainFieldProvider(), &error))
                {
                    return nullptr;
                }
                return hostWorld;
            }
        }
        if (!terrainPhysicsState_->fallbackPhysicsWorld)
        {
            auto world = std::make_unique<PhysicsWorld>();
            PhysicsWorldConfig cfg;
            cfg.deterministicSingleThread = true;
            if (!world->Initialize(cfg))
            {
                error = "Failed to initialize fallback PhysicsWorld.";
                return nullptr;
            }
            terrainPhysicsState_->fallbackPhysicsWorld = std::move(world);
        }
        if (!terrainPhysicsState_->fallbackPhysicsWorld->SyncFromScene(scene_, makeTerrainFieldProvider(), &error))
            return nullptr;
        return terrainPhysicsState_->fallbackPhysicsWorld.get();
    };

    // Build a detached candidate. Invalid input and missing resources must leave
    // both the scene and the undo/redo stacks intact.
    auto applyTerrainEdit = [this, ensurePhysicsWorld](const json& params, SceneNode*& node,
        TerrainComponent& candidate, bool sync, const char* reason) -> AgentResponse {
        std::string error;
        const Vector3f origin = node ? node->WorldPosition() : scene_.Root().WorldPosition();
        TerrainRecipe recipe;
        if (!ParseTerrainRecipe(candidate, origin, recipe, error))
            return AgentResponse::Fail("invalid_params", error);
        candidate.MarkTerrainDirty();

        SceneAgentHooks::CommitTerrainEdit commit;
        std::shared_ptr<const TerrainCpuField> field;
        if (sync)
        {
            if (hooks_.onPrepareTerrainEdit)
            {
                if (!hooks_.onPrepareTerrainEdit(candidate, origin, field, commit, error))
                    return AgentResponse::Fail("terrain_build_failed", error);
            }
            else
                field = BuildCpuTerrainField(origin, candidate, error);
            if (!field || !field->IsValid())
                return AgentResponse::Fail("terrain_build_failed", error);
        }

        json before = CaptureUndoState();
        const bool creating = !node;
        auto* previous = node ? node->GetComponent<TerrainComponent>() : nullptr;
        std::optional<TerrainComponent> backup;
        if (sync && previous)
            backup.emplace(*previous);
        if (!previous)
        {
            node = FindTerrainNode(scene_, params, true, error);
            if (!node)
                return AgentResponse::Fail("node_not_found", error);
        }
        auto& terrain = *node->GetComponent<TerrainComponent>();
        terrain = std::move(candidate);
        const NodeId id = node->Id();
        scene_.MarkSpatialDirty(id);
        auto& cache = terrainPhysicsState_->cpuFieldCache;
        cache.erase(id);
        if (sync)
        {
            // Physics needs the candidate, not the still-published renderer entry.
            cache[id] = {ComputeTerrainSignature(*node, terrain), std::move(field)};
            if (!ensurePhysicsWorld(error, true))
            {
                cache.erase(id);
                std::string rollbackError;
                if (creating)
                    scene_.DeleteNode(id, true, rollbackError);
                else if (backup)
                {
                    terrain = std::move(*backup);
                    scene_.MarkSpatialDirty(id);
                }
                else
                {
                    node->RemoveComponent<TerrainComponent>();
                    scene_.MarkSpatialDirty(id);
                }
                if (!rollbackError.empty() || !ensurePhysicsWorld(rollbackError))
                    return AgentResponse::Fail("rollback_failed", error, rollbackError);
                return AgentResponse::Fail("terrain_build_failed", error);
            }
            if (commit)
            {
                commit(id, terrain);
                cache.erase(id);
            }
        }
        scene_.BumpRevision(reason);
        CommitExternalEdit(std::move(before), reason);
        return AgentResponse::Ok(json::object());
    };

    // ========================================================================
    // 1. terrain.summary
    // ========================================================================
    add("terrain.summary", "terrain",
        "Summarize terrain, feature masks, timings and VRAM. Full detail includes recipes and world-space path profiles.",
        R"({"properties":{"node":null},"type":"object"})"_schema,
        AgentPermission::ReadOnly, true,
        [this, getOrBuildTerrainField](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            std::string err;
            const auto nodes = CollectTerrainNodes(scene_, params, err);
            if (!err.empty())
                return AgentResponse::Fail("node_not_found", err);

            json items = json::array();
            std::uint64_t totalVram = 0;
            std::uint64_t totalUncomp = 0;
            std::size_t remainingBytes = kTerrainReplyBudget;
            bool pathsTruncated = false;
            for (SceneNode* node : nodes)
            {
                auto* tc = node->GetComponent<TerrainComponent>();
                if (!tc)
                    continue;
                TerrainRecipe recipe;
                std::string parseErr;
                const bool recipeValid = ParseTerrainRecipe(*tc, node->WorldPosition(), recipe, parseErr);

                // Never start a duplicate erosion pass just to poll an in-flight build.
                std::string buildErr;
                auto field = getOrBuildTerrainField(*node, *tc, false, buildErr,
                    tc->buildState_ == "empty" && !hooks_.onGetTerrainField);

                json layerSources = json::array();
                if (recipeValid)
                {
                    for (std::size_t i = 0; i < 4; ++i)
                    {
                        const auto& l = recipe.layers[i];
                        layerSources.push_back(json{
                            {"index", i},
                            {"name", l.name},
                            {"tile_size_m", l.tileSizeM},
                            {"triplanar", l.triplanar},
                            {"albedo", SourceKindName(l.albedoSource.kind)},
                            {"normal", SourceKindName(l.normalSource.kind)},
                            {"orm", SourceKindName(l.ormSource.kind)},
                            {"height", SourceKindName(l.heightSource.kind)},
                        });
                    }
                }

                const double savingsPct = tc->uncompressedEquivalentBytes_ > 0
                    ? (1.0 - static_cast<double>(tc->estimatedVramBytes_) / static_cast<double>(tc->uncompressedEquivalentBytes_)) * 100.0
                    : 0.0;
                totalVram += tc->estimatedVramBytes_;
                totalUncomp += tc->uncompressedEquivalentBytes_;

                json item{
                    {"id", node->Id()},
                    {"name", node->Name()},
                    {"path", node->Path()},
                    {"enabled", tc->IsEnabled()},
                    {"visible", tc->visible_},
                    {"collision_enabled", tc->collisionEnabled_},
                    {"preset", tc->preset_},
                    {"landform_mode", tc->landformMode_},
                    {"seed", tc->seed_},
                    {"world_size_xy", {tc->worldSizeXY_.x, tc->worldSizeXY_.y}},
                    {"height_range", {tc->minHeight_, tc->maxHeight_}},
                    {"actual_height_range", {tc->actualMinHeight_, tc->actualMaxHeight_}},
                    {"heightmap_resolution", ClampTerrainPowerOfTwo(tc->heightmapResolution_)},
                    {"splatmap_resolution", ClampTerrainPowerOfTwo(tc->splatmapResolution_)},
                    {"layer_texture_resolution", ClampTerrainPowerOfTwo(tc->layerTextureResolution_)},
                    {"patch_grid_size", tc->patchGridSize_},
                    {"lod_distance_scale", tc->lodDistanceScale_},
                    {"height_op_count", tc->heightOps_.is_array() ? tc->heightOps_.size() : 0u},
                    {"splat_op_count", tc->splatOps_.is_array() ? tc->splatOps_.size() : 0u},
                    {"feature_count", tc->features_.size()},
                    {"path_count", field ? field->paths.size() : 0u},
                    {"mask_names", json::array()},
                    {"timings_ms", json::object()},
                    {"sources", json{
                        {"height", recipeValid ? SourceKindName(recipe.heightSource.kind) : "invalid"},
                        {"splat", recipeValid ? SourceKindName(recipe.splatSource.kind) : "invalid"},
                        {"macro", recipeValid ? SourceKindName(recipe.macro.source.kind) : "invalid"},
                        {"layers", std::move(layerSources)},
                    }},
                    {"build_state", tc->buildState_},
                    {"build_progress", tc->buildProgress_},
                    {"visible_patches", tc->visiblePatches_},
                    {"rendered_triangles", tc->renderedTriangles_},
                    {"estimated_vram_bytes", tc->estimatedVramBytes_},
                    {"uncompressed_equivalent_bytes", tc->uncompressedEquivalentBytes_},
                    {"compression_savings_pct", savingsPct},
                };

                if (field)
                {
                    for (const auto& mask : field->masks)
                        item["mask_names"].push_back(mask.first);
                    item["timings_ms"] = field->timingsMs;
                }
                if (ctx.detail == AgentDetailLevel::Full)
                {
                    item["height_source"] = tc->heightSource_;
                    item["splat_source"] = tc->splatSource_;
                    item["height_ops"] = tc->heightOps_;
                    item["splat_ops"] = tc->splatOps_;
                    item["features"] = tc->features_;
                    item["erosion"] = tc->erosion_;
                    item["layers"] = tc->layers_;
                    item["macro_variation"] = tc->macroVariation_;
                    item["paths"] = json::array();
                    item["paths_truncated"] = false;
                    const auto bytes = item.dump().size() + 1;
                    if (bytes > remainingBytes)
                        return AgentResponse::Fail("response_too_large", "Full terrain recipe exceeds reply budget.",
                            "Select a single node or request summary detail.");
                    remainingBytes -= bytes;
                    if (field)
                    {
                        for (const auto& path : field->paths)
                        {
                            // Budget for three JSON numbers and separators per point.
                            // Keep complete paths only, so the last point is always the endpoint.
                            const bool variable = path.type == "river" && path.featureIndex < recipe.features.size() &&
                                recipe.features[path.featureIndex].mode == "auto";
                            const size_t pathBytes = 192 + (!path.sectionScales.empty() ? 132 : variable ? 106 : 80) * path.points.size();
                            if (pathBytes > remainingBytes)
                            {
                                item["paths_truncated"] = true;
                                pathsTruncated = true;
                                break;
                            }
                            remainingBytes -= pathBytes;
                            json points = json::array();
                            for (const auto& p : path.points)
                                points.push_back(Vec3ToJson(p));
                            item["paths"].push_back({
                                {"type", path.type}, {"feature_index", path.featureIndex},
                                {"width", path.width}, {"depth", path.depth}, {"points", std::move(points)},
                            });
                            if (!path.sectionScales.empty())
                            {
                                item["paths"].back()["section_scales"] = path.sectionScales;
                                item["paths"].back()["depth_scales"] = path.depthScales;
                            }
                            else if (variable)
                                item["paths"].back()["section_scales"] = RiverSectionScales(*field, path);
                        }
                    }
                }
                items.push_back(std::move(item));
            }

            const bool summary = ctx.detail == AgentDetailLevel::Summary;
            std::vector<std::string> omitted;
            if (summary)
                omitted = {"terrains.height_ops", "terrains.splat_ops", "terrains.features", "terrains.erosion",
                    "terrains.paths", "terrains.layers", "terrains.macro_variation"};
            else if (pathsTruncated)
                omitted = {"terrains.paths"};
            return AgentResponse::Ok(json{
                {"count", items.size()},
                {"total_vram_bytes", totalVram},
                {"total_uncompressed_equivalent_bytes", totalUncomp},
                {"terrains", std::move(items)},
            }, ctx.detail, summary || pathsTruncated, std::move(omitted));
        });

    // ========================================================================
    // 2. terrain.sample
    // ========================================================================
    add("terrain.sample", "terrain",
        "Sample world height, normal, slope, splat weights and optional feature masks at 1..4096 XY points.",
        AgentSchema::Deferred([] {
            auto schema = json::parse(R"({
                "properties":{"node":null,"points":{"minItems":1,"type":"array"}},
                "required":["points"],
                "type":"object"
            })");
            schema["properties"]["points"]["maxItems"] = kMaxTerrainSamples;
            schema["properties"]["masks"] = {
                {"type", "array"}, {"maxItems", std::size(kTerrainMasks)},
                {"items", {{"type", "string"}, {"enum", kTerrainMasks}}},
            };
            return schema;
        }),
        AgentPermission::ReadOnly, false,
        [this, getOrBuildTerrainField](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("points") || !params["points"].is_array() ||
                params["points"].empty() || params["points"].size() > kMaxTerrainSamples)
            {
                return AgentResponse::Fail("invalid_params", "Expected 'points' array with 1 to 4096 [x, y] items.");
            }
            std::string err;
            std::vector<std::string> masks;
            if (params.contains("masks"))
            {
                const auto& names = params["masks"];
                if (!names.is_array() || names.size() > std::size(kTerrainMasks) ||
                    !ReflectionDetail::ParseStringList(names, masks, err))
                    return AgentResponse::Fail("invalid_params", "Expected an array of terrain mask names.");
                for (const auto& name : masks)
                {
                    if (std::find(std::begin(kTerrainMasks), std::end(kTerrainMasks), name) == std::end(kTerrainMasks))
                        return AgentResponse::Fail("invalid_params", "Unknown terrain mask: " + name);
                }
            }
            SceneNode* node = FindTerrainNode(scene_, params, false, err);
            if (!node)
                return AgentResponse::Fail("node_not_found", err);
            auto* tc = node->GetComponent<TerrainComponent>();
            auto field = getOrBuildTerrainField(*node, *tc, true, err);
            if (!field || !field->IsValid())
                return AgentResponse::Fail("terrain_eval_failed", err.empty() ? "Terrain heightfield unavailable." : err);

            json samples = json::array();
            for (const auto& ptJson : params["points"])
            {
                Vector2f xy;
                if (!ParseVec2Json(ptJson, xy, err))
                    return AgentResponse::Fail("invalid_params", err);
                const TerrainSampleResult s = field->SampleAll(xy.x, xy.y);
                samples.push_back(json{
                    {"point", {xy.x, xy.y}},
                    {"inside", s.inside},
                    {"height", s.height},
                    {"z", s.height},
                    {"normal", Vec3ToJson(s.normal)},
                    {"slope_deg", s.slopeDeg},
                    {"splat_weights", {s.splatWeights[0], s.splatWeights[1], s.splatWeights[2], s.splatWeights[3]}},
                    {"dominant_layer", s.dominantLayer},
                });
                for (const auto& name : masks)
                    samples.back()["masks"][name] = s.inside ? field->SampleMask(name, xy.x, xy.y) : 0.0f;
            }
            if (samples.size() > 3072 && !masks.empty() && samples.dump().size() > kTerrainReplyBudget)
                return AgentResponse::Fail("response_too_large", "Terrain samples exceed reply budget.",
                    "Request fewer XY points or fewer masks.");
            return AgentResponse::Ok(json{
                {"node_id", node->Id()},
                {"node_path", node->Path()},
                {"count", samples.size()},
                {"samples", std::move(samples)},
            });
        });

    // ========================================================================
    // 3. terrain.set_recipe
    // ========================================================================
    add("terrain.set_recipe", "terrain",
        "Atomically update terrain procedural recipe or external texture sources, push undo snapshot, and optionally rebuild synchronously.",
        R"({
            "properties":{
                "cast_shadow":{"type":"boolean"},
                "collision_enabled":{"type":"boolean"},
                "create_if_missing":{"type":"boolean"},
                "erosion":{"type":"object"},
                "features":{"type":"array"},
                "height_ops":{"type":"array"},
                "height_source":{"type":"object"},
                "heightmap_resolution":{"type":"integer"},
                "landform_mode":{"type":"string","enum":["classic","watershed"]},
                "layer_texture_resolution":{"type":"integer"},
                "layers":{"type":"array"},
                "lod_distance_scale":{"type":"number"},
                "lod_morph_start":{"type":"number"},
                "macro_variation":{"type":"object"},
                "max_height":{"type":"number"},
                "min_height":{"type":"number"},
                "node":null,
                "patch_grid_size":{"type":"integer"},
                "preset":{"type":"string"},
                "receive_shadow":{"type":"boolean"},
                "recipe":{"type":"object"},
                "seed":{"type":"integer"},
                "splat_ops":{"type":"array"},
                "splat_source":{"type":"object"},
                "splatmap_resolution":{"type":"integer"},
                "sync":{"type":"boolean"},
                "triplanar_slope_max_deg":{"type":"number"},
                "triplanar_slope_min_deg":{"type":"number"},
                "visible":{"type":"boolean"},
                "wireframe":{"type":"boolean"},
                "world_size_xy":{"type":"array"}
            },
            "type":"object"
        })"_schema,
        AgentPermission::RuntimeMutate, false,
        [this, applyTerrainEdit](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (params.contains("sync") && !params["sync"].is_boolean())
                return AgentResponse::Fail("invalid_params", "sync must be a boolean.");
            if (params.contains("create_if_missing") && !params["create_if_missing"].is_boolean())
                return AgentResponse::Fail("invalid_params", "create_if_missing must be a boolean.");
            if (params.contains("recipe") && !params["recipe"].is_object())
                return AgentResponse::Fail("invalid_params", "recipe must be a JSON object.");

            const bool sync = params.value("sync", true);
            const bool createIfMissing = params.value("create_if_missing", false);

            static const std::set<std::string> kRecipeKeys{
                "enabled", "visible", "cast_shadow", "receive_shadow", "collision_enabled", "wireframe",
                "world_size_xy", "min_height", "max_height",
                "heightmap_resolution", "splatmap_resolution", "layer_texture_resolution",
                "patch_grid_size", "lod_distance_scale", "lod_morph_start",
                "triplanar_slope_min_deg", "triplanar_slope_max_deg",
                "seed", "preset", "landform_mode", "height_source", "splat_source",
                "height_ops", "splat_ops", "features", "erosion", "layers", "macro_variation",
            };

            json patch = json::object();
            if (params.contains("recipe"))
            {
                for (auto it = params["recipe"].begin(); it != params["recipe"].end(); ++it)
                {
                    if (kRecipeKeys.count(it.key()))
                        patch[it.key()] = it.value();
                }
            }
            for (auto it = params.begin(); it != params.end(); ++it)
            {
                if (kRecipeKeys.count(it.key()))
                    patch[it.key()] = it.value();
            }
            if (patch.empty())
                return AgentResponse::Fail("invalid_params", "No terrain recipe fields provided.");

            std::string err;
            SceneNode* node = nullptr;
            if (createIfMissing && params.contains("node") && !params["node"].is_null())
            {
                node = scene_.ResolveNode(params["node"], err);
                err.clear();
            }
            else
            {
                node = FindTerrainNode(scene_, params, false, err);
                if (!node)
                    return AgentResponse::Fail("node_not_found", err);
            }

            const auto startTime = std::chrono::steady_clock::now();
            auto* current = node ? node->GetComponent<TerrainComponent>() : nullptr;
            TerrainComponent candidate = current ? *current : TerrainComponent{};
            if (!candidate.ApplyPatch(patch, false, err))
                return AgentResponse::Fail("invalid_params", err);
            auto result = applyTerrainEdit(params, node, candidate, sync, "terrain.set_recipe");
            if (!result.ok)
                return result;
            const auto* tc = node->GetComponent<TerrainComponent>();

            const double elapsedMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - startTime).count();

            return AgentResponse::Ok(json{
                {"node_id", node->Id()},
                {"node_path", node->Path()},
                {"revision", server_ ? server_->Revision() : scene_.Revision()},
                {"scene_revision", scene_.Revision()},
                {"preset", tc->preset_},
                {"landform_mode", tc->landformMode_},
                {"seed", tc->seed_},
                {"synced", sync},
                {"actual_height_range", {tc->actualMinHeight_, tc->actualMaxHeight_}},
                {"build_state", tc->buildState_},
                {"elapsed_ms", elapsedMs},
            });
        });

    // ========================================================================
    // 4. terrain.sculpt
    // ========================================================================
    add("terrain.sculpt", "terrain",
        "Append a road, river, mountain_range, sculpt or paint operation and optionally rebuild. Use set_recipe for erosion.",
        R"({
            "properties":{
                "bank_layer":{"type":"integer"},
                "bed_layer":{"type":"integer"},
                "blend":{"type":"string"},
                "branches":{"type":"integer"},
                "center":{"type":"array"},
                "center_xy":{"type":"array"},
                "delta_height":{"type":"number"},
                "depth":{"type":"number"},
                "end_xy":{"type":"array"},
                "falloff":{"type":"number"},
                "height":{"type":"number"},
                "iterations":{"type":"integer"},
                "layer":{"type":"integer"},
                "left_slope":{"type":"number"},
                "max_slope_deg":{"type":"number"},
                "mode":{"type":"string","enum":["auto","manual"]},
                "node":null,
                "op":{"type":"string"},
                "points":{"type":"array"},
                "points_xy":{"type":"array"},
                "profile":{"type":"string"},
                "radius":{"type":"number"},
                "right_slope":{"type":"number"},
                "seed_offset":{"type":"integer"},
                "shoulder":{"type":"number"},
                "smoothness":{"type":"number"},
                "start_xy":{"type":"array"},
                "steps":{"type":"integer"},
                "strength":{"type":"number"},
                "sync":{"type":"boolean"},
                "talus_angle_deg":{"type":"number"},
                "target_height":{"type":"number"},
                "threshold_area":{"type":"number"},
                "weight":{"type":"number"},
                "width":{"type":"number"}
            },
            "required":["op"],
            "type":"object"
        })"_schema,
        AgentPermission::RuntimeMutate, false,
        [this, applyTerrainEdit](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("op") || !params["op"].is_string())
                return AgentResponse::Fail("invalid_params", "Expected string 'op'.");
            if (params.contains("sync") && !params["sync"].is_boolean())
                return AgentResponse::Fail("invalid_params", "sync must be a boolean.");

            const std::string opKind = ToLowerAscii(params["op"].get<std::string>());
            const bool isSplatOp = (opKind == "paint_disk" || opKind == "paint_path");
            const bool isFeature = opKind == "road" || opKind == "river" || opKind == "mountain_range";
            static const std::set<std::string> kAllowedHeightOps{
                "flatten_disk", "stamp_hill", "flatten_path", "terrace", "thermal_erosion",
                "fbm", "ridged", "voronoi", "domain_warp", "clamp_remap",
            };
            if (!isFeature && !isSplatOp && !kAllowedHeightOps.count(opKind))
                return AgentResponse::Fail("invalid_params", "Unsupported sculpt op: " + opKind);

            std::string err;
            SceneNode* node = FindTerrainNode(scene_, params, false, err);
            if (!node)
                return AgentResponse::Fail("node_not_found", err);
            TerrainComponent candidate = *node->GetComponent<TerrainComponent>();

            json opDoc{{"op", opKind}};
            auto readCenter = [&]() -> bool {
                const json* c = params.contains("center_xy") ? &params["center_xy"]
                    : (params.contains("center") ? &params["center"] : nullptr);
                if (!c)
                {
                    err = opKind + " requires 'center_xy' (or 'center') [x, y].";
                    return false;
                }
                Vector2f xy;
                if (!ParseVec2Json(*c, xy, err))
                    return false;
                opDoc["center_xy"] = {xy.x, xy.y};
                return true;
            };
            auto readPoints = [&]() -> bool {
                const json* pts = params.contains("points_xy") ? &params["points_xy"]
                    : (params.contains("points") ? &params["points"] : nullptr);
                if (!pts || !pts->is_array() || pts->size() < 2)
                {
                    err = opKind + " requires 'points_xy' (or 'points') array with at least 2 [x, y] points.";
                    return false;
                }
                json outPts = json::array();
                for (const auto& pt : *pts)
                {
                    Vector2f xy;
                    if (!ParseVec2Json(pt, xy, err))
                        return false;
                    outPts.push_back({xy.x, xy.y});
                }
                opDoc["points_xy"] = std::move(outPts);
                return true;
            };

            if (opKind == "flatten_disk" || opKind == "stamp_hill" || opKind == "paint_disk")
            {
                if (!readCenter())
                    return AgentResponse::Fail("invalid_params", err);
            }
            if (opKind == "flatten_path" || opKind == "paint_path")
            {
                if (!readPoints())
                    return AgentResponse::Fail("invalid_params", err);
            }

            if (isFeature)
            {
                opDoc = json{{"type", opKind}};
                for (const char* k : {"mode", "profile", "points_xy", "start_xy", "end_xy", "seed_offset",
                    "width", "falloff", "shoulder", "layer", "bed_layer", "bank_layer", "max_slope_deg",
                    "depth", "height", "branches", "threshold_area", "left_slope", "right_slope"})
                {
                    if (params.contains(k))
                        opDoc[k] = params[k];
                }
                if (params.contains("points") && !opDoc.contains("points_xy"))
                    opDoc["points_xy"] = params["points"];
            }
            else if (isSplatOp)
            {
                if (!params.contains("layer") || !params["layer"].is_number_integer())
                    return AgentResponse::Fail("invalid_params", opKind + " requires integer 'layer' in [0, 3].");
                const int layer = params["layer"].get<int>();
                if (layer < 0 || layer > 3)
                    return AgentResponse::Fail("invalid_params", "layer must be in [0, 3].");
                opDoc["layer"] = layer;
                if (params.contains("radius")) opDoc["radius"] = params["radius"];
                if (params.contains("falloff")) opDoc["falloff"] = params["falloff"];
                if (params.contains("width")) opDoc["width"] = params["width"];
                if (params.contains("strength")) opDoc["strength"] = params["strength"];
            }
            else
            {
                for (const char* k : {"blend", "frequency", "octaves", "lacunarity", "gain",
                    "amplitude", "offset", "sharpness", "strength", "smoothness", "steps",
                    "iterations", "talus_angle_deg", "radius", "falloff", "target_height",
                    "delta_height", "weight", "width", "min", "max", "exponent", "seed_offset"})
                {
                    if (params.contains(k))
                        opDoc[k] = params[k];
                }
            }

            const bool sync = params.value("sync", true);
            const auto startTime = std::chrono::steady_clock::now();

            if (isFeature)
                candidate.features_.push_back(opDoc);
            else if (isSplatOp)
            {
                if (!candidate.splatOps_.is_array())
                    candidate.splatOps_ = json::array();
                candidate.splatOps_.push_back(opDoc);
            }
            else
            {
                if (!candidate.heightOps_.is_array())
                    candidate.heightOps_ = json::array();

                // Materialize preset base ops before appending the first sculpt op so existing
                // preset terrain (e.g. nordic_hills) is preserved and modified non-destructively.
                if (candidate.heightOps_.empty())
                {
                    TerrainRecipe curRecipe;
                    std::string parseErr;
                    if (ParseTerrainRecipe(candidate, node->WorldPosition(), curRecipe, parseErr) &&
                        curRecipe.heightSource.kind == TextureSourceKind::Procedural &&
                        curRecipe.preset != "custom" && curRecipe.preset != "flat")
                    {
                        const auto presetOps = ResolveEffectiveHeightOps(curRecipe);
                        for (const auto& baseOp : presetOps)
                            candidate.heightOps_.push_back(SerializeHeightOp(baseOp));
                    }
                }
                candidate.heightOps_.push_back(opDoc);
            }
            auto result = applyTerrainEdit(params, node, candidate, sync, "terrain.sculpt");
            if (!result.ok)
                return result;
            const auto* tc = node->GetComponent<TerrainComponent>();

            const double elapsedMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - startTime).count();

            return AgentResponse::Ok(json{
                {"node_id", node->Id()},
                {"node_path", node->Path()},
                {"op", opKind},
                {"kind", isFeature ? "feature" : (isSplatOp ? "splat" : "height")},
                {"feature_count", tc->features_.size()},
                {"height_op_count", tc->heightOps_.is_array() ? tc->heightOps_.size() : 0u},
                {"splat_op_count", tc->splatOps_.is_array() ? tc->splatOps_.size() : 0u},
                {"revision", server_ ? server_->Revision() : scene_.Revision()},
                {"scene_revision", scene_.Revision()},
                {"actual_height_range", {tc->actualMinHeight_, tc->actualMaxHeight_}},
                {"synced", sync},
                {"elapsed_ms", elapsedMs},
            });
        });

    // ========================================================================
    // 5. terrain.flush
    // ========================================================================
    add("terrain.flush", "terrain",
        "Block until all in-flight async terrain texture loads, builds and worker compressions finish and upload to GPU.",
        R"({"properties":{"node":null},"type":"object"})"_schema,
        AgentPermission::RuntimeMutate, false,
        [this, getOrBuildTerrainField, ensurePhysicsWorld](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            const auto nodes = CollectTerrainNodes(scene_, params, err);
            if (!err.empty())
                return AgentResponse::Fail("node_not_found", err);

            const auto startTime = std::chrono::steady_clock::now();
            if (hooks_.onFlushTerrain)
            {
                if (!hooks_.onFlushTerrain(true, err))
                    return AgentResponse::Fail("terrain_flush_failed", err);
            }

            json flushed = json::array();
            std::uint64_t totalVram = 0;
            std::uint64_t totalUncomp = 0;
            for (SceneNode* node : nodes)
            {
                auto* tc = node->GetComponent<TerrainComponent>();
                if (!tc)
                    continue;
                std::string evalErr;
                auto field = getOrBuildTerrainField(*node, *tc, false, evalErr);
                if (!field)
                    return AgentResponse::Fail("terrain_flush_failed", evalErr);
                if (!hooks_.onFlushTerrain)
                {
                    tc->buildState_ = "ready";
                    tc->buildProgress_ = 1.0f;
                }
                totalVram += tc->estimatedVramBytes_;
                totalUncomp += tc->uncompressedEquivalentBytes_;
                flushed.push_back(json{
                    {"id", node->Id()},
                    {"path", node->Path()},
                    {"build_state", tc->buildState_},
                    {"build_progress", tc->buildProgress_},
                    {"actual_height_range", {tc->actualMinHeight_, tc->actualMaxHeight_}},
                    {"estimated_vram_bytes", tc->estimatedVramBytes_},
                    {"uncompressed_equivalent_bytes", tc->uncompressedEquivalentBytes_},
                });
            }

            if (!ensurePhysicsWorld(err))
                return AgentResponse::Fail("terrain_flush_failed", err);

            const double elapsedMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - startTime).count();

            return AgentResponse::Ok(json{
                {"count", flushed.size()},
                {"total_vram_bytes", totalVram},
                {"total_uncompressed_equivalent_bytes", totalUncomp},
                {"elapsed_ms", elapsedMs},
                {"terrains", std::move(flushed)},
            });
        });

    // ========================================================================
    // 6. physics.status
    // ========================================================================
    add("physics.status", "physics",
        "Inspect Jolt physics world status, terrain collider resolution, static/instance bodies and character state.",
        R"({"properties":{},"type":"object"})"_schema,
        AgentPermission::ReadOnly, false,
        [this, ensurePhysicsWorld](const json&, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            PhysicsWorld* world = ensurePhysicsWorld(err);
            if (!world)
                return AgentResponse::Fail("physics_unavailable", err);

            const PhysicsWorldStats st = world->Stats();
            json res{
                {"initialized", st.initialized},
                {"deterministic_single_thread", st.deterministicSingleThread},
                {"has_default_ground_plane", st.hasDefaultGroundPlane},
                {"terrain_body_count", st.terrainBodyCount},
                {"terrain_sample_resolution", st.terrainSampleResolution},
                {"kinematic_body_count", st.kinematicBodyCount},
                {"static_body_count", st.staticBodyCount},
                {"instance_collider_count", st.instanceColliderCount},
                {"shared_asset_shape_count", st.sharedAssetShapeCount},
                {"total_body_count", st.totalBodyCount},
                {"last_sync_ms", st.lastSyncMs},
            };
            if (hooks_.onQueryCharacterPhysics)
                res["character"] = hooks_.onQueryCharacterPhysics();
            return AgentResponse::Ok(std::move(res));
        });

    // ========================================================================
    // 7. physics.raycast
    // ========================================================================
    add("physics.raycast", "physics",
        "Cast a single ray or a batch of rays (1..1024) against Jolt physics terrain and static colliders.",
        AgentSchema::Deferred([] {
            auto schema = json::parse(R"({
                "properties":{
                    "direction":{"type":"array"},
                    "ignore_node":null,
                    "layers":{"type":"array"},
                    "max_distance":{"type":"number"},
                    "origin":{"type":"array"},
                    "rays":{"minItems":1,"type":"array"}
                },
                "type":"object"
            })");
            schema["properties"]["rays"]["maxItems"] = kMaxPhysicsBatchRays;
            return schema;
        }),
        AgentPermission::ReadOnly, false,
        [this, ensurePhysicsWorld](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            PhysicsWorld* world = ensurePhysicsWorld(err);
            if (!world)
                return AgentResponse::Fail("physics_unavailable", err);

            std::uint32_t defaultMask = kPhysicsMaskWorld;
            if (!ParseLayerMask(params, kPhysicsMaskWorld, defaultMask, err))
                return AgentResponse::Fail("invalid_params", err);

            NodeId defaultIgnore = InvalidNodeId;
            if (params.contains("ignore_node") && !params["ignore_node"].is_null())
            {
                const SceneNode* ign = scene_.ResolveNode(params["ignore_node"], err);
                if (!ign)
                    return AgentResponse::Fail("node_not_found", err);
                defaultIgnore = ign->Id();
            }

            double defaultDistance = 1000.0;
            if (params.contains("max_distance") &&
                !ReflectionDetail::ParseDouble(params["max_distance"], defaultDistance, 1e-4, 1e6, err))
                return AgentResponse::Fail("invalid_params", err);

            if (params.contains("rays"))
            {
                if (!params["rays"].is_array() || params["rays"].empty() ||
                    params["rays"].size() > kMaxPhysicsBatchRays)
                {
                    return AgentResponse::Fail("invalid_params", "rays must be an array of 1 to 1024 ray objects.");
                }
                json results = json::array();
                std::size_t hitCount = 0;
                for (const auto& item : params["rays"])
                {
                    if (!item.is_object())
                        return AgentResponse::Fail("invalid_params", "Each rays[] item must be an object.");
                    Vector3f origin, dir;
                    if (!item.contains("origin") ||
                        !ReflectionDetail::ParseVec3(item["origin"], origin, std::nullopt, std::nullopt, err))
                        return AgentResponse::Fail("invalid_params", "Ray origin invalid: " + err);
                    if (!item.contains("direction") ||
                        !ReflectionDetail::ParseVec3(item["direction"], dir, std::nullopt, std::nullopt, err))
                        return AgentResponse::Fail("invalid_params", "Ray direction invalid: " + err);
                    double maxDist = defaultDistance;
                    if (item.contains("max_distance") &&
                        !ReflectionDetail::ParseDouble(item["max_distance"], maxDist, 1e-4, 1e6, err))
                        return AgentResponse::Fail("invalid_params", err);
                    std::uint32_t mask = defaultMask;
                    if (!ParseLayerMask(item, defaultMask, mask, err))
                        return AgentResponse::Fail("invalid_params", err);
                    NodeId ignoreId = defaultIgnore;
                    if (item.contains("ignore_node") && !item["ignore_node"].is_null())
                    {
                        const SceneNode* ign = scene_.ResolveNode(item["ignore_node"], err);
                        if (!ign)
                            return AgentResponse::Fail("node_not_found", err);
                        ignoreId = ign->Id();
                    }

                    PhysicsHit hit;
                    world->Raycast(origin, dir, static_cast<float>(maxDist), mask, hit, ignoreId);
                    if (hit.hit)
                        ++hitCount;
                    results.push_back(SerializeHit(scene_, hit));
                }
                return AgentResponse::Ok(json{
                    {"count", results.size()},
                    {"hit_count", hitCount},
                    {"results", std::move(results)},
                });
            }

            Vector3f origin, dir;
            if (!params.contains("origin") ||
                !ReflectionDetail::ParseVec3(params["origin"], origin, std::nullopt, std::nullopt, err))
                return AgentResponse::Fail("invalid_params", "Expected numeric [x,y,z] 'origin': " + err);
            if (!params.contains("direction") ||
                !ReflectionDetail::ParseVec3(params["direction"], dir, std::nullopt, std::nullopt, err))
                return AgentResponse::Fail("invalid_params", "Expected numeric [x,y,z] 'direction': " + err);
            PhysicsHit hit;
            world->Raycast(origin, dir, static_cast<float>(defaultDistance), defaultMask, hit, defaultIgnore);
            return AgentResponse::Ok(SerializeHit(scene_, hit));
        });

    // ========================================================================
    // 8. physics.sweep
    // ========================================================================
    add("physics.sweep", "physics",
        "Sweep a sphere, capsule, or box shape from 'from' to 'to' against Jolt physics colliders.",
        R"({
            "properties":{
                "from":{"type":"array"},
                "half_extents":{"type":"array"},
                "height":{"type":"number"},
                "ignore_node":null,
                "layers":{"type":"array"},
                "radius":{"type":"number"},
                "shape":{"enum":["sphere","capsule","box"],"type":"string"},
                "to":{"type":"array"}
            },
            "required":["from","to"],
            "type":"object"
        })"_schema,
        AgentPermission::ReadOnly, false,
        [this, ensurePhysicsWorld](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            PhysicsWorld* world = ensurePhysicsWorld(err);
            if (!world)
                return AgentResponse::Fail("physics_unavailable", err);

            Vector3f from, to;
            if (!params.contains("from") ||
                !ReflectionDetail::ParseVec3(params["from"], from, std::nullopt, std::nullopt, err))
                return AgentResponse::Fail("invalid_params", "Expected [x,y,z] 'from': " + err);
            if (!params.contains("to") ||
                !ReflectionDetail::ParseVec3(params["to"], to, std::nullopt, std::nullopt, err))
                return AgentResponse::Fail("invalid_params", "Expected [x,y,z] 'to': " + err);

            const std::string shapeKind = ToLowerAscii(params.value("shape", "sphere"));
            PhysicsSweepShape sweepShape;
            if (shapeKind == "sphere")
            {
                double radius = 0.25;
                if (params.contains("radius") &&
                    !ReflectionDetail::ParseDouble(params["radius"], radius, 0.01, 50.0, err))
                    return AgentResponse::Fail("invalid_params", err);
                sweepShape = PhysicsSweepShape::Sphere(static_cast<float>(radius));
            }
            else if (shapeKind == "capsule")
            {
                double radius = 0.32;
                double height = 1.75;
                if (params.contains("radius") &&
                    !ReflectionDetail::ParseDouble(params["radius"], radius, 0.01, 50.0, err))
                    return AgentResponse::Fail("invalid_params", err);
                if (params.contains("height") &&
                    !ReflectionDetail::ParseDouble(params["height"], height, radius * 2.0 + 0.01, 100.0, err))
                    return AgentResponse::Fail("invalid_params", err);
                sweepShape = PhysicsSweepShape::Capsule(static_cast<float>(radius), static_cast<float>(height));
            }
            else if (shapeKind == "box")
            {
                Vector3f he(0.5f, 0.5f, 0.5f);
                if (params.contains("half_extents") &&
                    !ReflectionDetail::ParseVec3(params["half_extents"], he, 0.01, 100.0, err))
                    return AgentResponse::Fail("invalid_params", err);
                sweepShape = PhysicsSweepShape::Box(he);
            }
            else
            {
                return AgentResponse::Fail("invalid_params", "Unknown sweep shape: " + shapeKind);
            }

            std::uint32_t mask = kPhysicsMaskWorld;
            if (!ParseLayerMask(params, kPhysicsMaskWorld, mask, err))
                return AgentResponse::Fail("invalid_params", err);

            NodeId ignoreId = InvalidNodeId;
            if (params.contains("ignore_node") && !params["ignore_node"].is_null())
            {
                const SceneNode* ign = scene_.ResolveNode(params["ignore_node"], err);
                if (!ign)
                    return AgentResponse::Fail("node_not_found", err);
                ignoreId = ign->Id();
            }

            PhysicsHit hit;
            world->Sweep(sweepShape, from, to, mask, hit, ignoreId);
            json res = SerializeHit(scene_, hit);
            res["shape"] = shapeKind;
            return AgentResponse::Ok(std::move(res));
        });

    // ========================================================================
    // 9. physics.drop_to_ground
    // ========================================================================
    add("physics.drop_to_ground", "physics",
        "Compute multi-point ground placement for a node or XY points; when apply=true (requires dev mode), writes transform and pushes undo.",
        AgentSchema::Deferred([] {
            auto schema = json::parse(R"({
                "properties":{
                    "align_to_normal":{"type":"boolean"},
                    "apply":{"type":"boolean"},
                    "footprint_radius_m":{"type":"number"},
                    "max_distance":{"type":"number"},
                    "max_slope_deg":{"type":"number"},
                    "node":null,
                    "points":{"minItems":1,"type":"array"},
                    "sink_m":{"type":"number"},
                    "start_z":{"type":"number"}
                },
                "type":"object"
            })");
            schema["properties"]["points"]["maxItems"] = kMaxDropPoints;
            return schema;
        }),
        AgentPermission::ReadOnly, false,
        [this, ensurePhysicsWorld](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (params.contains("apply") && !params["apply"].is_boolean())
                return AgentResponse::Fail("invalid_params", "apply must be a boolean.");
            if (params.contains("align_to_normal") && !params["align_to_normal"].is_boolean())
                return AgentResponse::Fail("invalid_params", "align_to_normal must be a boolean.");

            const bool apply = params.value("apply", false);
            if (apply && server_ && server_->Mode() == AgentMode::ReadOnly)
            {
                return AgentResponse::Fail("permission_denied",
                    "physics.drop_to_ground with apply=true requires dev mode.");
            }

            const bool hasNode = params.contains("node") && !params["node"].is_null();
            const bool hasPoints = params.contains("points") && !params["points"].is_null();
            if (hasNode == hasPoints)
                return AgentResponse::Fail("invalid_params", "Specify exactly one of 'node' or 'points'.");

            std::string err;
            PhysicsWorld* world = ensurePhysicsWorld(err);
            if (!world)
                return AgentResponse::Fail("physics_unavailable", err);

            double maxDistance = 4000.0;
            if (params.contains("max_distance") &&
                !ReflectionDetail::ParseDouble(params["max_distance"], maxDistance, 1.0, 20000.0, err))
                return AgentResponse::Fail("invalid_params", err);

            // Compute a safe upper ray start Z above all terrains in the scene.
            float sceneCeilingZ = 500.0f;
            scene_.VisitPreOrder([&](const SceneNode& n) {
                if (const auto* tc = n.GetComponent<TerrainComponent>())
                    sceneCeilingZ = (std::max)(sceneCeilingZ, n.WorldPosition().z + tc->maxHeight_ + 100.0f);
            });

            if (hasPoints)
            {
                if (apply)
                    return AgentResponse::Fail("invalid_params", "apply=true is only supported when 'node' is specified.");
                if (!params["points"].is_array() || params["points"].empty() ||
                    params["points"].size() > kMaxDropPoints)
                {
                    return AgentResponse::Fail("invalid_params", "points must be an array of 1 to 1024 [x, y] items.");
                }
                double footprintRadius = 0.0;
                double sinkM = 0.0;
                double maxSlopeDeg = 45.0;
                if (params.contains("footprint_radius_m") &&
                    !ReflectionDetail::ParseDouble(params["footprint_radius_m"], footprintRadius, 0.0, 100.0, err))
                    return AgentResponse::Fail("invalid_params", err);
                if (params.contains("sink_m") &&
                    !ReflectionDetail::ParseDouble(params["sink_m"], sinkM, -10.0, 10.0, err))
                    return AgentResponse::Fail("invalid_params", err);
                if (params.contains("max_slope_deg") &&
                    !ReflectionDetail::ParseDouble(params["max_slope_deg"], maxSlopeDeg, 0.0, 90.0, err))
                    return AgentResponse::Fail("invalid_params", err);
                const bool alignNormal = params.value("align_to_normal", false);
                const float startZ = params.contains("start_z") ? params["start_z"].get<float>() : sceneCeilingZ;

                json placements = json::array();
                std::size_t validCount = 0;
                for (const auto& pt : params["points"])
                {
                    Vector2f xy;
                    if (!ParseVec2Json(pt, xy, err))
                        return AgentResponse::Fail("invalid_params", err);
                    Vector3f outPos = Vector3f::ZERO;
                    Quaternionf outRot = Quaternionf::IDENTITY;
                    float outSlope = 0.0f;
                    PhysicsHit centerHit;
                    const bool withinSlope = world->DropToGround(
                        Vector3f(xy.x, xy.y, 0.0f), startZ, static_cast<float>(maxDistance),
                        static_cast<float>(footprintRadius), static_cast<float>(sinkM),
                        static_cast<float>(maxSlopeDeg), outPos, outRot, outSlope, &centerHit, InvalidNodeId);
                    const bool hitAny = centerHit.hit;
                    const bool valid = hitAny && withinSlope;
                    if (valid)
                        ++validCount;
                    placements.push_back(json{
                        {"point", {xy.x, xy.y}},
                        {"hit", hitAny},
                        {"valid", valid},
                        {"reason", !hitAny ? "no_ground_hit" : (withinSlope ? "ok" : "slope_exceeded")},
                        {"position", Vec3ToJson(outPos)},
                        {"rotation", QuatToJson(alignNormal ? outRot : Quaternionf::IDENTITY)},
                        {"normal", Vec3ToJson(centerHit.normal)},
                        {"slope_deg", outSlope},
                        {"hit_layer", hitAny ? PhysicsLayerName(centerHit.layer) : "none"},
                    });
                }
                return AgentResponse::Ok(json{
                    {"count", placements.size()},
                    {"valid_count", validCount},
                    {"applied", false},
                    {"placements", std::move(placements)},
                });
            }

            // Single-node drop-to-ground
            SceneNode* node = scene_.ResolveNode(params["node"], err);
            if (!node)
                return AgentResponse::Fail("node_not_found", err);
            if (node->Id() == scene_.Root().Id())
                return AgentResponse::Fail("invalid_params", "Cannot drop root node.");

            float footprintRadius = 0.0f;
            float sinkM = 0.0f;
            float maxSlopeDeg = 45.0f;
            bool alignToNormal = false;
            std::string assetSource;

            if (const auto* model = node->GetComponent<ModelComponent>())
            {
                if (model->source_ == ModelSource::CatalogAsset && !model->assetPath_.empty())
                {
                    AssetCatalogEntry catEntry;
                    std::string catErr;
                    if (AssetCatalog::Global().Resolve(model->assetPath_, catEntry, catErr))
                    {
                        footprintRadius = catEntry.metrics.footprintRadiusM;
                        sinkM = 0.5f * (catEntry.metrics.recommendedSinkM[0] + catEntry.metrics.recommendedSinkM[1]);
                        maxSlopeDeg = catEntry.metrics.maxSlopeDeg > 0.0f ? catEntry.metrics.maxSlopeDeg : 45.0f;
                        alignToNormal = catEntry.metrics.alignToNormal;
                        assetSource = catEntry.id;
                    }
                }
                if (footprintRadius <= 1e-4f)
                {
                    const AABB lb = model->LocalBounds();
                    if (lb.vMin.x <= lb.vMax.x)
                    {
                        const Vector3f ext = (lb.vMax - lb.vMin) * 0.5f;
                        const Vector3f sc = node->LocalTransform().GetScale();
                        footprintRadius = 0.5f * (std::abs(ext.x * sc.x) + std::abs(ext.y * sc.y));
                    }
                }
            }

            if (params.contains("footprint_radius_m"))
            {
                double v = 0.0;
                if (!ReflectionDetail::ParseDouble(params["footprint_radius_m"], v, 0.0, 100.0, err))
                    return AgentResponse::Fail("invalid_params", err);
                footprintRadius = static_cast<float>(v);
            }
            if (params.contains("sink_m"))
            {
                double v = 0.0;
                if (!ReflectionDetail::ParseDouble(params["sink_m"], v, -10.0, 10.0, err))
                    return AgentResponse::Fail("invalid_params", err);
                sinkM = static_cast<float>(v);
            }
            if (params.contains("max_slope_deg"))
            {
                double v = 45.0;
                if (!ReflectionDetail::ParseDouble(params["max_slope_deg"], v, 0.0, 90.0, err))
                    return AgentResponse::Fail("invalid_params", err);
                maxSlopeDeg = static_cast<float>(v);
            }
            if (params.contains("align_to_normal"))
                alignToNormal = params["align_to_normal"].get<bool>();

            const Vector3f worldPos = node->WorldPosition();
            const float startZ = params.contains("start_z")
                ? params["start_z"].get<float>()
                : (std::max)(sceneCeilingZ, worldPos.z + 50.0f);

            Vector3f outPos = worldPos;
            Quaternionf alignRot = Quaternionf::IDENTITY;
            float outSlope = 0.0f;
            PhysicsHit centerHit;
            const bool withinSlope = world->DropToGround(
                Vector3f(worldPos.x, worldPos.y, 0.0f), startZ, static_cast<float>(maxDistance),
                footprintRadius, sinkM, maxSlopeDeg, outPos, alignRot, outSlope, &centerHit, node->Id());

            if (!centerHit.hit)
            {
                return AgentResponse::Fail("no_ground_hit",
                    "No terrain or static collider found underneath node " + node->Path());
            }

            // Preserve the node's local vertical pivot offset if its local AABB doesn't start at z=0.
            float pivotBottomOffsetZ = 0.0f;
            if (const auto* model = node->GetComponent<ModelComponent>())
            {
                const AABB lb = model->LocalBounds();
                if (lb.vMin.x <= lb.vMax.x && lb.vMin.z < -1e-4f)
                    pivotBottomOffsetZ = -lb.vMin.z * std::abs(node->LocalTransform().GetScale().z);
            }
            outPos.z += pivotBottomOffsetZ;

            Transform localTx = node->LocalTransform();
            Quaternionf finalLocalRot = localTx.GetRotation();
            if (alignToNormal)
            {
                // DropToGround returns the rotation from +Z to the averaged support
                // normal. Apply only the remaining tilt, preserving the current heading.
                const auto worldRot = node->WorldRotation();
                const auto up = worldRot.Transform(Vector3f::UNIT_Z);
                const auto target = alignRot.Transform(Vector3f::UNIT_Z);
                Quaternionf delta;
                if ((up + target).LengthSQ() < 1e-10f)
                    delta = Quaternionf(worldRot.Transform(Vector3f::UNIT_X), Mathf::PI);
                else
                    QuaternionVectorToVector(delta, up, target);
                Quaternionf alignedWorld;
                QuaternionMultiply(alignedWorld, delta, worldRot);
                if (const auto* parent = node->Parent())
                    QuaternionMultiply(finalLocalRot, parent->WorldRotation().Inverse(), alignedWorld);
                else
                    finalLocalRot = alignedWorld;
                finalLocalRot.Normalize();
            }

            bool applied = false;
            if (apply && withinSlope)
            {
                json before = CaptureUndoState();

                Vector3f newLocalPos = outPos;
                if (const SceneNode* parent = node->Parent(); parent && parent->Id() != scene_.Root().Id())
                {
                    Matrix4f invParent;
                    MatrixInverse(invParent, parent->WorldMatrix());
                    newLocalPos = outPos * invParent;
                }
                localTx.SetTranslation(newLocalPos);
                if (alignToNormal)
                    localTx.SetRotation(finalLocalRot);
                node->SetLocalTransform(localTx);

                CommitExternalEdit(std::move(before), "physics.drop_to_ground");
                std::string syncErr;
                ensurePhysicsWorld(syncErr);
                applied = true;
            }

            json res{
                {"node_id", node->Id()},
                {"node_path", node->Path()},
                {"hit", true},
                {"valid", withinSlope},
                {"reason", withinSlope ? "ok" : "slope_exceeded"},
                {"applied", applied},
                {"position", Vec3ToJson(outPos)},
                {"rotation", QuatToJson(finalLocalRot)},
                {"align_to_normal", alignToNormal},
                {"normal", Vec3ToJson(centerHit.normal)},
                {"slope_deg", outSlope},
                {"max_slope_deg", maxSlopeDeg},
                {"footprint_radius_m", footprintRadius},
                {"sink_m", sinkM},
                {"hit_layer", PhysicsLayerName(centerHit.layer)},
            };
            if (!assetSource.empty())
                res["asset_id"] = assetSource;
            if (centerHit.nodeId != InvalidNodeId)
            {
                res["hit_node_id"] = centerHit.nodeId;
                if (const SceneNode* hn = scene_.FindById(centerHit.nodeId))
                    res["hit_node_path"] = hn->Path();
            }
            if (applied)
                res["revision"] = server_ ? server_->Revision() : scene_.Revision();
            return AgentResponse::Ok(std::move(res));
        });
}

} // namespace Aurora
