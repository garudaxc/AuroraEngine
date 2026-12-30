#include "Render/Diagnostics/SceneDiagnostics.h"
#include "Core/SimulationControl.h"
#include "Render/Common/CameraProjectionUtils.h"
#include "Render/MeshGen/GlbExporter.h"
#include "Render/RHI/RenderProfile.h"
#include "Render/TextureGen/MaterialTextureStatus.h"
#include "Scene/InstanceComponent.h"
#include "Scene/LODGroupComponent.h"

#include <algorithm>
#include <array>
#include <optional>
#include <cctype>
#include <charconv>
#include <set>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <unordered_map>

namespace Aurora
{
namespace
{
using nlohmann::json;

struct NodeRecord
{
    NodeId id = InvalidNodeId;
    std::string name;
    std::size_t parent = 0;
    AABB own, subtree;
    bool active = false, model = false, terrain = false, enabled = false, visible = false;
    bool ready = false, casts = false, receives = false, overrideMaterial = false;
    const char* pathType = "none";
    std::uint32_t draws = 0, solidDraws = 0, instanceCount = 0;
    std::uint32_t lodCount = 1, activeLod = 0;
    int forcedLod = -1;
    std::optional<std::array<std::uint32_t, 4>> visibleByLod;
    Vector4f base{0, 0, 0, 0};
    Vector3f emissive = Vector3f::ZERO;
    float metallic = 0, roughness = 0;
    std::shared_ptr<const MaterialTextureStatus> textureStatus;

    bool TextureOverride() const
    {
        return textureStatus && textureStatus->channels && draws && solidDraws && overrideMaterial;
    }

    bool HasMaterialWarning() const
    {
        return Clamped() || (draws && !solidDraws && overrideMaterial) || TextureOverride() ||
            (textureStatus && !textureStatus->firstError.empty());
    }

    bool Clamped() const
    {
        return solidDraws && (!std::isfinite(emissive.x) || !std::isfinite(emissive.y) || !std::isfinite(emissive.z));
    }

    // Dynamic models now upload linear/HDR factors via ConstantBuffer without RGBA8 truncation.
    void Material(json& row, bool full) const
    {
        const auto safeNonNeg = [](float f) { return (std::isfinite(f) && f > 0.0f) ? f : 0.0f; };
        const auto safeUnit = [](float f) { return std::isfinite(f) ? std::clamp(f, 0.0f, 1.0f) : 0.0f; };
        row["override_material"] = overrideMaterial;
        row["requested_emissive"] = {emissive.x, emissive.y, emissive.z};
        row["effective_emissive"] = nullptr;
        json warnings = json::array();
        if (!model)
        {
            row["source"] = "no_model";
            row["warnings"] = std::move(warnings);
            return;
        }
        if (solidDraws)
        {
            row["source"] = solidDraws == draws ? "cbuffer_hdr" : "mixed";
            const Vector3f e = emissive.LengthSQ() > 1e-6f ? emissive : Vector3f::ZERO;
            row["effective_emissive"] = {safeNonNeg(e.x), safeNonNeg(e.y), safeNonNeg(e.z)};
            if (Clamped())
                warnings.push_back("emissive_non_finite");
            if (full)
                row["effective"] = {{"base_color", {safeUnit(base.x), safeUnit(base.y), safeUnit(base.z), safeUnit(base.w)}},
                    {"metallic", safeUnit(metallic)}, {"roughness", std::clamp(roughness, 0.04f, 1.0f)},
                    {"emissive", row["effective_emissive"]}};
        }
        else
        {
            row["source"] = draws ? "asset" : "not_submitted";
            if (draws && overrideMaterial)
                warnings.push_back("override_ignored_by_host");
        }
        if (textureStatus)
        {
            const auto& status = *textureStatus;
            auto& summary = row["texture_summary"];
            summary = {{"slots", status.slots.size()}, {"channels", status.channels}, {"failed", status.failed},
                {"cache_hits", status.cacheHits}, {"dispatches", status.dispatches},
                {"bound", draws > solidDraws ? status.bound : 0}};
            for (const auto& slot : status.slots)
                if (slot.contains("surface"))
                {
                    const auto& surface=slot.at("surface");
                    summary["surfaces"].push_back({{"slot",slot.at("slot")},{"state",surface.at("state")},
                        {"generation",surface.at("generation")},{"visible",surface.at("visible")},
                        {"target",surface.at("target")},{"edge",surface.at("edge")},
                        {"target_edge",surface.at("target_edge")},{"quality",surface.at("quality")}});
                }
            if (!status.firstError.empty())
            {
                warnings.push_back(status.failed ? "texture_generation_failed" : "procedural_material_failed");
                summary["first_error"] = status.firstError;
            }
            if (TextureOverride())
                warnings.push_back("procedural_textures_overridden");
            if (full)
                row["texture_slots"] = status.slots;
        }
        row["warnings"] = std::move(warnings);
        if (full)
            row["requested"] = {{"base_color", {base.x, base.y, base.z, base.w}}, {"metallic", metallic},
                {"roughness", roughness}, {"emissive", row["requested_emissive"]}};
    }
};

struct LightRecord
{
    std::size_t index;
    bool enabled;
    LightType type;
    int priority;
    float intensity;
    bool castsShadow = false;
    bool visible = true;
    bool sun = false;
    int slot = -1;
    int shadowTile = -1;
};

struct Page
{
    std::size_t offset = 0, limit = 0;
    bool countOnly = false;
    std::vector<std::string> fields;

    bool Parse(const json& p, bool full)
    {
        for (const auto* key : {"offset", "limit"})
            if (p.contains(key) && (!p[key].is_number_integer() || p[key] < 0 ||
                p[key].get<std::uint64_t>() > (std::numeric_limits<unsigned>::max)()))
                return false;
        for (const auto* key : {"count_only", "include_children", "warnings_only"})
            if (p.contains(key) && !p[key].is_boolean())
                return false;
        offset = p.value("offset", 0u);
        limit = p.value("limit", full ? 0u : 64u);
        countOnly = p.value("count_only", false);
        if (p.contains("fields"))
        {
            if (!p["fields"].is_array() || p["fields"].empty())
                return false;
            for (const auto& f : p["fields"])
            {
                if (!f.is_string() || f.get_ref<const std::string&>().empty())
                    return false;
                fields.push_back(f.get<std::string>());
            }
        }
        return true;
    }

