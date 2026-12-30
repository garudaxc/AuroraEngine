#include "Scene/Procedural/ProceduralPrefab.h"
#include "Render/MeshGen/MeshGraph.h"
#include "Render/MeshGen/MeshOps.h"
#include "Render/MeshGen/MeshOptimize.h"
#include "Scene/ColliderComponent.h"
#include "Scene/Procedural/ProceduralAssetLibrary.h"
#include "Scene/Procedural/ProceduralBuild.h"

#include <atomic>
#include <algorithm>
#include <list>
#include <set>
#include <stdexcept>

namespace Aurora
{
using nlohmann::json;
uint64_t PrefabGeometry::NextToken()
{
    static std::atomic<uint64_t> next{1};
    return next++;
}

// Cache immutable local-space meshes before per-part transforms and slot overrides.
// Entries are shared across assemblies in this scene, bounded independently of live GPU groups.
class PrefabMeshCache
{
public:
    using Mesh = MeshGen::RawTriangleMesh;
    using MeshPtr = std::shared_ptr<const Mesh>;

    MeshPtr Find(const std::string& key)
    {
        const auto it = entries_.find(key);
        if (it == entries_.end())
            return {};
        recency_.splice(recency_.begin(), recency_, it->second.position);
        return it->second.mesh;
    }

    void Insert(const std::string& key, const MeshPtr& mesh)
    {
        constexpr size_t budget = 32 * 1024 * 1024;
        const auto bytes = key.size() * 2 + sizeof(Mesh) +
                           (mesh->positions.capacity() + mesh->normals.capacity()) * sizeof(Vector3f) +
                           mesh->uvs.capacity() * sizeof(Vector2f) + mesh->masks.capacity() * sizeof(MeshGen::VertexMasks) +
                           mesh->triangles.capacity() * sizeof(Mesh::Tri);
        if (bytes > budget)
            return;
        while (used_ + bytes > budget || entries_.size() >= 1024)
        {
            auto it = entries_.find(recency_.back());
            used_ -= it->second.bytes;
            entries_.erase(it);
            recency_.pop_back();
        }
        recency_.push_front(key);
        entries_.emplace(key, Entry{mesh, bytes, recency_.begin()});
        used_ += bytes;
    }

private:
    struct Entry
    {
        MeshPtr mesh;
        size_t bytes;
        std::list<std::string>::iterator position;
    };
    size_t used_ = 0;
    std::list<std::string> recency_;
    std::map<std::string, Entry> entries_;
};

PrefabMeshCache& ProceduralAssetLibrary::MeshCache()
{
    if (!meshCache_)
        meshCache_ = std::make_shared<PrefabMeshCache>();
    return *meshCache_;
}

// Bound parts contain no scene pointers or world matrices. Parent motion and different
// attachment frames can therefore reuse the same local expression results.
struct BoundPrefab
{
    struct Part
    {
        std::string path, attach, mesh, child, material, tint, tintKey;
        Transform pose, offset;
        std::map<std::string, Transform> anchors;
        json inputs, joint, collider;
        std::vector<Marking> markings;
        int lastLod = 3;
    };

    std::uint64_t revision = 0, seed = 0;
    size_t partCost = 0, expressionCost = 0;
    json inputs;
    std::vector<Part> parts;
};

namespace
{
void Check(bool condition, const std::string& message)
{
    if (!condition)
        throw std::invalid_argument(message);
}

void Fields(const json& obj, std::initializer_list<std::string_view> allowed)
{
    Check(obj.is_object(), "expected an object");
    for (auto it = obj.begin(); it != obj.end(); ++it)
        Check(std::find(allowed.begin(), allowed.end(), it.key()) != allowed.end(), "unknown field: " + it.key());
}

double Number(const json& v)
{
    Check(v.is_number() && std::isfinite(v.get<double>()) && std::abs(v.get<double>()) <= 1e6, "invalid finite number");
    return v.get<double>();
}

Vector3f Vec(const json& v)
{
    Check(v.is_array() && v.size() == 3, "expected [x,y,z]");
    return {float(Number(v[0])), float(Number(v[1])), float(Number(v[2]))};
}

Vector4f Color(const json& c)
{
    const auto s = c.get<std::string>();
    Check(s.size() == 7 && s[0] == '#' && s.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos,
          "expected #RRGGBB");
    auto rgb = std::stoul(s.substr(1), nullptr, 16);
    return {float(rgb >> 16) / 255.f, float((rgb >> 8) & 255) / 255.f, float(rgb & 255) / 255.f, 1};
}

json Bind(const json& declarations, const json& values)
{
    Check(declarations.is_object() && values.is_object(), "invalid parameter map");
    for (auto it = values.begin(); it != values.end(); ++it)
        Check(declarations.contains(it.key()), "unknown parameter: " + it.key());
    json bound = json::object();
    for (auto it = declarations.begin(); it != declarations.end(); ++it)
    {
        const auto& d = it.value();
        Fields(d, {"type", "default", "min", "max", "values"});
        const auto& v = values.contains(it.key()) ? values[it.key()] : d.at("default");
        const auto t = d.at("type").get<std::string>();
        if (t == "float" || t == "int")
        {
            auto x = Number(v);
            Check((t == "float" || v.is_number_integer()) && x >= d.value("min", -1e6) && x <= d.value("max", 1e6),
                  "out of range: " + it.key());
        }
        else if (t == "bool")
            Check(v.is_boolean(), "expected bool: " + it.key());
        else if (t == "vec3")
            Vec(v);
        else if (t == "color_srgb")
            Color(v);
        else if (t == "enum")
        {
            const auto& choices = d.at("values");
            Check(choices.is_array() && std::find(choices.begin(), choices.end(), v) != choices.end(),
                  "invalid enum: " + it.key());
        }
        else
            Check(false, "unknown parameter type: " + t);
        bound[it.key()] = v;
    }
    return bound;
}

struct Expressions
{
    const json& params;
    std::uint64_t seed;
    std::string part;
    int index = 0;
    size_t& remaining;

