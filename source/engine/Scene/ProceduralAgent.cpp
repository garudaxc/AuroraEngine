#include "Scene/SceneAgentBridge.h"
#include "Scene/InstanceComponent.h"
#include "Scene/ProceduralPreview.h"
#include "Scene/ProceduralPrefab.h"
#include "Scene/ProceduralQuality.h"
#include "Render/MeshGen/MeshOps.h"
#include "Render/MeshGen/SurfaceGraph.h"
#include "Render/ProceduralMesh.h"
#include "Resource/AssetCatalog.h"
#include "Resource/AuroraMesh.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace Aurora
{
namespace
{
using nlohmann::json;
using namespace MeshGen;
using namespace ReflectionDetail;

constexpr std::size_t MaxSamples = 4096;

AgentResponse Invalid(std::string message)
{
    return AgentResponse::Fail("invalid_params", std::move(message));
}

bool ImportSurface(const ModelComponent& model, MeshNodeValue& value, std::string& error)
{
    GltfStaticScene data;
    if (model.source_ == ModelSource::Primitive)
    {
        auto generated = GenerateProceduralMesh(model.primitiveKind_, model.primitiveSize_, model.primitiveSegments_);
        data.vertices = std::move(generated.vertices);
        data.indices = std::move(generated.indices);
    }
    else if (model.source_ == ModelSource::CatalogAsset)
    {
        AssetCatalogEntry catEntry;
        if (!AssetCatalog::Global().Resolve(model.assetPath_, catEntry, error))
            return false;
        AuroraMeshData meshData;
        if (!ReadAuroraMeshFile(catEntry.ResolveAssetFile(catEntry.meshFile), meshData, error))
            return false;
        const auto& lod0 = meshData.lods.front();
        data.vertices.assign(
            meshData.vertices.begin() + static_cast<std::ptrdiff_t>(lod0.vertexOffset),
            meshData.vertices.begin() + static_cast<std::ptrdiff_t>(lod0.vertexOffset + lod0.vertexCount));
        data.indices.assign(
            meshData.indices.begin() + static_cast<std::ptrdiff_t>(lod0.indexOffset),
            meshData.indices.begin() + static_cast<std::ptrdiff_t>(lod0.indexOffset + lod0.indexCount));
        data.materials.reserve(catEntry.materials.size());
        for (const auto& mat : catEntry.materials)
        {
            GltfStaticMaterial gm;
            gm.name = mat.slot.empty() ? "default" : mat.slot;
            data.materials.push_back(std::move(gm));
        }
        data.subMeshes.reserve(lod0.subMeshCount);
        for (std::uint32_t s = 0; s < lod0.subMeshCount; ++s)
        {
            const auto& sub = meshData.subMeshes[static_cast<std::size_t>(lod0.firstSubMesh) + s];
            GltfStaticSubMesh gsm;
            gsm.firstIndex = sub.firstIndex;
            gsm.indexCount = sub.indexCount;
            gsm.materialIndex = static_cast<int>(sub.materialSlot);
            data.subMeshes.push_back(gsm);
        }
    }
    else if (model.source_ != ModelSource::GltfStatic)
    {
        error = "Source node needs a procedural, primitive, gltf_static or catalog_asset Model.";
        return false;
    }
    else if (!LoadGltfStaticScene(std::filesystem::u8path(model.assetPath_), data, error))
        return false;

    const MeshEvalBudget budget;
    if (data.vertices.size() > budget.maxVertices || data.indices.size() / 3 > budget.maxTriangles)
    {
        error = "Static surface exceeds MeshGen vertex or triangle budget.";
        return false;
    }
    value.type = "mesh";
    auto& mesh = value.mesh;
    for (const auto& v : data.vertices)
    {
        mesh.positions.emplace_back(v.position[0], v.position[1], v.position[2]);
        mesh.uvs.emplace_back(v.uv0[0], v.uv0[1]);
    }
    for (std::size_t i = 0; i + 2 < data.indices.size(); i += 3)
        mesh.triangles.push_back({{data.indices[i], data.indices[i + 1], data.indices[i + 2]}, 0});
    for (const auto& part : data.subMeshes)
    {
        if (part.materialIndex < 0 || static_cast<std::size_t>(part.materialIndex) >= data.materials.size())
            continue;
        const auto id = mesh.materials.Intern(data.materials[part.materialIndex].name);
        const std::size_t end = (static_cast<std::size_t>(part.firstIndex) + part.indexCount) / 3;
        for (std::size_t i = part.firstIndex / 3; i < end && i < mesh.triangles.size(); ++i)
            mesh.triangles[i].matId = id;
    }
    return true;
}

// Resolve exactly the same parameter overrides that a node uses, then overlay
// optional hypothetical parameters. No cache, renderer or scene state is changed.
bool EvaluateSource(Scene& scene, const json& p, MeshNodeValue& value, const SceneNode*& node, std::string& error)
{
    if (p.contains("node") + p.contains("asset") + p.contains("mesh_graph") != 1 ||
        (p.contains("params") && !p["params"].is_object()))
    {
        error = "Specify exactly one of mesh_graph, asset or node, and optional object params.";
        return false;
    }
    json overrides = json::object();
    std::string asset = p.value("asset", "");
    if (p.contains("node"))
    {
        node = scene.ResolveNode(p.at("node"), error);
        if (!node) return false;
        const auto* model = node->GetComponent<ModelComponent>();
        if (!model)
        {
            error = "Source node has no Model component.";
            return false;
        }
        if (model->source_ != ModelSource::Procedural)
        {
            if (p.contains("graph_node") || p.contains("params"))
            {
                error = "graph_node and params require a procedural source.";
                return false;
            }
            return ImportSurface(*model, value, error);
        }
        asset = model->proceduralAsset_;
        overrides = model->proceduralParams_;
    }
    if (p.contains("params")) overrides.update(p.at("params"));
    const std::string id = p.value("graph_node", "");
    if (p.contains("mesh_graph"))
        return MeshGraph::EvaluateNode(p.at("mesh_graph"), id, value, error, overrides);
    if (const auto* named = scene.ProceduralAssets().FindMesh(asset))
        return MeshGraph::EvaluateNode(named->meshGraph, id, value, error, overrides);
    std::ifstream file(std::filesystem::u8path(asset), std::ios::binary);
    if (!file)
    {
        error = "Unknown procedural asset: " + asset;
        return false;
    }
    const json doc = json::parse(file);
    return MeshGraph::EvaluateNode(doc.contains("mesh_graph") ? doc.at("mesh_graph") : doc, id, value, error, overrides);
}

bool InspectSource(Scene& scene, const json& p, MeshNodeValue& value, std::string& error)
{
    const SceneNode* node = nullptr;
    if (p.contains("group") || p.contains("lod"))
    {
        if (!p.contains("node") || !p.contains("group") || p.contains("asset") || p.contains("mesh_graph") ||
            p.contains("params") || p.contains("graph_node") || p.contains("finalized"))
        {
            error = "For a compiled prefab specify node, group and optional lod.";
            return false;
        }
        node = scene.ResolveNode(p.at("node"), error);
        if (!node)
            return false;
        const auto* instance = node->GetComponent<PrefabInstance>();
        const auto* build = instance ? instance->LastBuild() : nullptr;
        if (!build)
        {
            error = "Expected a compiled prefab root.";
            return false;
        }
        std::uint64_t lod = 0;
        if (p.contains("lod") && !ParseUInt64(p.at("lod"), lod, 0, 3, error))
            return false;
        for (auto& group : build->groups)
            if (group.name == p.at("group") && lod < group.geometry->levels.size())
            {
                const auto& model = group.geometry->levels[lod].mesh;
                if (model.indices.empty())
                {
                    error = "Prefab group omitted at this LOD.";
                    return false;
                }
                ProceduralQuality::ReadCompiledMesh(model, value);
                value.id = group.name;
                return true;
            }
        error = "Unknown prefab group or LOD.";
        return false;
    }
    if (!EvaluateSource(scene, p, value, node, error))
        return false;
    if (p.value("finalized", false))
    {
        if (value.type != "mesh")
        {
            error = "Only meshes can be finalized.";
            return false;
        }
        ProceduralModelData model;
        if (!FinalizeMesh(value.mesh, value.creaseAngleDeg, {}, model, error))
            return false;
        ProceduralQuality::ReadCompiledMesh(model, value);
    }
    return true;
}

bool IsUniform(const Matrix4f& m)
{
    const Vector3f x(m._11, m._12, m._13), y(m._21, m._22, m._23), z(m._31, m._32, m._33);
    const float eps = x.LengthSQ() * 1e-4f;
    return x.Cross(y).Dot(z) > 0 && std::abs(x.LengthSQ() - y.LengthSQ()) < eps &&
        std::abs(x.LengthSQ() - z.LengthSQ()) < eps &&
        std::abs(x.Dot(y)) < eps && std::abs(y.Dot(z)) < eps && std::abs(z.Dot(x)) < eps;
}

void ToWorld(RawTriangleMesh& mesh, const SceneNode& node)
{
    const auto& m = node.WorldMatrix();
    for (auto& v : mesh.positions) v *= m;
    if (node.WorldScale().x < 0.0f)
        for (auto& tri : mesh.triangles) std::swap(tri.idx[1], tri.idx[2]);
}

AgentResponse SampleSource(Scene& scene, const json& p, bool surface)
{
    if (!p.contains("points") || !p.at("points").is_array() || p.at("points").empty() ||
        p.at("points").size() > MaxSamples)
        return Invalid("Provide an array of 1..4096 points.");
    const std::string space = p.value("space", "local");
    if (space != "local" && space != "world") return Invalid("space must be local or world.");
    std::string error;
    MeshNodeValue value;
    const SceneNode* node = nullptr;
    if (!EvaluateSource(scene, p, value, node, error)) return Invalid(error);
    if (surface != (value.type == "mesh"))
        return Invalid(surface ? "sample_surface needs a mesh node." : "Select a height2d, sdf2d or sdf3d graph_node.");
    const bool world = node && space == "world";
    Matrix4f inverse = Matrix4f::IDENTITY;
    if (world)
    {
        const auto& m = node->WorldMatrix();
        inverse = m.Inverse();
        if (inverse._44 == 0) return Invalid("Source transform is singular.");
        if (surface) ToWorld(value.mesh, *node);
        else
        {
            if (!value.sdf3d && (std::abs(m._31) > 1e-6f || std::abs(m._32) > 1e-6f || m._33 <= 0))
                return Invalid("World XY field sampling requires an upright source. Use sample_surface for tilted terrain.");
            if (!value.height2d && !IsUniform(m))
                return Invalid("World SDF distance requires uniform scale. Use local space.");
        }
    }
    const float base = p.value("base_z", 0.0f), scale = p.value("scale_z", 1.0f);
    if (!std::isfinite(base) || !std::isfinite(scale) || std::abs(base) > 1e4f || std::abs(scale) > 1e4f ||
        (!value.height2d && (p.contains("base_z") || p.contains("scale_z"))))
        return Invalid("base_z and scale_z apply only to height2d, range +/-10000.");
    std::vector<Vector3f> points;
    for (const auto& point : p.at("points"))
    {
        Vector3f v;
        if (value.sdf3d)
        {
            if (!ParseVec3(point, v, -1e7, 1e7, error)) return Invalid("Expected XYZ: " + error);
        }
        else
        {
            Vector2f xy;
            if (!ParseVec2(point, xy, -1e7, 1e7, error)) return Invalid("Expected XY: " + error);
            v.Set(xy.x, xy.y, 0);
        }
        points.push_back(world && !surface ? v * inverse : v);
    }
    std::vector<MeshNodeSample> samples;
    if (!value.Sample(points, samples, error, p.value("epsilon", 0.001f))) return Invalid(error);
    json rows = json::array();
    std::size_t hits = 0;
    for (auto& s : samples)
    {
        if (!s.hit)
        {
            rows.push_back(json{{"hit", false}});
            continue;
        }
        ++hits;
        json row{{"hit", true}, {"value", s.value}};
        if (value.height2d)
        {
            s.position.z = base + scale * s.value;
            s.normal.x *= scale;
            s.normal.y *= scale;
            s.normal.Normalize();
        }
        if (world && !surface)
        {
            if (value.sdf2d) s.position.z = 0.0f;
            s.position *= node->WorldMatrix();
            s.normal *= node->WorldNormalMatrix();
            s.normal.Normalize();
        }
        if (surface || value.height2d)
        {
            row["height"] = s.position.z;
            row["slope_deg"] = std::acos(std::clamp(s.normal.z, -1.0f, 1.0f)) * kRadToDeg;
        }
        else
            row["distance"] = s.value * (world ? node->WorldScale().x : 1.0f);
        row["position"] = {s.position.x, s.position.y, s.position.z};
        row["normal"] = {s.normal.x, s.normal.y, s.normal.z};
        if (surface)
        {
            row["triangle"] = s.triangle;
            row["uv"] = {s.uv.x, s.uv.y};
            for (unsigned j = 0; j < MaskCount; ++j)
                if (value.mesh.processing.channels & (1u << j))
                    row["masks"][MaskNames[j]] = s.masks[j];
            row["material"] = value.mesh.materials.NameOf(s.matId);
        }
        if (value.sdf3d) row["material"] = value.materials.NameOf(s.matId);
        rows.push_back(std::move(row));
    }
    return AgentResponse::Ok(json{{"graph_node", value.id}, {"type", value.type}, {"space", space},
        {"count", samples.size()}, {"hits", hits}, {"samples", std::move(rows)}});
}

AgentResponse Scatter(Scene& scene, SceneAgentBridge& bridge, const json& p)
{
    std::string error;
    if (!p.contains("target_node") || !p.contains("count")) return Invalid("Expected target_node and count.");
    SceneNode* target = scene.ResolveNode(p.at("target_node"), error);
    if (!target) return AgentResponse::Fail("node_not_found", error);
    if (target->IsLocked()) return AgentResponse::Fail("node_locked", "Target node is locked.");
    const auto* prototype = target->GetComponent<ModelComponent>();
    if (!prototype || (prototype->source_ != ModelSource::Primitive && prototype->source_ != ModelSource::GltfStatic &&
        prototype->source_ != ModelSource::Procedural && prototype->source_ != ModelSource::CatalogAsset))
        return Invalid("target_node needs a primitive, gltf_static, procedural or catalog_asset Model prototype.");
    const auto inverse = target->WorldMatrix().Inverse();
    if (inverse._44 == 0 || !IsUniform(target->WorldMatrix()))
        return Invalid("target_node requires an invertible, uniform world scale without shear.");
    MeshScatterParams sp;
    std::uint64_t count = 0;
    if (!ParseUInt64(p.at("count"), count, 1, InstanceComponent::kMaxInstances, error) ||
        (p.contains("seed") && !ParseUInt64(p.at("seed"), sp.seed, 0, std::nullopt, error)) ||
        (p.contains("yaw_range_deg") && !ParseVec2(p.at("yaw_range_deg"), sp.yawRangeDeg, -1e6, 1e6, error)) ||
        (p.contains("scale_range") && !ParseVec2(p.at("scale_range"), sp.scaleRange, 0.0001, 1e4, error)))
        return Invalid(error);
    sp.count = static_cast<std::uint32_t>(count);
    sp.alignNormal = p.value("align_normal", sp.alignNormal);
    sp.maxSlopeDeg = p.value("max_slope_deg", sp.maxSlopeDeg);
    sp.minDistance = p.value("min_distance", sp.minDistance);
    sp.offsetAlongNormal = p.value("offset_along_normal", sp.offsetAlongNormal);
    if (!(sp.maxSlopeDeg >= 0 && sp.maxSlopeDeg <= 180 && sp.minDistance >= 0 && sp.minDistance <= 1e4f &&
        std::abs(sp.offsetAlongNormal) <= 1e3f && sp.scaleRange.x <= sp.scaleRange.y &&
        sp.yawRangeDeg.x <= sp.yawRangeDeg.y))
        return Invalid("Invalid scatter slope, distance, offset or inverted scale/yaw range.");

    MeshNodeValue value;
    const SceneNode* source = nullptr;
    if (!EvaluateSource(scene, p, value, source, error)) return Invalid(error);
    if (value.type != "mesh" || source == target)
        return Invalid("Use a mesh surface distinct from target_node.");
    if (source) ToWorld(value.mesh, *source);

    MeshEvalBudget budget;
    budget.maxArrayCopies = InstanceComponent::kMaxInstances;
    MeshScatterStats stats;
    std::vector<Transform> placements;
    const bool success = SampleMeshScatter(value.mesh, sp, budget, placements, stats, error);
    json result{{"target_node", target->Path()}, {"graph_node", value.id}, {"seed", sp.seed},
        {"requested", stats.requested}, {"placed", stats.placed}, {"rejected", stats.rejected},
        {"attempts", stats.attempts}, {"distance_rejected", stats.distanceRejected},
        {"slope_rejected_triangles", stats.slopeRejectedTriangles}, {"eligible_triangles", stats.eligibleTriangles}};
    if (!success || placements.empty())
        return AgentResponse::Fail("scatter_failed", error.empty() ? "No placements." : error, {}, std::move(result));
    std::vector<InstanceRecord> records;
    records.reserve(placements.size());
    for (const auto& placement : placements)
    {
        const auto local = Transform::FromMatrix(placement.GetMatrix() * inverse);
        const auto& scale = local.GetScale();
        if (!(scale.x >= 0.0001f && scale.x <= 10000 && scale.y >= 0.0001f && scale.y <= 10000 &&
            scale.z >= 0.0001f && scale.z <= 10000 && std::isfinite(local.GetTranslation().LengthSQ())))
            return Invalid("Placement outside serializable local transform range.");
        records.push_back({local.GetTranslation(), local.GetRotation(), scale});
    }
    // Commit as a single undoable edit only once every placement is valid.
    auto before = bridge.CaptureUndoState();
    auto& instances = target->AddComponent<InstanceComponent>();
    instances.SetExplicitInstances(std::move(records));
    bridge.CommitExternalEdit(std::move(before), "mesh.scatter_instances");
    return AgentResponse::Ok(std::move(result));
}

json Properties(std::initializer_list<std::pair<const char*, const char*>> fields)
{
    json result = json::object();
    for (const auto& field : fields)
        result[field.first] = *field.second ? json{{"type", field.second}} : json::object();
    return result;
}

// Each mesh command extends a copy of the common source contract on first use.
json MeshSourceSchema()
{
    static const auto source = R"({
        "type":"object",
        "properties":{"mesh_graph":{"type":"object"},"asset":{"type":"string"},"node":{},
                      "graph_node":{"type":"string"},"params":{"type":"object"}},
        "oneOf":[{"required":["node"]},{"required":["mesh_graph"]},{"required":["asset"]}]
    })"_schema;
    return source.Get();
}