    AgentResponse Finish(json result, json rows, std::size_t total, const char* key,
        AgentDetailLevel detail, bool brief = false) const
    {
        std::vector<std::string> omitted;
        if (result.contains("viewport") && !result.contains("view_projection"))
            omitted.push_back("view_projection");
        result["total"] = total;
        if (countOnly)
        {
            result["count"] = total;
            omitted.push_back(key);
        }
        else
        {
            if (!fields.empty())
            {
                for (auto& row : rows)
                {
                    json selected = json::object();
                    for (const auto& field : fields)
                        if (row.contains(field))
                            selected[field] = row[field];
                    row = std::move(selected);
                }
                omitted.push_back("unselected_fields");
            }
            else if (brief)
                omitted.push_back("material_parameters");
            result["offset"] = offset;
            result["count"] = rows.size();
            if (offset + rows.size() < total)
                result["next_offset"] = offset + rows.size();
            if (offset || rows.size() < total)
                omitted.push_back("outside_page");
            result[key] = std::move(rows);
        }
        const bool truncated = !omitted.empty();
        return AgentResponse::Ok(std::move(result), detail, truncated, std::move(omitted));
    }
};
} // namespace

// Own all values in the last completed frame. A scene load can invalidate every
// component pointer, even while the simulation and frame counter remain paused.
struct SceneDiagnostics::Snapshot
{
    std::uint64_t frame = 0, sceneRevision = 0, agentRevision = 0, serial = 0;
    ProjectionView view;
    NodeId cameraId = InvalidNodeId;
    SceneFrameInfo info;
    std::vector<ScopedSceneCounters::Pass> passes;
    std::vector<NodeRecord> nodes;
    std::vector<LightRecord> lights;
    std::size_t candidates = 0;
    std::unordered_map<NodeId, std::size_t> indices;

    std::string Path(std::size_t i) const
    {
        if (!i)
            return "/";
        std::string result;
        while (i)
        {
            result = "/" + nodes[i].name + result;
            i = nodes[i].parent;
        }
        return result;
    }

    AgentResponse Stats(AgentDetailLevel detail) const
    {
        json breakdown = json::array();
        std::uint64_t draws = 0, triangles = 0, instances = 0;
        for (const auto& pass : passes)
        {
            draws += pass.draws;
            triangles += pass.triangles;
            instances += pass.instances;
            if (pass.draws || detail == AgentDetailLevel::Full)
                breakdown.push_back({{"name", pass.name}, {"draw_calls", pass.draws}, {"triangles", pass.triangles},
                    {"instances", pass.instances}});
        }
        std::size_t models = 0, submitted = 0, clamped = 0;
        for (const auto& node : nodes)
        {
            models += node.model;
            submitted += node.draws != 0;
            clamped += node.Clamped();
        }
        const bool brief = breakdown.size() != passes.size();
        const auto& gd = info.gpuDriven;
        const auto& gc = gd.counters;
        const auto& sp = info.spatialIndex;
        return AgentResponse::Ok({{"model_count", models}, {"submitted_models", submitted},
            {"emissive_clamped", clamped}, {"draw_calls", draws}, {"triangles", triangles},
            {"instanced_instances", instances}, {"texture_count", info.textureCount},
            {"compressed_texture_count", info.compressedTextureCount},
            {"texture_vram_bytes", info.textureVramBytes},{"procedural_surfaces",info.surfaceStats},
            {"particles", info.particleStats}, {"vfx", info.effectStats}, {"pipeline", info.pipeline},
            {"lighting_path", info.pipeline.value("lighting_path", "legacy_four")},
            {"forward_plus", info.pipeline.value("forward_plus", json::object())},
            {"terrain", {{"count", info.terrainCount}, {"visible_patches", info.terrainVisiblePatches},
                {"triangles", info.terrainTriangles}, {"vram_bytes", info.terrainVramBytes},
                {"uncompressed_equivalent_bytes", info.terrainUncompressedEquivalentBytes},
                {"build_state", info.terrainBuildState.empty() ? "none" : info.terrainBuildState},
                {"build_progress", info.terrainBuildProgress}}},
            {"gpu_driven", {{"enabled", gd.active}, {"hiz_enabled", gd.hizActive},
                {"depth_prepass", gd.depthPrepassActive}, {"freeze_culling", gd.freezeCulling},
                {"readback_exact", gd.readbackExact}, {"hiz_width", gd.hizWidth},
                {"hiz_height", gd.hizHeight}, {"hiz_mips", gd.hizMipCount},
                {"batches", gd.batches}, {"indirect_draws", gd.indirectDraws},
                {"total_clusters", gc.totalClusters},
                {"clusters_culled_frustum", gc.clustersCulledFrustum},
                {"clusters_culled_distance", gc.clustersCulledDistance},
                {"clusters_culled_hiz", gc.clustersCulledHiZ},
                {"total_instances", gc.totalInstances},
                {"culled_frustum", gc.instancesCulledFrustum},
                {"culled_distance", gc.instancesCulledDistance},
                {"culled_hiz", gc.instancesCulledHiZ},
                {"visible_instances", gc.visibleTotal},
                {"visible_by_lod", {gc.visibleByLod[0], gc.visibleByLod[1], gc.visibleByLod[2], gc.visibleByLod[3]}},
                {"overflow_dropped", gc.overflowDropped}}},
            {"spatial_index", {{"indexed_nodes", sp.indexedNodes},
                {"pending_bounds_nodes", sp.pendingBoundsNodes},
                {"tree_height", sp.treeHeight},
                {"dirty_flushed", sp.lastDirtyFlushed},
                {"tree_reinserts", sp.lastTreeReinserts},
                {"frustum_tested", sp.lastFrustumTested},
                {"frustum_passed", sp.lastFrustumPassed}}},
            {"scope", "scene_render_without_ui"}, {"passes", std::move(breakdown)}},
            detail, brief, brief ? std::vector<std::string>{"empty_passes"} : std::vector<std::string>{});
    }