    json Eval(const json& v, int depth = 0)
    {
        Check(depth <= 24 && remaining-- > 0, "expression budget exceeded");
        if (v.is_array())
        {
            json result = json::array();
            for (const auto& child : v)
                result.push_back(Eval(child, depth + 1));
            return result;
        }
        if (!v.is_object())
            return v;
        Check(v.size() == 1, "expected one expression operator");
        const auto key = v.begin().key();
        const json& args = v.begin().value();
        if (key == "$param")
            return params.at(args.get<std::string>());
        if (key == "$index")
            return index;
        if (key == "random")
        {
            std::uint64_t state = seed ^ 14695981039346656037ull;
            for (unsigned char b : part + "/" + args.get<std::string>())
                state = (state ^ b) * 1099511628211ull;
            state = (state ^ (state >> 30)) * 0xbf58476d1ce4e5b9ull;
            state = (state ^ (state >> 27)) * 0x94d049bb133111ebull;
            return double((state ^ (state >> 31)) >> 11) / 9007199254740992.0;
        }
        Check(args.is_array() && args.size() == ((key == "select" || key == "clamp") ? 3 : 2),
              "invalid arguments: " + key);
        auto a = Eval(args[0], depth + 1);
        if (key == "select")
            return Eval(args[a.get<bool>() ? 1 : 2], depth + 1);
        auto b = Eval(args[1], depth + 1);
        if (key == "eq")
            return a == b;
        const double x = Number(a), y = Number(b);
        if (key == "lt")
            return x < y;
        if (key == "clamp")
        {
            double z = Number(Eval(args[2], depth + 1));
            Check(y <= z, "invalid clamp range");
            return std::clamp(x, y, z);
        }
        if (key == "add")
            return x + y;
        if (key == "sub")
            return x - y;
        if (key == "mul")
            return x * y;
        if (key == "div")
        {
            Check(y != 0, "division by zero");
            return x / y;
        }
        Check(false, "unknown expression: " + key);
        return {};
    }

    json Object(const json& obj)
    {
        Check(obj.is_object(), "expected parameter object");
        json result = json::object();
        for (auto it = obj.begin(); it != obj.end(); ++it)
            result[it.key()] = Eval(it.value());
        return result;
    }