json SampleSchema(bool field)
{
    auto schema = MeshSourceSchema();
    auto& properties = schema["properties"];
    properties["points"] = {{"type", "array"}, {"minItems", 1}, {"maxItems", MaxSamples}};
    properties["space"] = {{"enum", {"local", "world"}}, {"default", "local"}};
    if (field)
        properties.update(Properties({{"base_z", "number"}, {"scale_z", "number"}, {"epsilon", "number"}}));
    schema["required"] = {"points"};
    return schema;
}

json InspectionSchema(bool preview)
{
    auto schema = MeshSourceSchema();
    auto& properties = schema["properties"];
    properties.update(Properties({{"group", "string"}, {"lod", "integer"}, {"finalized", "boolean"},
        {"intersections", "boolean"}, {"require_closed", "boolean"}, {"min_angle_deg", "number"}, {"max_edge", "number"}}));
    if (preview)
    {
        properties.update(Properties({{"path", "string"}, {"resolution", "integer"}, {"bounds", "object"},
            {"mode", "string"}, {"axis", "string"}, {"slice", "number"}, {"base_z", "number"}, {"scale_z", "number"}}));
        schema["required"] = {"path"};
    }
    return schema;
}

json ScatterSchema()
{
    auto schema = MeshSourceSchema();
    auto& properties = schema["properties"];
    properties.update(Properties({{"target_node", ""}, {"seed", "integer"}, {"align_normal", "boolean"},
        {"max_slope_deg", "number"}, {"min_distance", "number"}, {"offset_along_normal", "number"},
        {"yaw_range_deg", "array"}, {"scale_range", "array"}}));
    properties["count"] = {{"type", "integer"}, {"minimum", 1}, {"maximum", InstanceComponent::kMaxInstances}};
    schema["required"] = {"target_node", "count"};
    return schema;
}