    AgentResponse Culling(const json& p, AgentDetailLevel detail) const
    {
        const bool full = detail == AgentDetailLevel::Full;
        for (const auto* key : {"offset", "limit"})
            if (p.contains(key) && (!p[key].is_number_integer() || p[key] < 0))
                return AgentResponse::Fail("invalid_params", std::string(key) + " must be a nonnegative integer.");
        if (p.contains("count_only") && !p["count_only"].is_boolean())
            return AgentResponse::Fail("invalid_params", "count_only must be a boolean.");

        const auto& gd = info.gpuDriven;
        const auto& gc = gd.counters;
        const double totalInst = gc.totalInstances > 0u ? static_cast<double>(gc.totalInstances) : 1.0;
        const double totalClust = gc.totalClusters > 0u ? static_cast<double>(gc.totalClusters) : 1.0;
        const std::uint32_t clustersEarlyOut =
            gc.clustersCulledFrustum + gc.clustersCulledDistance + gc.clustersCulledHiZ;

        json result{
            {"enabled", gd.active},
            {"hiz_enabled", gd.hizActive},
            {"depth_prepass", gd.depthPrepassActive},
            {"freeze_culling", gd.freezeCulling},
            {"readback_exact", gd.readbackExact},
            {"hiz_resolution", {gd.hizWidth, gd.hizHeight}},
            {"hiz_mips", gd.hizMipCount},
            {"batches_total", gd.batches},
            {"indirect_draws", gd.indirectDraws},
            {"total_clusters", gc.totalClusters},
            {"clusters_culled_frustum", gc.clustersCulledFrustum},
            {"clusters_culled_distance", gc.clustersCulledDistance},
            {"clusters_culled_hiz", gc.clustersCulledHiZ},
            {"cluster_early_out_pct", gc.totalClusters > 0u ? (100.0 * static_cast<double>(clustersEarlyOut) / totalClust) : 0.0},
            {"total_instances", gc.totalInstances},
            {"instances_culled_frustum", gc.instancesCulledFrustum},
            {"instances_culled_distance", gc.instancesCulledDistance},
            {"instances_culled_hiz", gc.instancesCulledHiZ},
            {"frustum_cull_pct", gc.totalInstances > 0u ? (100.0 * static_cast<double>(gc.instancesCulledFrustum) / totalInst) : 0.0},
            {"distance_cull_pct", gc.totalInstances > 0u ? (100.0 * static_cast<double>(gc.instancesCulledDistance) / totalInst) : 0.0},
            {"hiz_cull_pct", gc.totalInstances > 0u ? (100.0 * static_cast<double>(gc.instancesCulledHiZ) / totalInst) : 0.0},
            {"visible_instances", gc.visibleTotal},
            {"visible_by_lod", {gc.visibleByLod[0], gc.visibleByLod[1], gc.visibleByLod[2], gc.visibleByLod[3]}},
            {"overflow_dropped", gc.overflowDropped},
        };

        const std::size_t totalBatches = gd.batchInfos.size();
        const bool countOnly = p.value("count_only", false);
        if (!full || countOnly)
        {
            std::vector<std::string> omitted;
            if (totalBatches > 0u)
                omitted.push_back("batches");
            return AgentResponse::Ok(std::move(result), detail, !omitted.empty(), std::move(omitted));
        }

        const std::size_t offset = p.value("offset", std::size_t{0});
        const std::size_t limit = (std::min<std::size_t>)(p.value("limit", std::size_t{32}), 128u);
        const std::size_t first = (std::min)(offset, totalBatches);
        const std::size_t end = limit ? first + (std::min)(limit, totalBatches - first) : totalBatches;

        json rows = json::array();
        for (std::size_t i = first; i < end; ++i)
        {
            const auto& b = gd.batchInfos[i];
            rows.push_back({
                {"batch_index", i},
                {"mesh_key", b.meshKey},
                {"node_count", b.nodeCount},
                {"input_instances", b.inputInstances},
                {"clusters", b.clusterCount},
                {"lod_count", b.lodCount},
                {"visible_instances", b.visibleTotal},
                {"visible_by_lod", {b.visibleByLod[0], b.visibleByLod[1], b.visibleByLod[2], b.visibleByLod[3]}},
                {"is_occluder", b.isOccluder},
                {"casts_shadow", b.castsShadow},
                {"receive_shadow", b.receiveShadow},
            });
        }

        result["offset"] = offset;
        result["count"] = rows.size();
        result["batches"] = std::move(rows);
        std::vector<std::string> omitted;
        if (first > 0u || end < totalBatches)
            omitted.push_back("batches.outside_page");
        if (end < totalBatches)
            result["next_offset"] = end;
        return AgentResponse::Ok(std::move(result), detail, !omitted.empty(), std::move(omitted));
    }