    Transform Pose(const json& obj)
    {
        Transform t;
        if (obj.contains("position"))
            t.SetTranslation(Vec(Eval(obj["position"])));
        if (obj.contains("rotation_euler_deg"))
            t.SetEulerDegrees(Vec(Eval(obj["rotation_euler_deg"])));
        return t;
    }
};

struct Part
{
    std::string id;
    const ProceduralMeshAsset* asset;
    json params;
    Matrix4f meshToGroup;
    std::string material;
    json slots;
    int lastLod;
};

struct GroupPlan
{
    std::string name, tint;
    Transform pose;
    std::vector<Part> parts;
};

std::string PartKey(const Part& part, float scale)
{
    return json::array({part.asset->revision, part.params, scale}).dump();
}

PrefabMeshCache::MeshPtr GeneratePart(const Part& part, float scale)
{
    MeshGen::MeshGraph graph;
    std::string err;
    json body;
    if (!MeshGen::MeshGraph::FromJson(part.asset->meshGraph, graph, err) ||
        !graph.ResolveWithParams(part.params, body, err))
        throw std::invalid_argument(part.id + ": " + err);
    if (scale < 1)
    {
        for (auto& node : body["nodes"])
        {
            const auto op = node.at("op").get<std::string>();
            if (op == "mesh_beveled_box" || op == "mesh_beveled_cylinder")
            {
                int steps = int(std::round(node.value("bevel_segments", 2) * scale));
                if (!steps)
                    node["bevel"] = 0;
                node["bevel_segments"] = (std::max)(1, steps);
                if (op == "mesh_beveled_cylinder")
                    node["segments"] = (std::max)(3, int(std::round(node.value("segments", 24) * scale)));
            }
            if (op == "mesh_bevel")
                node["segments"] = (std::max)(1, int(std::round(node.value("segments", 1) * scale)));
            if (op == "mesh_corrugate")
                node["periods"] = (std::max)(1, int(std::round(node.value("periods", 8) * scale)));
        }
    }
    MeshGen::MeshNodeValue v;
    if (!MeshGen::MeshGraph::EvaluateNode(body, "", v, err) || v.type != "mesh")
        throw std::invalid_argument(part.id + ": expected mesh. " + err);
    return std::make_shared<MeshGen::RawTriangleMesh>(std::move(v.mesh));
}

using PartMeshes = std::map<std::string, PrefabMeshCache::MeshPtr>;

// Only the loading thread touches the scene's LRU. Hold strong references for
// this group, even when all of its parts together exceed the cache capacity.
PartMeshes PrepareParts(ProceduralAssetLibrary& library, const GroupPlan& group, const json& lods,
                        PrefabAssembly& stats, ProceduralBuild& build)
{
    struct Task
    {
        const Part* part;
        float scale;
        PartMeshes::iterator output;
    };
    PartMeshes meshes;
    std::vector<Task> tasks;
    auto& cache = library.MeshCache();
    for (const auto& part : group.parts)
    {
        for (size_t i = 0; i < lods.size() && int(i) <= part.lastLod; ++i)
        {
            const float scale = lods[i].value("segments_scale", 1.f);
            auto [pos, inserted] = meshes.try_emplace(PartKey(part, scale));
            if (!inserted) continue;
            pos->second = cache.Find(pos->first);
            if (!pos->second && scale == 1)
            {
                if (const auto* raw = part.asset->PreparedRaw(part.params))
                    pos->second = PrefabMeshCache::MeshPtr(part.asset->prepared.at(part.params.dump()), raw);
            }
            if (!pos->second) tasks.push_back({&part, scale, pos});
        }
    }
    build.Run(tasks.size(), [&](size_t i) {
        auto& task = tasks[i];
        auto mesh = GeneratePart(*task.part, task.scale);
        build.AccountPart(*mesh);
        task.output->second = std::move(mesh);
    });
    stats.meshEvaluations += tasks.size();
    for (auto& task : tasks)
        cache.Insert(task.output->first, task.output->second);
    return meshes;
}

PrefabMeshCache::MeshPtr EvaluatePart(ProceduralAssetLibrary& library, const Part& part, float scale,
                                      PrefabAssembly& stats, const PartMeshes* prepared)
{
    const auto key = PartKey(part, scale);
    if (prepared) return prepared->at(key);
    auto& cache = library.MeshCache();
    if (auto found = cache.Find(key))
    {
        ++stats.meshCacheHits;
        return found;
    }
    auto mesh = GeneratePart(part, scale);
    ++stats.meshEvaluations;
    cache.Insert(key, mesh);
    return mesh;
}

PrefabMeshCache::MeshPtr EvaluateLod(ProceduralAssetLibrary& library, const Part& part, const json& lod,
                                     PrefabAssembly& stats, const PartMeshes* prepared, ProceduralBuild* build)
{
    const float scale = lod.value("segments_scale", 1.f);
    const float ratio = lod.value("simplify_ratio", 1.f);
    if (ratio == 1)
        return EvaluatePart(library, part, scale, stats, prepared);
    const float targetError = lod.value("simplify_error", 0.01f);
    const float minAngle = lod.value("simplify_min_angle_deg", 5.f);
    const float maxEdge = lod.value("simplify_max_edge", 0.f);
    const auto key = json::array({part.asset->revision, part.params, scale, ratio, targetError, minAngle, maxEdge}).dump();
    auto& cache = library.MeshCache();
    if (auto found = cache.Find(key))
    {
        ++stats.meshCacheHits;
        return found;
    }
    auto mesh = std::make_shared<MeshGen::RawTriangleMesh>(*EvaluatePart(library, part, scale, stats, prepared));
    std::string error;
    if (!MeshGen::SimplifyMesh(*mesh, {ratio, targetError, minAngle, maxEdge}, error))
        throw std::invalid_argument(part.id + ": " + error);
    if (build) build->AccountPart(*mesh);
    cache.Insert(key, mesh);
    return mesh;
}

std::shared_ptr<const PrefabGeometry> CompileGroup(ProceduralAssetLibrary& library, const GroupPlan& group,
                                                   const json& lods, PrefabAssembly& stats, ProceduralBuild* build)
{
    // Mesh revisions are unique within the library. Material values are resolved by the renderer.
    json signature = json::array({lods});
    json materials = json::object();
    for (const auto& part : group.parts)
    {
        signature.push_back({part.asset->revision, part.params, part.material, part.lastLod, part.meshToGroup._11,
                             part.meshToGroup._12, part.meshToGroup._13, part.meshToGroup._21, part.meshToGroup._22,
                             part.meshToGroup._23, part.meshToGroup._31, part.meshToGroup._32, part.meshToGroup._33,
                             part.meshToGroup._41, part.meshToGroup._42, part.meshToGroup._43});
        for (auto slot = part.slots.begin(); slot != part.slots.end(); ++slot)
        {
            auto value = slot.value();
            if (value.is_string())
            {
                const auto* mat = library.FindMaterial(value.get<std::string>());
                Check(mat != nullptr, part.id + ": missing material for slot " + slot.key());
            }
            Check(!materials.contains(slot.key()) || materials[slot.key()] == value,
                  part.id + ": conflicting material slot " + slot.key());
            materials[slot.key()] = std::move(value);
        }
        if (!part.material.empty())
        {
            const auto* material = library.FindMaterial(part.material);
            Check(material != nullptr, "unknown material: " + part.material);
            Check(!materials.contains(part.material) || materials[part.material] == part.material,
                  part.id + ": conflicting material slot " + part.material);
            materials[part.material] = part.material;
        }
    }
    signature.push_back(materials);
    auto key = signature.dump();
    if (auto found = library.FindGeometry(key))
    {
        ++stats.groupsReused;
        return found;
    }

    auto geometry = std::make_shared<PrefabGeometry>();
    geometry->materials = std::move(materials);
    MeshGen::MeshEvalBudget budget;
    const auto prepared = build ? PrepareParts(library, group, lods, stats, *build) : PartMeshes{};
    std::vector<std::vector<PrefabMeshCache::MeshPtr>> sources(lods.size());
    geometry->levels.resize(lods.size());
    auto assemble = [&](size_t i)
    {
        std::vector<MeshGen::RawTriangleMesh> parts;
        std::string err;
        auto& level = geometry->levels[i];
        level.threshold = lods[i].at("screen_size").get<float>();
        for (const auto& part : group.parts)
        {
            if (int(i) > part.lastLod)
                continue;
            const auto& raw = sources[i][parts.size()];
            RecordMaterialInputs(*raw, part.id, part.material, level.inputs);
            auto& mesh = parts.emplace_back(*raw);
            const auto t = Transform::FromMatrix(part.meshToGroup);
            for (auto& point : mesh.positions)
                point = t.TransformPoint(point);
            if (!part.material.empty())
                MeshGen::AssignMaterialRaw(mesh, part.material);
        }
        MeshGen::RawTriangleMesh merged;
        // A whole decoration group may be absent at this distance. Keep the LOD range empty.
        if (parts.empty()) return;
        if (!MeshGen::MergeRawMeshes(parts, budget, merged, err) ||
            !MeshGen::FinalizeMesh(merged, 45, budget, level.mesh, err))
            throw std::invalid_argument(group.name + ": " + err);
        if (build) build->AccountLevel(level.mesh);
    };
    for (size_t i = 0; i < lods.size(); ++i)
    {
        size_t vertices = 0, triangles = 0;
        for (const auto& part : group.parts)
        {
            if (int(i) > part.lastLod) continue;
            auto raw = EvaluateLod(library, part, lods[i], stats, build ? &prepared : nullptr, build);
            vertices += raw->positions.size();
            triangles += raw->triangles.size();
            Check(vertices <= budget.maxVertices && triangles <= budget.maxTriangles,
                  part.id + ": group geometry budget exceeded");
            sources[i].push_back(std::move(raw));
        }
        if (!build)
        {
            assemble(i);
            sources[i].clear();
        }
    }
    if (build) build->Run(lods.size(), assemble);
    for (const auto& level : geometry->levels)
        if (!level.mesh.vertices.empty()) geometry->bounds.Merge(level.mesh.bounds);
    library.CacheGeometry(std::move(key), geometry);
    return geometry;
}

struct Mount
{
    Matrix4f local = Matrix4f::IDENTITY;
    std::string root = "body";
    int depth = 0;
};

// Public part paths use '/', scene node names are single segments. Part IDs exclude '.'.
std::string NodeName(std::string path)
{
    std::replace(path.begin(), path.end(), '/', '.');
    return path;
}

json Levels(const json& definition)
{
    const json lods = definition.value("lods", json::array({{{"level", 0}, {"screen_size", 1.0}}}));
    Check(lods.is_array() && !lods.empty() && lods.size() <= 4, "expected 1..4 lods");
    double last = 2;
    for (size_t i = 0; i < lods.size(); ++i)
    {
        const auto& lod = lods[i];
        Fields(lod, {"level", "screen_size", "segments_scale", "simplify_ratio", "simplify_error",
                     "simplify_min_angle_deg", "simplify_max_edge"});
        auto threshold = Number(lod.at("screen_size"));
        const double ratio = lod.value("simplify_ratio", 1.);
        const double error = lod.value("simplify_error", 0.01);
        const double angle = lod.value("simplify_min_angle_deg", 5.);
        const double edge = lod.value("simplify_max_edge", 0.);
        const bool constrained = lod.contains("simplify_error") || lod.contains("simplify_min_angle_deg") ||
                                 lod.contains("simplify_max_edge");
        Check(ratio >= 0.001 && ratio <= 1 && error >= 0 && error <= 1 && (i || ratio == 1) &&
                  angle >= 0 && angle <= 60 && edge >= 0 && edge <= 1e6 && (!constrained || ratio < 1),
              "invalid LOD simplification ratio, error, angle or edge limit");
        double scale = lod.value("segments_scale", 1.);
        Check(lod.at("level") == i && threshold > 0 && threshold < last && scale >= 0 && scale <= 1 &&
                  (i || (threshold == 1 && scale == 1)),
              "invalid level, threshold or segments_scale");
        last = threshold;
    }
    return lods;
}

json BindCollider(Expressions& expr, const json& spec, const std::string& id)
{
    auto desc = expr.Object(spec);
    Fields(desc, {"mode", "box_half_extents", "sphere_radius", "capsule_radius", "capsule_height", "local_offset",
                  "is_trigger", "surface_id"});
    auto mode = desc.at("mode").get<std::string>();
    Check(mode == "box" || mode == "sphere" || mode == "capsule", id + ": unsupported collider");
    if (mode == "box")
    {
        auto h = Vec(desc.at("box_half_extents"));
        Check(h.x > 0 && h.y > 0 && h.z > 0, id + ": non-positive extents");
    }
    ColliderComponent proxy;
    std::string err;
    if (!proxy.ApplyPatch(desc, true, err))
        throw std::invalid_argument(id + ": " + err);
    return desc;
}

struct AssemblyBuilder
{
    const PrefabInstance& src;
    ProceduralAssetLibrary& library;
    ProceduralBuild* build;
    PrefabAssembly result;
    std::map<std::string, Mount> mounts;
    std::map<std::string, Transform> roots{{"body", Transform{}}};
    std::map<std::pair<std::string, std::string>, GroupPlan> groups;
    size_t count = 0;
    size_t recipeBytes = 0;
    size_t expressionBudget = 100000;
    std::map<const ProceduralMeshAsset*, size_t> graphSizes;
    json lods;