json TextureMaterialSchema()
{
    static const auto material = R"({"type":"object","properties":{
        "material":{"type":"object"},"material_name":{"type":"string"},"variant":{"type":"string"}
    }})"_schema;
    return material.Get();
}
} // namespace

void SceneAgentBridge::RegisterProceduralCommands(AgentServer& server)
{
    auto add = [&](std::string name, const char* summary, AgentSchema schema, AgentPermission permission,
                   AgentCommandHandler handler, bool detail = false) {
        registeredCommands_.push_back(name);
        server.RegisterCommand({name, name.substr(0, name.find('.')), summary, std::move(schema), permission, detail},
            [handler = std::move(handler)](const json& p, const AgentRequestContext& ctx) {
                try { return handler(p, ctx); }
                catch (const json::exception& e) { return Invalid(e.what()); }
                catch (const std::invalid_argument& e) { return Invalid(e.what()); }
                catch (const std::filesystem::filesystem_error& e) { return AgentResponse::Fail("io_error", e.what()); }
            });
    };
    add("mesh.schema", "Describe MeshGen operators, port types, examples and budgets. op selects one full entry.",
        R"({"type":"object","properties":{"op":{"type":"string"}}})"_schema, AgentPermission::ReadOnly,
        [](const json& p, const AgentRequestContext& ctx) {
            const auto op = p.value("op", "");
            auto detail = op.empty() ? ctx.detail : AgentDetailLevel::Full;
            auto schema = MeshGraph::DescribeSchema(detail);
            if (!op.empty())
            {
                auto& ops = schema.at("ops");
                auto found = std::find_if(ops.begin(), ops.end(), [&](const json& item) { return item.at("op") == op; });
                if (found == ops.end()) return Invalid("Unknown MeshGen operator: " + op);
                ops = json::array({*found});
            }
            return AgentResponse::Ok(std::move(schema), detail);
        }, true);

    add("mesh.sample_surface", "Project XY points down onto the topmost triangle. Returns hits, Z, UV, material and slope.",
        AgentSchema::Deferred([] { return SampleSchema(false); }), AgentPermission::ReadOnly,
        [this](const json& p, const AgentRequestContext&) {
            return SampleSource(scene_, p, true);
        });
    add("mesh.sample_field", "Sample height2d or sdf2d at XY, sdf3d at XYZ. Returns values, gradients and positions.",
        AgentSchema::Deferred([] { return SampleSchema(true); }), AgentPermission::ReadOnly,
        [this](const json& p, const AgentRequestContext&) {
            return SampleSource(scene_, p, false);
        });
    add("mesh.diagnose", "Inspect topology, triangle quality, UVs and optional intersections in local space.",
        AgentSchema::Deferred([] { return InspectionSchema(false); }), AgentPermission::ReadOnly,
        [this](const json& p, const AgentRequestContext& ctx) {
            MeshNodeValue value;
            MeshQuality report;
            std::string error;
            if (!InspectSource(scene_, p, value, error) || !ProceduralQuality::Analyze(value, p, report, error))
                return Invalid(error);
            return ProceduralQuality::QualityReport(value, p, report, ctx.detail);
        }, true);
    add("mesh.preview", "Preview a local field, SDF slice or triangle mesh to PNG without spawning a scene node.",
        AgentSchema::Deferred([] { return InspectionSchema(true); }), AgentPermission::AssetPersist,
        [this](const json& p, const AgentRequestContext&) {
            MeshNodeValue value;
            std::string error;
            if (!InspectSource(scene_, p, value, error)) return Invalid(error);
            return PreviewMeshNode(value, p);
        });
    add("mesh.scatter_instances", "Replace target Model's Instance records with world-space surface placements in one edit.",
        AgentSchema::Deferred(ScatterSchema), AgentPermission::RuntimeMutate,
        [this](const json& p, const AgentRequestContext&) {
            return Scatter(scene_, *this, p);
        });
    add("instance.query", "Read a page of local instance records without changing history or revision.",
        R"({"type":"object","properties":{"node":{},"offset":{"type":"integer"},"limit":{"type":"integer"}},
            "required":["node"]})"_schema, AgentPermission::ReadOnly,
        [this](const json& p, const AgentRequestContext&) {
            std::string error;
            if (!p.contains("node")) return Invalid("Expected node.");
            auto* node = scene_.ResolveNode(p.at("node"), error);
            if (!node) return AgentResponse::Fail("node_not_found", error);
            auto* comp = node->GetComponent<InstanceComponent>();
            if (!comp) return AgentResponse::Fail("component_not_found", "No Instance on " + node->Path());
            bool ok = false;
            auto result = comp->InvokeAction("query_instances", p, ok, error);
            return ok ? AgentResponse::Ok(std::move(result)) : Invalid(error);
        });

    add("texture.schema", "Describe TextureGen operators, parameters, examples and recipe graphs with required inputs.",
        R"({"type":"object","properties":{"op":{"type":"string"},"recipe":{"type":"string"}}})"_schema,
        AgentPermission::ReadOnly,
        [](const json& p, const AgentRequestContext& ctx) {
            const auto detail = p.contains("op") || p.contains("recipe") ? AgentDetailLevel::Full : ctx.detail;
            return AgentResponse::Ok(DescribeTextureSchema(detail == AgentDetailLevel::Full, p.value("recipe", ""),
                p.value("op", "")), detail);
        }, true);
    auto resolveMaterial=[this](json& params) {
        if (params.contains("material_name"))
        {
            if (params.contains("material")) throw std::invalid_argument("Use material or material_name");
            const auto* named=scene_.ProceduralAssets().FindMaterial(params.at("material_name").get<std::string>());
            if (!named) throw std::invalid_argument("Unknown named material");
            params["material"]=named->definition;
        }
        if (params.contains("variant"))
        {
            if (!params.contains("material")) throw std::invalid_argument("Variant requires a material");
            params["material"]=MeshGen::MaterialVariant(params.at("material"),params.at("variant").get<std::string>());
            params.erase("variant");
        }
    };
    for (const std::string action:{"bake","prewarm"})
    {
        auto schema = action == "bake" ? AgentSchema::Deferred([] {
            auto result = TextureMaterialSchema();
            result["properties"]["output_dir"]["type"] = "string";
            return result;
        }) : AgentSchema::Deferred(TextureMaterialSchema);
        add("texture."+action,action=="bake"?"Publish one verified linear KTX2 material set.":
            "Populate the configured local surface cache.",std::move(schema),AgentPermission::AssetPersist,
            [this,action,resolveMaterial](const json& p,const AgentRequestContext&) {
                if (!hooks_.onSurfaceTool) return AgentResponse::Fail("unsupported","No surface baker");
                auto params=p;
                try {resolveMaterial(params);}
                catch (const std::exception& e) {return Invalid(e.what());}
                if (!params.contains("material")) return Invalid("Expected a material");
                if (action=="bake" && params.value("output_dir","").empty()) return Invalid("Expected output_dir");
                params["operation"]=action;
                json result;
                std::string error;
                if (!hooks_.onSurfaceTool(params,result,error)) return AgentResponse::Fail("bake_failed",error);
                return AgentResponse::Ok(std::move(result));
            });
    }
    add("texture.configure", "Configure material jobs and cache budgets, or explicitly retry failed requests.",
        R"({"type":"object","properties":{
            "budget_bytes":{"type":"integer"},"idle_bytes":{"type":"integer"},"tile_edge":{"type":"integer"},
            "preview_edge":{"type":"integer"},"max_dispatches":{"type":"integer"},"progressive":{"type":"boolean"},
            "gpu_target_ms":{"type":"number"},"cache_dir":{"type":"string"},"cache_bytes":{"type":"integer"},
            "library_dir":{"type":"string"},"max_upload_bytes":{"type":"integer"},"retry":{"type":"boolean"},
            "clear_cache":{"type":"boolean"},"fail_after":{"type":"integer"}
        }})"_schema,
        AgentPermission::RuntimeMutate, [this](const json& p, const AgentRequestContext&) {
            if (!hooks_.onSurfaceTool) return AgentResponse::Fail("unsupported","No surface baker");
            json result;
            std::string error;
            auto params=p;
            params["operation"]="configure";
            if (!hooks_.onSurfaceTool(params,result,error)) return AgentResponse::Fail("configure_failed",error);
            return AgentResponse::Ok(std::move(result));
        });
    add("texture.preview", "Evaluate a graph, recipe or material output at a mip. Request path, uv samples or both.",
        AgentSchema::Deferred([] {
            auto schema = TextureMaterialSchema();
            schema["properties"].update(Properties({{"graph", "object"}, {"recipe", "string"},
                {"graph_node", "string"}, {"path", "string"}, {"resolution", "integer"}, {"width", "integer"},
                {"height", "integer"}, {"channel", "string"}, {"measure_gpu", "boolean"}, {"tileable", "boolean"},
                {"seed", "integer"}, {"uv", "array"}, {"output", "string"}, {"mip", "integer"}}));
            return schema;
        }),
        AgentPermission::AssetPersist, [this,resolveMaterial](const json& p, const AgentRequestContext&) {
            if (!hooks_.onPreviewTexture)
                return AgentResponse::Fail("unsupported", "Application has no GPU TextureGen preview hook.");
            json result;
            std::string error;
            auto params = p;
            try {resolveMaterial(params);}
            catch (const std::exception& e) {return Invalid(e.what());}
            if (!hooks_.onPreviewTexture(params, result, error)) return AgentResponse::Fail("preview_failed", error);
            return AgentResponse::Ok(std::move(result));
        });
}
} // namespace Aurora