    AgentResponse Query(const std::string& cmd, const json& p, AgentDetailLevel detail) const;
};

void SceneDiagnostics::Invalidate()
{
    frame_.reset();
}

void SceneDiagnostics::Publish(const ExtractedRenderScene& extracted, const SceneFrameInfo& info,
    const ScopedSceneCounters& counters)
{
    if (!frame_)
        frame_ = std::make_unique<Snapshot>();
    Snapshot& snap = *frame_;
    snap.info = info;
    if (extracted.hasCamera)
    {
        snap.view = {extracted.camera.viewProj, static_cast<float>(info.left), static_cast<float>(info.top),
            static_cast<float>(info.width), static_cast<float>(info.height), extracted.camera.eye};
        snap.cameraId = extracted.camera.nodeId;
    }
    else
    {
        snap.view = {Matrix4f::ZERO, static_cast<float>(info.left), static_cast<float>(info.top),
            static_cast<float>(info.width), static_cast<float>(info.height), std::nullopt};
        snap.cameraId = InvalidNodeId;
    }
    snap.frame = SimulationControl::Get().FrameIndex();
    snap.sceneRevision = scene_.Revision();
    snap.agentRevision = server_.Revision();
    snap.serial = ++serial_;
    snap.passes = counters.passes;
    snap.candidates = extracted.rankedLights.size();
    snap.nodes.clear();
    snap.indices.clear();
    snap.lights.clear();
    snap.nodes.reserve(scene_.NodeCount());
    std::unordered_map<NodeId, const ExternalNodeRenderState*> externalById;
    externalById.reserve(info.externalNodes.size());
    for (const auto& ext : info.externalNodes)
    {
        if (ext.nodeId != InvalidNodeId)
            externalById.emplace(ext.nodeId, &ext);
    }
    scene_.VisitPreOrder([&](const SceneNode& node) {
        const auto index = snap.nodes.size();
        snap.indices.emplace(node.Id(), index);
        auto& item = snap.nodes.emplace_back();
        item.id = node.Id();
        item.name = node.Name();
        item.parent = node.Parent() ? snap.indices.at(node.Parent()->Id()) : 0;
        item.active = node.IsActive() && (!index || snap.nodes[item.parent].active);
        if (const auto* light = node.GetComponent<LightComponent>())
            snap.lights.push_back({index, light->IsEnabled(), light->lightType_,
                static_cast<int>(light->priority_), light->intensity_, light->castShadows_});
        if (const auto* model = node.GetComponent<ModelComponent>())
        {
            item.model = true;
            item.enabled = model->IsEnabled();
            item.visible = model->visible_;
            item.overrideMaterial = model->overrideMaterial_;
            item.base = model->baseColor_;
            item.emissive = model->emissive_;
            item.metallic = model->metallic_;
            item.roughness = model->roughness_;
            item.lodCount = model->lodCount_;
            item.activeLod = model->activeLod_;
            item.forcedLod = model->forcedLod_;
            item.own = (item.enabled && item.visible) ? node.WorldBounds(false) : AABB();
            const bool isExternalSource = model->source_ == ModelSource::External ||
                model->source_ == ModelSource::GltfSkinned;
            if (isExternalSource)
            {
                if (const auto extIt = externalById.find(node.Id()); extIt != externalById.end())
                {
                    const ExternalNodeRenderState& ext = *extIt->second;
                    item.pathType = ext.pathType ? ext.pathType : "external";
                    item.ready = ext.ready;
                    item.draws = ext.draws;
                    item.casts = ext.castsShadow;
                    item.receives = ext.receivesShadow;
                    item.own = ext.worldBounds;
                }
                else
                {
                    item.pathType = "external_unbound";
                }
            }
            else if (model->source_ == ModelSource::Primitive ||
                     model->source_ == ModelSource::GltfStatic ||
                     model->source_ == ModelSource::Procedural ||
                     model->source_ == ModelSource::CatalogAsset)
            {
                const auto* inst = node.GetComponent<InstanceComponent>();
                const bool instanced = inst && inst->IsEnabled();
                if (model->source_ == ModelSource::Primitive)
                    item.pathType = instanced ? "primitive_instanced" : "primitive";
                else if (model->source_ == ModelSource::Procedural)
                    item.pathType = instanced ? "procedural_instanced" : "procedural";
                else if (model->source_ == ModelSource::CatalogAsset)
                    item.pathType = instanced ? "catalog_asset_instanced" : "catalog_asset";
                else
                    item.pathType = instanced ? "gltf_static_instanced" : "gltf_static";
            }
            else
            {
                item.pathType = "unbound";
            }
        }
        if (const auto* terrain = node.GetComponent<TerrainComponent>())
        {
            item.terrain = true;
            if (!item.model)
            {
                item.enabled = terrain->IsEnabled();
                item.visible = terrain->visible_;
                item.pathType = "terrain_cdlod";
                item.own = (item.enabled && item.visible) ? node.WorldBounds(false) : AABB();
            }
        }
        item.subtree = item.own;
    });
    for (std::size_t i = snap.nodes.size(); i-- > 1;)
    {
        if (snap.nodes[i].active)
            snap.nodes[snap.nodes[i].parent].subtree.Merge(snap.nodes[i].subtree);
    }
    for (const auto& d : extracted.dynamicModels)
    {
        const auto idxIt = snap.indices.find(d.nodeId);
        if (idxIt == snap.indices.end())
            continue;
        auto& item = snap.nodes[idxIt->second];
        item.ready = d.meshReady;
        item.textureStatus = d.textureStatus;
        item.draws = d.submittedDraws;
        item.solidDraws = d.solidDraws;
        item.instanceCount = d.instances ? d.instanceCount : (d.submittedDraws ? 1u : 0u);
        item.lodCount = d.lodCount;
        item.activeLod = d.activeLod;
        item.forcedLod = ResolveEffectiveForcedLod(d.lodGroup, item.forcedLod);
        item.casts = d.shadowCaster && info.shadowMap;
        item.receives = d.submittedDraws && info.dynamicReceivesShadow && info.shadowMap &&
            d.model && d.model->receiveShadow_;
    }
    for (const auto& batch : info.gpuDriven.batchInfos)
    {
        if (batch.measuredNode == InvalidNodeId)
            continue;
        const auto it = snap.indices.find(batch.measuredNode);
        if (it != snap.indices.end())
        {
            auto& counts = snap.nodes[it->second].visibleByLod.emplace();
            std::copy_n(batch.visibleByLod, counts.size(), counts.begin());
        }
    }
    for (const auto& t : extracted.terrains)
    {
        const auto idxIt = snap.indices.find(t.nodeId);
        if (idxIt == snap.indices.end())
            continue;
        auto& item = snap.nodes[idxIt->second];
        item.terrain = true;
        item.pathType = "terrain_cdlod";
        item.ready = t.ready;
        item.draws = t.submittedDraws;
        item.instanceCount = t.visiblePatches;
        item.casts = t.shadowCaster && info.shadowMap;
        item.receives = t.submittedDraws != 0 && info.shadowMap && t.terrain && t.terrain->receiveShadow_;
        if (t.worldBounds.vMin.x <= t.worldBounds.vMax.x)
            item.own = t.worldBounds;
    }
    // Use the extractor's actual ordering rather than duplicating its priority rules.
    std::unordered_map<NodeId, std::size_t> ranks;
    for (const auto id : extracted.rankedLights)
        ranks.emplace(id, ranks.size());
    const auto rank = [&](const LightRecord& light) {
        const auto it = ranks.find(snap.nodes[light.index].id);
        return it == ranks.end() ? ranks.size() : it->second;
    };
    std::stable_sort(snap.lights.begin(), snap.lights.end(),
        [&](const auto& a, const auto& b) { return rank(a) < rank(b); });
    for (auto& item : snap.lights)
    {
        const auto i = rank(item);
        if (i >= snap.candidates) continue;
        if (!extracted.lighting.modern)
        {
            item.slot = i < LightRig::MaxLights ? static_cast<int>(i) : -1;
            item.sun = i == 0 && item.type == LightType::Directional;
            continue;
        }
        const auto& submitted = extracted.lighting.candidates[i];
        item.sun = submitted.id == extracted.lighting.sunId;
        item.visible = submitted.visible;
        item.slot = submitted.slot;
        item.shadowTile = submitted.shadowTile;
    }
}

AgentResponse SceneDiagnostics::Snapshot::Query(const std::string& cmd, const json& p, AgentDetailLevel detail) const
{
    const bool full = detail == AgentDetailLevel::Full;
    if (cmd == "render.stats")
        return Stats(detail);
    if (cmd == "render.culling")
        return Culling(p, detail);
    if (cmd == "render.capabilities")
    {
        const auto backend = GActiveRendererType == RendererType::Vulkan ? "vulkan" :
            GActiveRendererType == RendererType::DirectX11 ? "dx11" : "other";
        const RenderDeviceCaps caps = GRenderDevice ? GRenderDevice->GetCapabilities() : RenderDeviceCaps{};
        json compressed = json::array();
        if (GRenderDevice)
        {
            if (GRenderDevice->SupportsTextureFormat(Surface::FMT_BC1_SRGB) &&
                GRenderDevice->SupportsTextureFormat(Surface::FMT_BC1_UNORM))
                compressed.push_back("bc1");
            if (GRenderDevice->SupportsTextureFormat(Surface::FMT_BC4_UNORM))
                compressed.push_back("bc4");
            if (GRenderDevice->SupportsTextureFormat(Surface::FMT_BC5_UNORM))
                compressed.push_back("bc5");
            if (GRenderDevice->SupportsTextureFormat(Surface::FMT_BC7_SRGB) &&
                GRenderDevice->SupportsTextureFormat(Surface::FMT_BC7_UNORM))
                compressed.push_back("bc7");
        }
        return AgentResponse::Ok({{"renderer", backend}, {"max_lights", LightRig::MaxLights},
            {"render_profile", IsMobileRender() ? "mobile" : "desktop"},
            {"mobile_reflections", UseMobileReflections()},
            {"compute", caps.compute}, {"sampler_anisotropy", caps.samplerAnisotropy},
            {"max_sampler_anisotropy", caps.maxSamplerAnisotropy},
            {"texture_compression_bc", caps.textureCompressionBC},
            {"texture_compression_astc", caps.textureCompressionASTC},
            {"atmosphere", info.pipeline.value("atmosphere", json::object())},
            {"clouds", info.pipeline.value("clouds", json::object())},
            {"csm", info.pipeline.value("csm", json::object())},
            {"lighting_path", info.pipeline.value("lighting_path", "legacy_four")},
            {"forward_plus", info.pipeline.value("forward_plus", json::object())},
            {"export_targets", info.pipeline.value("export_targets", json::array())},
            {"hdr_available", info.hdrAvailable}, {"shadow_map_path", true},
            {"hdr_active", info.hdr}, {"shadow_map_active", info.shadowMap},
            {"ray_tracing_supported", caps.rayTracing},
            {"rt_shadow_active", info.rtShadow}, {"rtao_active", info.rtao},
            {"dynamic_geometry_in_tlas", false}, {"mesh_instancing", true},
            {"gpu_driven_culling", caps.compute && caps.drawIndirect},
            {"hiz_occlusion_culling", caps.compute && caps.drawIndirect},
            {"draw_indirect", caps.drawIndirect},
            {"draw_indirect_first_instance", caps.drawIndirectFirstInstance},
            {"multi_draw_indirect", caps.multiDrawIndirect},
            {"max_instances_per_node", InstanceComponent::kMaxInstances},
            {"pbr_layout", "orm_4slot"}, {"compressed_textures", std::move(compressed)},
            {"pixel_visibility", "unknown"}, {"solid_material_texture", "cbuffer_hdr"},
            {"hdr_emissive_supported", true},
            {"procedural_mesh", true},
            {"terrain_cdlod", true},
            {"catalog_assets", true},
            {"procedural_textures", caps.compute && !IsMobileRender()},
            {"infinite_ground_light_slots", info.infiniteGroundLightSlots}}, detail);
    }
    if (cmd.rfind("camera.", 0) == 0 && cmd != "camera.screen_bounds")
        return CameraProjectionQuery(cmd, view, p, detail);

    Page page;
    if (!page.Parse(p, full))
        return AgentResponse::Fail("invalid_params", "Expected nonnegative limit/offset, boolean flags and string fields.");
    const bool lightQuery = cmd == "render.lights";
    const bool screenBounds = cmd == "camera.screen_bounds";
    const bool material = cmd == "render.material_status";
    const bool subtree = p.value("include_children", true);
    const bool warningsOnly = p.value("warnings_only", false);
    if (warningsOnly && !material)
        return AgentResponse::Fail("invalid_params", "warnings_only requires render.material_status.");

    std::vector<std::size_t> selection;
    if (p.contains("node") || p.contains("nodes"))
    {
        if (p.contains("node") && p.contains("nodes"))
            return AgentResponse::Fail("invalid_params", "Use node or nodes.");
        const auto tokens = p.contains("node") ? json::array({p.at("node")}) : p.at("nodes");
        if (!tokens.is_array() || tokens.empty() || tokens.size() > 4096)
            return AgentResponse::Fail("invalid_params", "Expected 1 to 4096 node IDs, names or paths.");
        for (const auto& token : tokens)
        {
            auto index = nodes.size();
            if (token.is_number_integer() && token > 0 &&
                token.get<std::uint64_t>() <= (std::numeric_limits<NodeId>::max)())
            {
                const auto it = indices.find(token.get<NodeId>());
                if (it != indices.end())
                    index = it->second;
            }
            else if (token.is_string() && !token.get_ref<const std::string&>().empty())
            {
                const auto& text = token.get_ref<const std::string&>();
                for (std::size_t i = 0; i < nodes.size(); ++i)
                {
                    if (text.front() == '/' ? Path(i) != text : nodes[i].name != text)
                        continue;
                    if (index != nodes.size())
                        return AgentResponse::Fail("ambiguous_node", "Multiple matching nodes: " + text, "Use node IDs.");
                    index = i;
                }
            }
            else
                return AgentResponse::Fail("invalid_params", "Invalid node ID, name or path.");
            if (index == nodes.size())
                return AgentResponse::Fail("node_not_found", "Node absent from last rendered frame: " + token.dump(),
                    "Render another frame after an edit.");
            selection.push_back(index);
        }
    }

    std::vector<std::size_t> matches;
    if (lightQuery)
    {
        for (std::size_t i = 0; i < lights.size(); ++i)
            if (selection.empty() || std::find(selection.begin(), selection.end(), lights[i].index) != selection.end())
                matches.push_back(i);
    }
    else
    {
        if (selection.empty())
        {
            for (std::size_t i = 0; i < nodes.size(); ++i)
                if (nodes[i].model || (!material && nodes[i].terrain))
                    selection.push_back(i);
        }
        for (auto i : selection)
        {
            const auto& n = nodes[i];
            if (!warningsOnly || n.HasMaterialWarning())
                matches.push_back(i);
        }
    }
    auto first = (std::min)(page.offset, matches.size());
    auto end = page.limit ? first + (std::min)(page.limit, matches.size() - first) : matches.size();
    if (page.countOnly)
        end = first;
    json rows = json::array(), result = json::object();
    if (lightQuery)
    {
        const auto selected = static_cast<std::size_t>(std::count_if(lights.begin(), lights.end(),
            [](const LightRecord& light) { return light.slot >= 0; }));
        const auto path = info.pipeline.value("lighting_path", "legacy_four");
        const bool clustered = path == "clustered_forward_plus";
        result = {{"max_lights", LightRig::MaxLights}, {"candidates", candidates},
            {"selected", selected}, {"excluded", lights.size() - selected}, {"lighting_path", path},
            {"forward_plus", info.pipeline.value("forward_plus", json::object())}};
        for (auto j = first; j < end; ++j)
        {
            const auto rank = matches[j];
            const auto& l = lights[rank];
            const auto& n = nodes[l.index];
            rows.push_back({{"id", n.id}, {"name", n.name}, {"path", Path(l.index)},
                {"type", l.type == LightType::Directional ? "directional" : l.type == LightType::Spot ? "spot" :
                    l.type == LightType::Box ? "box" : "point"},
                {"intensity", l.intensity}, {"priority", l.priority}, {"selected", l.slot >= 0},
                {"slot", l.slot >= 0 ? json(l.slot) : json(nullptr)},
                {"rank", rank < candidates ? json(rank + 1) : json(nullptr)},
                {"group", l.sun ? "sun" : l.type == LightType::Directional ? "directional" : "local"},
                {"binding", l.slot < 0 ? "none" : clustered && l.type != LightType::Directional ? "table" : "b9"},
                {"shadow_status", !l.castsShadow ? "off" : !n.active || !l.enabled ? "inactive" :
                    l.shadowTile >= 0 ? "local_atlas" : l.type != LightType::Directional ? "local_shadow_unsupported" :
                    !l.sun ? "not_primary" : info.rtShadow ? "rt" : info.shadowMap ? "shadowmap" : "inactive"},
                {"reason", !n.active ? "inactive" : !l.enabled ? "disabled" :
                    !l.visible && l.type == LightType::Directional ? "invalid_sun" : !l.visible ? "outside_frustum" :
                    l.slot >= 0 ? "selected" : clustered && l.type != LightType::Directional ? "local_limit" :
                    "priority_limit"}});
        }
        return page.Finish(std::move(result), std::move(rows), matches.size(), "lights", detail);
    }
    if (screenBounds || cmd == "render.visibility")
    {
        std::vector<ProjectionBounds> bounds;
        for (auto j = first; j < end; ++j)
        {
            const auto& node = nodes[matches[j]];
            bounds.push_back({node.id, subtree ? node.subtree : node.own});
        }
        auto projected = CameraProjectionQuery("camera.screen_bounds", view, p, detail, bounds);
        if (!projected.ok)
            return projected;
        result = std::move(projected.result);
        rows = std::move(result["items"]);
        result.erase("items");
        result["include_children"] = subtree;
    }
    for (auto j = first; j < end; ++j)
    {
        auto i = matches[j];
        const auto& n = nodes[i];
        if (rows.size() <= j - first)
            rows.push_back(json::object());
        auto& row = rows[j - first];
        row["id"] = n.id;
        row["name"] = n.name;
        row["path"] = Path(i);
        if (screenBounds)
            continue;
        row["render_path"] = n.pathType;
        row["submitted"] = n.draws != 0;
        if (material)
        {
            n.Material(row, full || !page.fields.empty());
            continue;
        }
        row["active"] = n.active;
        row["configured_visible"] = n.active && n.enabled && n.visible;
        row["pixel_visible"] = "unknown";
        row["resource_ready"] = n.ready;
        row["draw_calls"] = n.draws;
        row["instance_count"] = n.instanceCount;
        row["lod_count"] = n.lodCount;
        row["active_lod"] = n.activeLod;
        if (n.visibleByLod)
        {
            const auto& counts = *n.visibleByLod;
            row["visible_by_lod"] = counts;
            // A culled or mixed batch has no single visible LOD.
            const auto visible = [](std::uint32_t count) { return count > 0; };
            const auto first = std::find_if(counts.begin(), counts.end(), visible);
            row["active_lod"] = first != counts.end() && std::none_of(first + 1, counts.end(), visible)
                ? json(std::distance(counts.begin(), first)) : json(nullptr);
        }
        row["forced_lod"] = n.forcedLod;
        row["casts_shadow"] = n.casts;
        row["receives_shadow"] = n.receives;
        row["submission_reason"] = n.draws ? "submitted" : !(n.model || n.terrain) ? "no_model" :
            !n.active ? "inactive" : !n.enabled ? "disabled" : !n.visible ? "hidden" :
            !n.ready ? "resource_unavailable" : "not_submitted";
    }
    return page.Finish(std::move(result), std::move(rows), matches.size(), screenBounds ? "items" : "nodes",
        detail, material && !full);
}

namespace
{

json PageSchema()
{
    static const auto page = R"({"type":"object","properties":{
        "offset":{"type":"integer"},"limit":{"type":"integer"},"count_only":{"type":"boolean"}
    }})"_schema;
    return page.Get();
}