    const BoundPrefab& BindScope(const std::string& asset, const std::string& prefix, const json& inputs)
    {
        const auto* def = library.FindPrefab(asset);
        Check(def != nullptr, prefix + "unknown prefab: " + asset);
        const auto revision = library.PrefabRevision(asset);
        if (const auto* previous = src.LastBuild())
        {
            const auto old = previous->scopes.find(prefix);
            if (old != previous->scopes.end())
            {
                const auto& scope = *old->second;
                if (scope.revision == revision && scope.seed == src.seed && scope.inputs == inputs)
                {
                    Check(count + scope.partCost <= 4096, prefix + "part budget exceeded");
                    Check(scope.expressionCost <= expressionBudget, prefix + "expression budget exceeded");
                    count += scope.partCost;
                    expressionBudget -= scope.expressionCost;
                    result.scopes.emplace(prefix, old->second);
                    ++result.scopesReused;
                    return scope;
                }
            }
        }

        Fields(*def, {"schema_version", "id", "parts", "parameters", "lods"});
        if (!prefix.empty() && def->contains("lods"))
            Levels(*def);
        auto scope = std::make_shared<BoundPrefab>();
        scope->revision = revision;
        scope->seed = src.seed;
        scope->inputs = inputs;
        const auto startCount = count;
        const auto startBudget = expressionBudget;
        const auto bound = Bind(def->value("parameters", json::object()), inputs);
        Expressions expr{bound, src.seed, {}, 0, expressionBudget};
        std::map<std::string, const json*> ordered;
        for (const auto& spec : def->at("parts"))
        {
            Fields(spec, {"id", "mesh", "prefab", "params", "material", "tint", "anchors", "attach", "position",
                          "rotation_euler_deg", "mesh_offset", "mobility", "joint", "collider", "last_lod", "repeat",
                          "when", "markings"});
            const auto id = spec.at("id").get<std::string>();
            Check(!id.empty() && id != "body" && id.size() <= 64 && id.find_first_of("./\\#") == std::string::npos &&
                      ordered.emplace(id, &spec).second,
                  prefix + "invalid or duplicate part id: " + id);
        }
        for (const auto& [name, source] : ordered)
        {
            const auto& spec = *source;
            const auto base = prefix + name;
            expr.index = 0;
            expr.part = base;
            const double repeats = Number(expr.Eval(spec.value("repeat", json(1))));
            Check(repeats >= 0 && repeats == std::floor(repeats) && count + repeats <= 4096,
                  base + ": part budget exceeded");
            count += size_t(repeats);
            const auto mobility = spec.value("mobility", std::string("static"));
            Check(mobility == "static" || mobility == "joint", base + ": unknown mobility");
            Check((mobility == "joint") == spec.contains("joint"), base + ": joint requires matching mobility");
            Check(!spec.contains("last_lod") ||
                      (spec.at("last_lod").is_number_integer() && spec.at("last_lod") >= 0 && spec.at("last_lod") <= 3),
                  base + ": invalid last_lod");
            if (spec.contains("prefab"))
                for (const auto* field : {"material", "tint", "mesh_offset", "collider"})
                    Check(!spec.contains(field), base + ": mesh-only field " + field);
            for (int i = 0; i < int(repeats); ++i)
            {
                expr.part = base + (spec.contains("repeat") ? "#" + std::to_string(i) : "");
                expr.index = i;
                if (spec.contains("when") && !expr.Eval(spec.at("when")).get<bool>())
                    continue;
                auto& part = scope->parts.emplace_back();
                part.path = expr.part;
                const auto attach = spec.value("attach", std::string());
                if (!attach.empty())
                    part.attach = prefix + attach;
                part.pose = expr.Pose(spec);
                part.inputs = expr.Object(spec.value("params", json::object()));
                part.lastLod = spec.value("last_lod", 3);
                if (spec.contains("joint"))
                {
                    part.joint = spec.at("joint");
                    Fields(part.joint, {"axis", "type", "limits_deg", "limits_m"});
                }
                if (spec.contains("anchors"))
                {
                    const auto& anchors = spec.at("anchors");
                    Check(anchors.is_object(), part.path + ": invalid anchors");
                    for (auto a = anchors.begin(); a != anchors.end(); ++a)
                    {
                        Fields(a.value(), {"position", "rotation_euler_deg"});
                        Check(!a.key().empty() && a.key().size() <= 64 &&
                                  a.key().find_first_of("./\\#") == std::string::npos,
                              part.path + ": invalid anchor name");
                        part.anchors.emplace(part.path + "." + a.key(), expr.Pose(a.value()));
                    }
                }
                if (spec.contains("markings"))
                {
                    const auto& markings=spec.at("markings");
                    Check(markings.is_array() && markings.size()<=32,part.path+": expected up to 32 markings");
                    std::set<std::string> ids;
                    for (const auto& label:markings)
                    {
                        Fields(label,{"id","anchor","position","rotation_euler_deg","height","normal_offset",
                                      "text","digits","icon","color","last_lod"});
                        const auto name=label.at("id").get<std::string>();
                        Check(!name.empty() && name.size()<=64 && name.find_first_of("./\\#")==std::string::npos &&
                              ids.insert(name).second,part.path+": invalid or duplicate marking "+name);
                        auto& mark=part.markings.emplace_back();
                        mark.path=part.path+"."+name;
                        auto mount=Matrix4f::IDENTITY;
                        if (label.contains("anchor"))
                        {
                            const auto it=part.anchors.find(part.path+"."+label.at("anchor").get<std::string>());
                            Check(it!=part.anchors.end(),mark.path+": unknown anchor");
                            mount=it->second.GetMatrix();
                        }
                        const float offset=float(Number(expr.Eval(label.value("normal_offset",json(.003)))));
                        mark.height=float(Number(expr.Eval(label.value("height",json(.15)))));
                        Check(offset>0 && offset<=.5f && mark.height>=.001f && mark.height<=10,mark.path+": invalid marking dimensions");
                        Transform bias;
                        bias.SetTranslation({0,-offset,0});
                        mark.local=Transform::FromMatrix(bias.GetMatrix()*expr.Pose(label).GetMatrix()*mount);
                        mark.color=label.value("color","#ffffff");
                        Color(mark.color);
                        if (label.contains("last_lod"))
                        {
                            Check(label.at("last_lod").is_number_integer() && label.at("last_lod")>=0 &&
                                  label.at("last_lod")<=3, mark.path+": invalid marking last_lod");
                            mark.lastLod=label.at("last_lod").get<int>();
                        }
                        if (label.contains("icon"))
                        {
                            Check(!label.contains("text") && !label.contains("digits"),mark.path+": select either text or icon");
                            mark.paths=label.at("icon");
                            mark.icon=TextureGen::MarkingAtlas::Icon(mark.paths);
                        }
                        else
                        {
                            if (label.contains("digits"))
                            {
                                Check(label.at("digits").is_number_integer() && label.at("digits")>=1 &&
                                      label.at("digits")<=9,mark.path+": invalid serial digits");
                                mark.digits=label.at("digits").get<unsigned>();
                            }
                            mark.text=label.value("text","");
                            TextureGen::MarkingAtlas::ValidateText(mark.text+std::string(mark.digits,'0'));
                        }
                    }
                }
                if (spec.contains("prefab"))
                {
                    part.child = spec.at("prefab").get<std::string>();
                    continue;
                }
                part.mesh = spec.at("mesh").get<std::string>();
                part.material = spec.value("material", std::string());
                if (spec.contains("mesh_offset"))
                    part.offset.SetTranslation(Vec(expr.Eval(spec.at("mesh_offset"))));
                if (spec.contains("collider"))
                    part.collider = BindCollider(expr, spec.at("collider"), part.path);
                if (spec.contains("tint"))
                {
                    const auto& tint = spec.at("tint");
                    part.tintKey = tint.dump();
                    if (tint.is_object())
                        part.tintKey += "/" + (tint.contains("$param") ? prefix : part.path);
                    part.tint = expr.Eval(tint).get<std::string>();
                    Color(part.tint);
                }
            }
        }
        scope->partCost = count - startCount;
        scope->expressionCost = startBudget - expressionBudget;
        result.scopes.emplace(prefix, scope);
        return *scope;
    }

