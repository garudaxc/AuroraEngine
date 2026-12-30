#include "Scene/Procedural/SurfaceDistribution.h"
#include "Core/DeterministicRandom.h"
#include "Render/MeshGen/MeshGraph.h"
#include "Render/MeshGen/ProceduralMesh.h"
#include "Scene/Procedural/ProceduralBuild.h"
#include "Scene/Scene.h"
#include <algorithm>
#include <cmath>

namespace Aurora
{
namespace
{
using nlohmann::json;
using namespace MeshGen;
using namespace ReflectionDetail;

bool Fields(const json& obj, std::initializer_list<std::string_view> keys, std::string& error)
{
    if (!obj.is_object())
    {
        error = "Expected a surface rule object.";
        return false;
    }
    for (const auto& field : obj.items())
        if (std::find(keys.begin(), keys.end(), field.key()) == keys.end())
        {
            error = "Unknown surface rule field: " + field.key();
            return false;
        }
    return true;
}

json MatrixValues(const Matrix4f& matrix)
{
    return json::array_t(matrix.m, matrix.m + 16);
}

bool ReadMatrix(const json& value, Matrix4f& matrix, std::string& error)
{
    if (!value.is_array() || value.size() != 16)
    {
        error = "Expected a 4x4 surface transform.";
        return false;
    }
    for (unsigned i = 0; i < 16; ++i)
        if (!FieldTraits<float>::FromJson(value[i], matrix.m[i], std::nullopt, std::nullopt, error))
            return false;
    if (matrix._14 != 0 || matrix._24 != 0 || matrix._34 != 0 || std::abs(matrix._44 - 1) > 1e-5f)
    {
        error = "Non-affine surface transform.";
        return false;
    }
    return true;
}

std::uint64_t PlacementKey(const json& rule)
{
    // A change to the original candidate sequence invalidates positional edits.
    // Do not include the overrides or the spelling of a named mesh reference.
    json input = rule;
    input.erase("placement_key");
    input.erase("overrides");
    input.erase("asset");
    return HashString64(input.dump());
}

bool ResolveMesh(const Scene& scene, json& rule, RawTriangleMesh& mesh, std::string& error)
{
    if (rule.contains("primitive"))
    {
        const auto& spec = rule.at("primitive");
        std::uint64_t kind = 0, segments = 0;
        Vector3f size;
        if (!Fields(spec, {"kind","size","segments"}, error) ||
            !ParseUInt64(spec.at("kind"), kind, 0, static_cast<unsigned>(PrimitiveKind::Cone), error) ||
            !ParseUInt64(spec.at("segments"), segments, 3, 128, error) ||
            !ParseVec3(spec.at("size"), size, 0.001f, std::nullopt, error))
            return false;
        auto data = GenerateProceduralMesh(static_cast<PrimitiveKind>(kind), size, static_cast<unsigned>(segments));
        mesh.positions.reserve(data.vertices.size());
        for (const auto& v : data.vertices)
            mesh.positions.emplace_back(v.position[0], v.position[1], v.position[2]);
        for (std::size_t i = 0; i + 2 < data.indices.size(); i += 3)
            mesh.triangles.push_back({{data.indices[i], data.indices[i + 1], data.indices[i + 2]}, 0});
        return true;
    }

    const auto& params = rule.at("params");
    const auto id = rule.at("graph_node").get<std::string>();
    const ProceduralMeshAsset* named = nullptr;
    if (rule.contains("asset"))
    {
        named = scene.ProceduralAssets().FindMesh(rule.at("asset").get<std::string>());
        if (!named)
        {
            error = "Missing surface mesh " + rule.at("asset").dump();
            return false;
        }
        rule["mesh_graph"] = named->meshGraph;
    }
    const auto& graph = rule.at("mesh_graph");
    if (!params.is_object() || !graph.is_object() || rule.at("mesh_hash") != HashString64(graph.dump()))
    {
        error = "Surface mesh changed. Regenerate the scatter rule before reapplying edits.";
        return false;
    }
    if (named && (id.empty() || id == graph.value("output", "")))
        if (const auto* prepared = named->PreparedRaw(params))
        {
            // Only positions and topology are transformed for world-space sampling.
            mesh.positions = prepared->positions;
            mesh.triangles = prepared->triangles;
            return true;
        }
    MeshNodeValue node;
    if (!MeshGraph::EvaluateNode(graph, id, node, error, params)) return false;
    if (node.type != "mesh")
    {
        error = "Surface rule graph output must be a mesh.";
        return false;
    }
    mesh = std::move(node.mesh);
    return true;
}

bool Replay(const Scene& scene, SurfaceDistribution& distribution, std::string& error)
try
{
    json& rule = distribution.rule;
    if (!Fields(rule, {"schema_version","source_node_id","asset","mesh_graph","mesh_hash","graph_node",
            "params","primitive","source_world","target_inverse","reverse","sampling","overrides","placement_key"}, error))
        return false;
    if (rule.at("schema_version") != 1 ||
        rule.contains("asset") + rule.contains("mesh_graph") + rule.contains("primitive") != 1 ||
        !rule.at("reverse").is_boolean() ||
        (rule.contains("primitive") && (rule.contains("params") || rule.contains("graph_node") || rule.contains("mesh_hash"))))
    {
        error = "Expected v1 scatter rule with one surface source.";
        return false;
    }
    const auto& sampling = rule.at("sampling");
    Matrix4f world, inverse;
    if (!Fields(sampling, {"count","seed","align_normal","min_distance","max_slope_deg","offset_along_normal",
            "yaw_range_deg","scale_range"}, error) ||
        !distribution.Parse(sampling, error) ||
        !ReadMatrix(rule.at("source_world"), world, error) || !ReadMatrix(rule.at("target_inverse"), inverse, error))
        return false;
    RawTriangleMesh mesh;
    if (!ResolveMesh(scene, rule, mesh, error)) return false;
    if (rule.contains("overrides") && rule.at("placement_key") != PlacementKey(rule))
    {
        error = "Scatter inputs changed. Review the indexed overrides before reapplying.";
        return false;
    }
    for (auto& v : mesh.positions) v *= world;
    if (rule.at("reverse").get<bool>())
        for (auto& tri : mesh.triangles) std::swap(tri.idx[1], tri.idx[2]);
    return distribution.Sample(mesh, inverse, error);
}
catch (const json::exception& ex)
{
    error = ex.what();
    return false;
}
} // namespace

bool SurfaceDistribution::Parse(const json& options, std::string& error)
{
    auto number = [&](const char* name, float& value, double lo, double hi) {
        return !options.contains(name) || FieldTraits<float>::FromJson(options.at(name), value, lo, hi, error);
    };
    std::uint64_t count = 0;
    if (!ParseUInt64(options.at("count"), count, 1, InstanceComponent::kMaxInstances, error) ||
        (options.contains("seed") && !ParseUInt64(options.at("seed"), params.seed, 0, std::nullopt, error)) ||
        (options.contains("align_normal") && !ParseBool(options.at("align_normal"), params.alignNormal, error)) ||
        (options.contains("yaw_range_deg") && !ParseVec2(options.at("yaw_range_deg"), params.yawRangeDeg, -1e6, 1e6, error)) ||
        (options.contains("scale_range") && !ParseVec2(options.at("scale_range"), params.scaleRange, 0.0001f, 1e4, error)) ||
        !number("max_slope_deg", params.maxSlopeDeg, 0, 180) ||
        !number("min_distance", params.minDistance, 0, 1e4) ||
        !number("offset_along_normal", params.offsetAlongNormal, -1e3, 1e3))
        return false;
    if (params.scaleRange.x > params.scaleRange.y || params.yawRangeDeg.x > params.yawRangeDeg.y)
    {
        error = "Inverted scatter scale or yaw range.";
        return false;
    }
    params.count = static_cast<std::uint32_t>(count);
    return true;
}

bool SurfaceDistribution::Freeze(const Scene& scene, const SceneNode* source, const Matrix4f& inverse,
    const json& options, std::string& error)
{
    // Freeze the sampling space so moving/renaming either node later preserves
    // exactly the local placements that were accepted during authoring.
    rule = {
        {"schema_version", 1}, {"source_world", MatrixValues(source ? source->WorldMatrix() : Matrix4f::IDENTITY)},
        {"target_inverse", MatrixValues(inverse)}, {"reverse", source && source->WorldScale().x < 0.0f},
        {"sampling", {{"count", params.count}, {"seed", params.seed}, {"align_normal", params.alignNormal},
            {"max_slope_deg", params.maxSlopeDeg}, {"min_distance", params.minDistance},
            {"offset_along_normal", params.offsetAlongNormal}, {"yaw_range_deg", {params.yawRangeDeg.x, params.yawRangeDeg.y}},
            {"scale_range", {params.scaleRange.x, params.scaleRange.y}}}}
    };
    const auto* model = source ? source->GetComponent<ModelComponent>() : nullptr;
    if (source) rule["source_node_id"] = source->Id();
    if (model && model->source_ == ModelSource::Primitive)
    {
        const auto& size = model->primitiveSize_;
        rule["primitive"] = {{"kind", static_cast<unsigned>(model->primitiveKind_)},
            {"size", {size.x, size.y, size.z}}, {"segments", model->primitiveSegments_}};
    }
    else
    {
        auto merged = model ? model->proceduralParams_ : json::object();
        if (options.contains("params")) merged.update(options.at("params"));
        rule["params"] = std::move(merged);
        rule["graph_node"] = options.value("graph_node", "");
        if (options.contains("mesh_graph"))
            rule["mesh_graph"] = options.at("mesh_graph");
        else
        {
            const auto name = model ? model->proceduralAsset_ : options.value("asset", "");
            const auto* named = scene.ProceduralAssets().FindMesh(name);
            if (!named || (model && model->source_ != ModelSource::Procedural))
            {
                error = "persist_rule requires a named mesh, inline graph or primitive. Use explicit placement for external files.";
                return false;
            }
            rule["asset"] = name;
            rule["mesh_graph"] = named->meshGraph;
        }
        rule["mesh_hash"] = HashString64(rule.at("mesh_graph").dump());
    }
    if (options.contains("overrides"))
    {
        rule["overrides"] = options.at("overrides");
        rule["placement_key"] = PlacementKey(rule);
    }
    return true;
}

bool SurfaceDistribution::Sample(const RawTriangleMesh& worldMesh, const Matrix4f& inverse, std::string& error)
{
    MeshEvalBudget budget;
    budget.maxArrayCopies = InstanceComponent::kMaxInstances;
    std::vector<Transform> placements;
    if (!SampleMeshScatter(worldMesh, params, budget, placements, stats, error) || placements.empty())
    {
        if (error.empty()) error = "No placements.";
        return false;
    }
    records.reserve(placements.size());
    for (const auto& placement : placements)
    {
        const auto local = Transform::FromMatrix(placement.GetMatrix() * inverse);
        const auto& scale = local.GetScale();
        if (!(scale.x >= 0.0001f && scale.x <= 10000 && scale.y >= 0.0001f && scale.y <= 10000 &&
            scale.z >= 0.0001f && scale.z <= 10000 && std::isfinite(local.GetTranslation().LengthSQ())))
        {
            error = "Placement outside serializable local transform range.";
            return false;
        }
        records.push_back({local.GetTranslation(), local.GetRotation(), scale});
    }
    return !rule.contains("overrides") || ApplyOverrides(rule.at("overrides"), error);
}

json InstanceComponent::SerializeSource() const
{
    if (surfaceRule_.is_null() || mode_ != InstanceDistributionMode::Explicit)
        return SceneComponent::SerializeSource();
    auto rule = surfaceRule_;
    if (rule.contains("asset"))
    {
        // A later edit may have replaced or removed the original named mesh.
        // In that case retain the old graph inline, without its stale alias.
        const auto* scene = OwnerScene();
        const auto* mesh = scene ? scene->ProceduralAssets().FindMesh(rule.at("asset").get<std::string>()) : nullptr;
        if (mesh && mesh->meshGraph == rule.at("mesh_graph")) rule.erase("mesh_graph");
        else rule.erase("asset");
    }
    return {{"mode", "explicit"}, {"enabled", enabled_}, {"surface_rule", std::move(rule)}};
}

bool InstanceComponent::Deserialize(const json& data, std::string& error)
{
    if (data.contains("surface_rule") &&
        (data.value("mode", "") != "explicit" || data.contains("explicit_instances") ||
         !data.at("surface_rule").is_object()))
    {
        error = "A surface rule requires explicit mode without baked records.";
        return false;
    }
    if (!SceneComponent::Deserialize(data, error)) return false;
    surfaceRule_ = data.value("surface_rule", json(nullptr));
    return true;
}

bool RestoreSurfaceDistributions(Scene& scene, std::string& error, ProceduralBuild* build)
{
    struct Request
    {
        InstanceComponent* component;
        SurfaceDistribution distribution;
        std::string failure;
    };
    std::vector<Request> requests;
    for (auto* component : scene.FindComponents<InstanceComponent>(false))
    {
        if (component->surfaceRule_.is_null()) continue;
        requests.push_back({component, {}, {}});
        requests.back().distribution.rule = std::move(component->surfaceRule_);
    }
    auto generate = [&](std::size_t i) {
        auto& request = requests[i];
        std::string detail;
        if (!Replay(scene, request.distribution, detail))
            request.failure = detail.empty() ? "Invalid scatter rule." : std::move(detail);
    };
    if (build) build->Run(requests.size(), generate);
    else for (std::size_t i = 0; i < requests.size(); ++i) generate(i);
    for (auto& request : requests)
    {
        auto* component = request.component;
        if (!request.failure.empty())
        {
            error = component->Owner()->Path() + " surface_rule: " + request.failure;
            return false;
        }
        component->surfaceRule_ = std::move(request.distribution.rule);
        component->explicitInstances_ = std::move(request.distribution.records);
        component->MarkDirty();
    }
    return true;
}
} // namespace Aurora