json NodeQuerySchema()
{
    auto schema = PageSchema();
    auto& properties = schema["properties"];
    properties["node"] = json::object();
    properties["nodes"]["type"] = "array";
    properties["fields"]["type"] = "array";
    return schema;
}

} // namespace

SceneDiagnostics::SceneDiagnostics(AgentServer& server, const Scene& scene, std::vector<std::string>& registered)
    : server_(server), scene_(scene)
{
    const auto noParams = R"({"type":"object","properties":{}})"_schema;
    const auto nodes = AgentSchema::Deferred(NodeQuerySchema);
    const auto subtree = AgentSchema::Deferred([] {
        auto schema = NodeQuerySchema();
        schema["properties"]["include_children"]["type"] = "boolean";
        return schema;
    });
    const auto materials = AgentSchema::Deferred([] {
        auto schema = NodeQuerySchema();
        schema["properties"]["warnings_only"]["type"] = "boolean";
        return schema;
    });
    struct Command
    {
        const char* name;
        const char* summary;
        AgentSchema schema;
    };
    const Command commands[] = {
        {"render.capabilities", "Backend, PBR limits, active HDR, shadow and GPU-driven capabilities.", noParams},
        {"render.stats", "RHI draw, triangle, GPU-driven culling and spatial index counters per pass, excluding UI.", noParams},
        {"render.culling", "GPU-driven frustum/distance/Hi-Z culling rates, cluster early-out and per-LOD counts.",
            AgentSchema::Deferred(PageSchema)},
        {"render.lights", "All scene lights ordered by selection rank, slot and exclusion reason.", nodes},
        {"render.node_status", "Per-model render route, resources, submissions and shadows.", nodes},
        {"render.material_status", "Material values and warnings. Use full detail for per-slot texture generation, fallbacks and cache stats.", materials},
        {"render.visibility", "Frame bounds, frustum and submission evidence, without assuming pixel visibility.", subtree},
        {"camera.project", "Project world points to top-left framebuffer pixels and device depth.",
            R"({"type":"object","properties":{"points":{"type":"array"}}})"_schema},
        {"camera.screen_ray", "Compute world rays from framebuffer pixels.",
            R"({"type":"object","properties":{"pixels":{"type":"array"}}})"_schema},
        {"camera.unproject", "Map pixels to the given device depth or world plane [nx,ny,nz,d].",
            R"({"type":"object","properties":{"pixels":{"type":"array"},"depth":{"type":"number"},
                "depths":{"type":"array"},"plane":{"type":"array"}}})"_schema},
        {"camera.screen_bounds", "Clipped screen rectangles of node or subtree bounds.", subtree},
        {"camera.frustum", "Current view-projection matrix and world-space clipping planes.", noParams},
    };
    for (const auto& command : commands)
    {
        const std::string name = command.name;
        registered.push_back(name);
        server.RegisterCommand({name, name.substr(0, name.find('.')), command.summary,
            command.schema, AgentPermission::ReadOnly, true},
            [this, name, schema = command.schema](const json& p, const AgentRequestContext& ctx) {
                if (!frame_)
                    return AgentResponse::Fail("frame_unavailable", "No scene frame published by this application yet.",
                        "Capture a screenshot or step the simulation in CharacterSample or FBXViewer.");
                if (!p.empty())
                {
                    const auto& properties = schema.Get().at("properties");
                    for (auto it = p.begin(); it != p.end(); ++it)
                        if (!properties.contains(it.key()))
                            return AgentResponse::Fail("invalid_params", "Unsupported parameter: " + it.key());
                }
                auto response = frame_->Query(name, p, ctx.detail);
                if (response.ok)
                {
                    auto& r = response.result;
                    if (name=="render.material_status") r["resources"]=frame_->info.surfaceStats;
                    r["render_frame"] = frame_->frame;
                    r["render_serial"] = frame_->serial;
                    r["scene_revision"] = frame_->sceneRevision;
                    r["render_revision"] = frame_->agentRevision;
                    r["camera_id"] = frame_->cameraId;
                    r["stale"] = frame_->agentRevision != ctx.currentRevision || frame_->sceneRevision != scene_.Revision();
                }
                return response;
            });
    }

    registered.push_back("texture.wait");
    server.RegisterCommand({"texture.wait", "texture",
        "Advance render resources without simulation. Wait for visible or selected material sets at target quality.",
        R"({"type":"object","properties":{
            "node":{},"nodes":{"type":"array"},"scope":{"enum":["visible","all"]},
            "quality":{"enum":["target","preview"]},"generation":{"type":"integer"},
            "timeout_ms":{"type":"integer"},"max_frames":{"type":"integer"}
        }})"_schema,
        AgentPermission::ReadOnly,false},
        [this](const json& p,const AgentRequestContext& ctx) -> AgentResponse {
            using Clock = std::chrono::steady_clock;
            if (!server_.HasRenderDiagnosticFrame()) return AgentResponse::Fail("unavailable","No resource frame hook");
            const auto quality=p.value("quality","target");
            const auto scope=p.value("scope",p.contains("node") || p.contains("nodes") ? "all" : "visible");
            const int timeout=p.value("timeout_ms",15000), frames=p.value("max_frames",4096);
            if ((quality!="target" && quality!="preview") || (scope!="visible" && scope!="all") ||
                timeout<1 || timeout>120000 || frames<1 || frames>4096 ||
                (p.contains("node") && p.contains("nodes")))
                return AgentResponse::Fail("invalid_params","Invalid texture wait parameters");
            std::string error;
            std::set<NodeId> roots;
            if (p.contains("node") || p.contains("nodes"))
            {
                auto tokens=p.contains("nodes")?p.at("nodes"):json::array({p.at("node")});
                if (!tokens.is_array() || tokens.empty() || tokens.size()>4096)
                    return AgentResponse::Fail("invalid_params","Expected 1..4096 nodes");
                for (auto& token:tokens)
                {
                    auto* node=scene_.ResolveNode(token,error);
                    if (!node) return AgentResponse::Fail("node_not_found",error);
                    roots.insert(node->Id());
                }
            }
            const auto start=Clock::now();
            const auto sceneRevision=scene_.Revision();
            std::set<uint64_t> target;
            for (int frame=1; frame<=frames; ++frame)
            {
                {
                    ScopedSurfacePreparation all(scope=="all");
                    const auto previous = serial_;
                    if (!server_.RenderDiagnosticFrame(error) || !frame_ || serial_ == previous)
                        return AgentResponse::Fail("refresh_failed",error.empty() ?
                            "Texture wait requires a newly published frame." : error);
                }
                if (frame_->sceneRevision!=sceneRevision || frame_->agentRevision!=ctx.currentRevision)
                    return AgentResponse::Fail("stale_revision","Scene changed during texture wait");
                size_t count=0, ready=0, previews=0;
                std::set<uint64_t> current;
                std::set<NodeId> found;
                for (size_t i=0; i<frame_->nodes.size(); ++i)
                {
                    const auto& item=frame_->nodes[i];
                    if (!item.textureStatus) continue;
                    std::set<NodeId> selection;
                    if (!roots.empty())
                    {
                        for (size_t a=i;;a=frame_->nodes[a].parent)
                        {
                            if (roots.count(frame_->nodes[a].id)) selection.insert(frame_->nodes[a].id);
                            if (!a) break;
                        }
                        if (selection.empty()) continue;
                    }
                    if (!item.textureStatus->firstError.empty())
                    {
                        const auto path = frame_->Path(i);
                        json details = {{"committed",true},{"stage","surface"},{"path",path},
                            {"scene_revision",sceneRevision},{"render_serial",frame_->serial}};
                        bool matched = false;
                        for (const auto& slot : item.textureStatus->slots)
                        {
                            if (!slot.contains("error")) continue;
                            if (p.contains("generation") && (!slot.contains("surface") ||
                                slot.at("surface").at("generation") != p.at("generation"))) continue;
                            details["slot"] = slot.value("slot","");
                            details["material"] = slot.value("material","");
                            details["variant"] = slot.value("variant","");
                            if (slot.contains("surface")) details["surface"] = slot.at("surface");
                            details["message"] = slot.at("error");
                            matched = true;
                            break;
                        }
                        if (matched || !p.contains("generation"))
                        {
                            const auto reason = details.value("message",item.textureStatus->firstError);
                            return AgentResponse::Fail("texture_failed", path + ": " + reason,
                                "The scene edit is committed. Resolve the resource error and retry only failed materials.",
                                std::move(details));
                        }
                    }
                    for (const auto& row:item.textureStatus->slots)
                    {
                        if (!row.contains("surface")) continue;
                        const auto& info=row.at("surface");
                        const auto generation=info.at("generation").get<uint64_t>();
                        if (p.contains("generation") && p.at("generation")!=generation) continue;
                        if (item.overrideMaterial)
                            return AgentResponse::Fail("material_overridden",frame_->Path(i));
                        found.insert(selection.begin(),selection.end());
                        current.insert(generation);
                        ++count;
                        if (info.at("quality")=="target") ++ready;
                        if (info.at("quality")=="preview") ++previews;
                    }
                }
                if (!count || found.size()!=roots.size())
                    return AgentResponse::Fail("missing_surface","A requested set has no active matching material generation");
                if (frame==1) target=current;
                if (target!=current) return AgentResponse::Fail("stale_generation","Material generation was superseded");
                double elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
                const bool done=ready+(quality=="preview"?previews:0)==count;
                if (elapsed>timeout) return AgentResponse::Fail("timeout","Texture wait exceeded its time limit");
                if (done || (frame==frames && p.contains("max_frames")))
                    return AgentResponse::Ok({{"ready",done},{"frames",frame},{"elapsed_ms",elapsed},
                        {"render_serial",frame_->serial},{"generations",target},{"slots",count},{"target",ready},
                        {"preview",previews},{"quality",quality},{"resources",frame_->info.surfaceStats}});
            }
            return AgentResponse::Fail("timeout","Texture wait exceeded its frame limit");
        });

    registered.push_back("render.refresh");
    server.RegisterCommand({"render.refresh", "render",
        "Render one diagnostic frame without advancing simulation or reading back pixels, refreshing render.* and camera.* snapshots.",
        noParams, AgentPermission::ReadOnly, false},
        [this](const json&, const AgentRequestContext& ctx) -> AgentResponse {
            std::string error;
            if (!server_.HasRenderDiagnosticFrame())
                return AgentResponse::Fail("unavailable", "Host does not provide diagnostic frame rendering.");
            const auto previous = serial_;
            struct ExactReadback
            {
                ExactReadback() { GpuDrivenScene::RequestExactReadbackOnce(); }
                ~ExactReadback() { GpuDrivenScene::ConsumeExactReadbackRequest(); }
            } exact;
            if (!server_.RenderDiagnosticFrame(error))
                return AgentResponse::Fail("refresh_failed", error.empty() ? "Diagnostic render refresh failed." : error);
            if (!frame_ || serial_ == previous)
                return AgentResponse::Fail("frame_unavailable", "Refresh completed without publishing a scene diagnostics snapshot.");
            return AgentResponse::Ok(json{
                {"refreshed", true},
                {"render_frame", frame_->frame},
                {"render_serial", frame_->serial},
                {"scene_revision", frame_->sceneRevision},
                {"render_revision", frame_->agentRevision},
                {"camera_id", frame_->cameraId},
                {"stale", frame_->agentRevision != ctx.currentRevision || frame_->sceneRevision != scene_.Revision()},
            }, ctx.detail);
        });

    registered.push_back("rhi.export_target");
    server.RegisterCommand({"rhi.export_target", "rhi",
        "Export scene_depth, hiz_mip0..hiz_mip15, or an active lighting attachment to PNG with source value range.",
        R"({"type":"object","required":["attachment","output"],"properties":{
            "attachment":{"type":"string"},"output":{"type":"string"}
        }})"_schema, AgentPermission::ReadOnly, false},
        [this](const json& p, const AgentRequestContext&) -> AgentResponse {
            if (!frame_)
                return AgentResponse::Fail("unavailable", "Render a frame before exporting an attachment.");
            if (!p.contains("attachment") || !p["attachment"].is_string() ||
                !p.contains("output") || !p["output"].is_string())
                return AgentResponse::Fail("invalid_params", "Expected string 'attachment' and 'output'.");

            const std::string attachment = p["attachment"].get<std::string>();
            const auto& targets = frame_->info.exportTargets;
            const auto it = targets.find(attachment);
            int mipLevel = -1;
            if (attachment == "scene_depth")
            {
                mipLevel = -1;
            }
            else if (attachment.rfind("hiz_mip", 0) == 0 && attachment.size() > 7u)
            {
                const std::string numStr = attachment.substr(7u);
                int parsed = -1;
                const auto res = std::from_chars(numStr.data(), numStr.data() + numStr.size(), parsed);
                if (res.ec != std::errc{} || res.ptr != numStr.data() + numStr.size() || parsed < 0 || parsed >= 16)
                    return AgentResponse::Fail("invalid_params", "Hi-Z mip index out of range [0, 15]: " + attachment);
                mipLevel = parsed;
            }
            else if (it == targets.end())
                return AgentResponse::Fail("invalid_params", "Unknown or inactive attachment: " + attachment);
            if (it == targets.end() && !frame_->info.exportHiZ)
                return AgentResponse::Fail("unavailable", "No depth pre-pass / Hi-Z target available on this host.");

            const std::string rawOut = p["output"].get<std::string>();
            if (rawOut.empty())
                return AgentResponse::Fail("invalid_params", "output path must be non-empty.");
            const std::filesystem::path outPath = std::filesystem::u8path(rawOut).lexically_normal();
            if (!outPath.has_filename())
                return AgentResponse::Fail("invalid_params", "output path must include a file name.");
            for (const auto& part : outPath)
            {
                if (part == "..")
                    return AgentResponse::Fail("invalid_params", "output path must not contain parent traversal ('..').");
            }

            std::vector<std::uint8_t> rgba;
            uint32 w = 0u, h = 0u;
            float minD = 1.0f, maxD = 0.0f;
            std::string err;
            const bool exported = it != targets.end() ? it->second(rgba, w, h, minD, maxD, err)
                : frame_->info.exportHiZ(mipLevel, rgba, w, h, minD, maxD, err);
            if (!exported)
                return AgentResponse::Fail("export_failed", err.empty() ? "Failed to export target." : err);

            std::vector<std::uint8_t> png;
            if (!MeshGen::EncodeRgba8Png(static_cast<int>(w), static_cast<int>(h), rgba.data(), png, err))
                return AgentResponse::Fail("export_failed", err.empty() ? "PNG encoding failed." : err);

            std::error_code ec;
            if (outPath.has_parent_path())
                std::filesystem::create_directories(outPath.parent_path(), ec);
            std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
            if (!out)
                return AgentResponse::Fail("export_failed", "Cannot open output path: " + outPath.u8string());
            out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
            out.close();
            if (!out)
                return AgentResponse::Fail("export_failed", "Failed writing PNG file: " + outPath.u8string());

            return AgentResponse::Ok(json{
                {"output", outPath.u8string()},
                {"saved", outPath.u8string()},
                {"attachment", attachment},
                {"width", w},
                {"height", h},
                {"min_value", minD},
                {"max_value", maxD},
                {"min_depth", minD},
                {"max_depth", maxD},
                {"png_bytes", png.size()},
            });
        });
}

SceneDiagnostics::~SceneDiagnostics() = default;

} // namespace Aurora