    void Attach(const BoundPrefab::Part& part, const Mount& parent, int inheritedLastLod)
    {
        const auto& id = part.path;
        Check(parent.depth < 8, id + ": attachment depth exceeds 8");
        auto pose = part.pose.GetMatrix() * parent.local;
        auto owner = parent.root;
        if (!part.joint.is_null())
        {
            const auto& j = part.joint;
            auto axis = Vec(j.at("axis"));
            const bool slider = j.at("type") == "slider";
            const auto& range = j.at(slider ? "limits_m" : "limits_deg");
            Check((slider || j.at("type") == "hinge") && !j.contains(slider ? "limits_deg" : "limits_m") &&
                  axis.Length() > 1e-5f && std::isfinite(axis.Length()) && range.is_array() && range.size() == 2,
                  id + ": invalid joint");
            const auto& values = slider ? src.offsets : src.angles;
            const double angle = values.contains(id) ? Number(values.at(id)) : 0;
            Check(angle >= Number(range[0]) && angle <= Number(range[1]), id + ": joint out of range");
            axis.Normalize();
            Transform joint;
            if (slider)
                joint.SetTranslation(axis * float(angle));
            else
                joint.SetRotation(Quaternionf(axis, float(angle) * MeshGen::kDegToRad));
            Check(result.jointIndices.emplace(id, result.rig.size()).second, id + ": duplicate joint");
            result.rig.push_back({id, result.jointIndices.at(owner), Transform::FromMatrix(pose), axis,
                                  float(Number(range[0])), float(Number(range[1])), float(angle), slider});
            roots[id] = Transform::FromMatrix(joint.GetMatrix() * pose * roots.at(owner).GetMatrix());
            owner = id;
            pose = Matrix4f::IDENTITY;
            result.joints[id] = {{slider ? "offset_m" : "angle_deg", angle}, {"definition", j}};
        }
        for (const auto& [path, anchor] : part.anchors)
        {
            auto local = anchor.GetMatrix() * pose;
            mounts[path] = {local, owner, parent.depth + 1};
            const auto frame = local * roots.at(owner).GetMatrix();
            result.sockets[path] = {result.jointIndices.at(owner), Transform::FromMatrix(local)};
            result.anchors[path] = {{"owner", owner}, {"position", {frame._41, frame._42, frame._43}}};
        }
        const int maxLod = (std::min)(inheritedLastLod, part.lastLod);
        for (auto mark : part.markings)
        {
            Check(result.markings.size()<1024,"prefab exceeds 1024 markings");
            mark.root=owner;
            mark.parent=roots.at(owner);
            mark.local=Transform::FromMatrix(mark.local.GetMatrix()*pose);
            mark.lastLod=(std::min)(mark.lastLod,maxLod);
            result.markings.push_back(std::move(mark));
        }
        if (!part.child.empty())
        {
            Expand(part.child, id + "/", part.inputs, {pose, owner, parent.depth + 1}, maxLod);
            return;
        }
        auto matrix = part.offset.GetMatrix() * pose;
        if (!part.collider.is_null())
            result.proxies.push_back(
                {NodeName(id), Transform::FromMatrix(matrix * roots.at(owner).GetMatrix()), part.collider, owner, Transform::FromMatrix(matrix)});
        const auto* asset = library.FindMesh(part.mesh);
        Check(asset != nullptr, id + ": unknown mesh");
        auto& size = graphSizes[asset];
        if (!size)
            size = asset->meshGraph.dump().size();
        recipeBytes += size + part.inputs.dump().size();
        Check(recipeBytes <= 16 * 1024 * 1024, id + ": expanded mesh recipes exceed 16 MiB");
        auto& group = groups[{owner, part.tintKey}];
        group.name = owner;
        group.tint = part.tint;
        group.pose = roots.at(owner);
        group.parts.push_back({id, asset, part.inputs, matrix, part.material,
                               part.material.empty() ? asset->materials : json::object(), maxLod});
    }

    void Expand(const std::string& assetName, const std::string& prefix, const json& params, const Mount& origin,
                int inheritedLastLod)
    {
        const auto& scope = BindScope(assetName, prefix, params);
        std::vector<const BoundPrefab::Part*> pending;
        for (const auto& part : scope.parts)
            pending.push_back(&part);
        while (!pending.empty())
        {
            size_t unresolved = 0;
            for (const auto* part : pending)
            {
                const auto it = mounts.find(part->attach);
                if (!part->attach.empty() && it == mounts.end())
                {
                    pending[unresolved++] = part;
                    continue;
                }
                Attach(*part, part->attach.empty() ? origin : it->second, inheritedLastLod);
            }
            if (unresolved == pending.size())
                throw std::invalid_argument(pending.front()->path + ": cycle or unresolved attachment " +
                                            pending.front()->attach);
            pending.resize(unresolved);
        }
    }

    PrefabAssembly Build()
    {
        Check(src.angles.is_object() && src.offsets.is_object(), "angles/offsets must be objects");
        const auto* root = library.FindPrefab(src.asset);
        Check(root != nullptr, "unknown prefab: " + src.asset);
        lods = Levels(*root);
        Expand(src.asset, "", src.params, Mount{}, 3);
        Check(src.forcedLod < int(lods.size()), "forced_lod exceeds prefab levels");
        result.dependencies = {{"prefabs", json::array()}, {"meshes", json::array()}, {"materials", json::array()}};
        for (const auto& [kind, name] : library.Dependencies(src.asset))
            result
                .dependencies[kind == AssetDependencyKind::Prefab
                                  ? "prefabs"
                                  : (kind == AssetDependencyKind::Mesh ? "meshes" : "materials")]
                .push_back(name);
        for (auto it = src.angles.begin(); it != src.angles.end(); ++it)
            Check(result.joints.contains(it.key()) && result.joints.at(it.key()).contains("angle_deg"),
                  "unknown joint: " + it.key());
        for (auto it = src.offsets.begin(); it != src.offsets.end(); ++it)
            Check(result.joints.contains(it.key()) && result.joints.at(it.key()).contains("offset_m"),
                  "unknown slider: " + it.key());
        Check(!groups.empty(), "empty prefab");
        size_t vertices = 0;
        std::map<std::string, int> suffix;
        AABB assemblyBounds;
        std::vector<Vector3f> corners;
        for (auto& pair : groups)
        {
            auto& g = pair.second;
            auto geo = CompileGroup(library, g, lods, result, build);
            std::string inputError;
            if (!CheckGroupInputs(*geo, library, inputError))
                throw std::invalid_argument(g.name + ": " + inputError);
            for (const auto& level : geo->levels)
                vertices += level.mesh.vertices.size();
            Check(vertices <= 1000000, "prefab exceeds 1M vertices");
            geo->bounds.GetVertexPos(corners);
            for (const auto& p : corners)
                assemblyBounds.Merge(g.pose.TransformPoint(p));
            auto index = suffix[g.name]++;
            auto name = NodeName(g.name) + (index ? "#group" + std::to_string(index) : "");
            result.groups.push_back({name,
                                     g.pose,
                                     g.tint.empty() ? Vector4f(1, 1, 1, 1) : Color(g.tint),
                                     std::move(geo),
                                     !g.tint.empty(),
                                     {}, g.name});
            for (const auto& part : g.parts)
                result.groups.back().parts.push_back(part.id);
        }
        const auto center = (assemblyBounds.vMin + assemblyBounds.vMax) * 0.5f;
        result.lodSphere = Vector4f(center.x, center.y, center.z, (assemblyBounds.vMax - center).Length());
        return std::move(result);
    }
};
} // namespace

bool PrefabInstance::Compile(ProceduralAssetLibrary& library, PrefabAssembly& out, std::string& error,
                             ProceduralBuild* build) const
{
    try
    {
        out = AssemblyBuilder{*this, library, build}.Build();
        return true;
    }
    catch (const std::exception& e)
    {
        error = asset + ": " + e.what();
        return false;
    }
}

} // namespace Aurora
