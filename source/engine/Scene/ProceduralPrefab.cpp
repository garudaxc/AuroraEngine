#include "Scene/ProceduralPrefab.h"
#include "Scene/ProceduralQuality.h"
#include "Scene/ColliderComponent.h"
#include "Scene/InstanceComponent.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>

namespace Aurora
{
using nlohmann::json;
const TypeDesc& PrefabInstance::StaticTypeDesc()
{
    static const auto desc = TypeBuilder<PrefabInstance>("PrefabInstance", "Procedural assembly source").Build();
    return desc;
}

std::unique_ptr<SceneComponent> PrefabInstance::Clone() const { return std::make_unique<PrefabInstance>(*this); }

json PrefabInstance::Serialize(AgentDetailLevel detail) const
{
    json obj = {{"asset", asset}, {"seed", seed}, {"angles", angles}, {"params", params}};
    if (forcedLod >= 0)
        obj["forced_lod"] = forcedLod;
    if (!instances.is_null() && detail == AgentDetailLevel::Full)
        obj["instances"] = instances;
    if (!excluded.empty())
        obj["excluded"] = excluded;
    return obj;
}

bool PrefabInstance::Deserialize(const json& data, std::string& error)
{
    if (!data.is_object() || !data.contains("asset") || !data["asset"].is_string())
    {
        error = "Expected prefab asset.";
        return false;
    }
    asset = data.at("asset").get<std::string>();
    if (data.contains("seed") && (!data["seed"].is_number_integer() ||
                                  (!data["seed"].is_number_unsigned() && data["seed"].get<std::int64_t>() < 0)))
    {
        error = "Expected nonnegative integer seed.";
        return false;
    }
    seed = data.value("seed", std::uint64_t{0});
    if (data.contains("forced_lod") &&
        (!data["forced_lod"].is_number_integer() || data["forced_lod"] < -1 || data["forced_lod"] > 3))
    {
        error = "Invalid forced_lod.";
        return false;
    }
    forcedLod = data.value("forced_lod", -1);
    if (data.contains("excluded"))
    {
        const auto& indices = data.at("excluded");
        if (!indices.is_array() || !data.contains("instances") || !data.at("instances").is_object() ||
            std::any_of(indices.begin(), indices.end(),
                        [](const json& index) { return !index.is_number_integer() || index < 0 || index >= 1000000; }))
        {
            error = "Invalid detached instance indices.";
            return false;
        }
    }
    excluded = data.value("excluded", std::set<std::uint32_t>{});
    params = data.value("params", json::object());
    angles = data.value("angles", json::object());
    instances = data.value("instances", json(nullptr));
    return true;
}

bool PrefabInstance::ApplyPatch(const json&, bool, std::string& error)
{
    error = "Use set_prefab_params to edit an assembly.";
    return false;
}

json PrefabAssembly::Describe(AgentDetailLevel detail) const
{
    const auto limit = detail == AgentDetailLevel::Summary ? size_t(32) : (std::numeric_limits<size_t>::max)();
    auto list = json::array();
    size_t geometryBytes = 0;
    std::set<std::uint64_t> counted;
    for (const auto& g : groups)
        if (counted.insert(g.geometry->token).second)
            for (const auto& level : g.geometry->levels)
                geometryBytes += level.mesh.vertices.size() * sizeof(GltfStaticVertex) +
                                 level.mesh.indices.size() * sizeof(std::uint32_t);
    for (const auto& g : groups)
    {
        if (list.size() == limit)
            break;
        auto levels = json::array();
        for (const auto& l : g.geometry->levels)
        {
            levels.push_back({{"screen_size", l.threshold},
                              {"triangles", l.mesh.indices.size() / 3},
                              {"slots", l.mesh.subMeshes.size()}});
            ProceduralQuality::DescribeProcessing(l.mesh.processing, levels.back());
        }
        list.push_back({{"name", g.name},
                        {"geometry_token", g.geometry->token},
                        {"lods", levels},
                        {"part_count", g.parts.size()}});
        if (detail == AgentDetailLevel::Full)
            list.back()["parts"] = g.parts;
    }
    auto jointList = json::object();
    for (auto it = joints.begin(); it != joints.end() && jointList.size() < limit; ++it)
        jointList[it.key()] = it.value();
    auto visibleAnchors = json::object();
    for (auto it = anchors.begin(); it != anchors.end() && visibleAnchors.size() < limit; ++it)
        visibleAnchors[it.key()] = it.value();
    auto omitted =
        groups.size() - list.size() + joints.size() - jointList.size() + anchors.size() - visibleAnchors.size();
    auto refs = json::object();
    for (auto it = dependencies.begin(); it != dependencies.end(); ++it)
    {
        const auto count = (std::min)(limit, it.value().size());
        refs[it.key()] = json(it.value().begin(), it.value().begin() + count);
        omitted += it.value().size() - count;
    }
    return {{"lod_sphere", {lodSphere.x, lodSphere.y, lodSphere.z, lodSphere.w}},
            {"geometry_buffer_bytes", geometryBytes},
            {"anchors", std::move(visibleAnchors)},
            {"dependencies", std::move(refs)},
            {"compile",
             {{"scopes_reused", scopesReused},
              {"scopes_bound", scopes.size() - scopesReused},
              {"groups_reused", groupsReused},
              {"groups_built", groups.size() - groupsReused},
              {"mesh_evaluations", meshEvaluations},
              {"mesh_cache_hits", meshCacheHits}}},
            {"groups", std::move(list)},
            {"colliders", proxies.size()},
            {"joints", std::move(jointList)},
            {"group_count", groups.size()},
            {"joint_count", joints.size()},
            {"truncated", omitted > 0},
            {"omitted", omitted}};
}

namespace
{
bool Placements(const json& spec, std::vector<InstanceRecord>& records, std::string& error)
{
    InstanceComponent batch;
    if (!spec.is_object() || !batch.ApplyPatch(spec, false, error))
    {
        if (error.empty())
            error = "Expected a prefab instance distribution.";
        return false;
    }
    records = batch.Instances();
    if (records.empty())
    {
        error = "Empty prefab distribution.";
        return false;
    }
    for (const auto& r : records)
        if (r.scale.x != r.scale.y || r.scale.y != r.scale.z || r.scale.x <= 0)
        {
            error = "Prefab instances require positive uniform scales.";
            return false;
        }
    return true;
}
} // namespace

SceneNode* PrefabInstance::Extract(std::uint32_t index, const std::string& name, std::string& error)
{
    std::vector<InstanceRecord> placements;
    if (!Placements(instances, placements, error))
        return nullptr;
    if (index >= placements.size() || excluded.count(index) || placements.size() <= excluded.size() + 1)
    {
        error = "Invalid, already detached or last placement.";
        return nullptr;
    }
    auto& root = OwnerScene()->CreateNode(name, Owner());
    auto& detached = root.AddComponent<PrefabInstance>();
    detached.asset = asset;
    detached.params = params;
    detached.angles = angles;
    detached.seed = seed;
    detached.forcedLod = forcedLod;
    const auto& r = placements[index];
    root.SetLocalTransform(Transform::FromMatrix(BuildInstanceLocalMatrix(r)));
    const auto c = r.colorTint;
    detached.instances = {
        {"mode", "explicit"},
        {"explicit_instances", json::array({{{"position", {0, 0, 0}}, {"color_tint", {c.x, c.y, c.z, c.w}}}})}};
    excluded.insert(index);
    if (!detached.Rebuild(error) || !Rebuild(error))
        return nullptr;
    return &root;
}

bool PrefabInstance::Rebuild(std::string& error)
{
    auto* scene = OwnerScene();
    if (!scene)
    {
        error = "Detached prefab.";
        return false;
    }
    PrefabAssembly plan;
    if (!Compile(scene->ProceduralAssets(), plan, error))
        return false;
    std::vector<InstanceRecord> records(1);
    if (!instances.is_null())
    {
        if (!Placements(instances, records, error))
            return false;
        if (!excluded.empty())
        {
            if (*excluded.rbegin() >= records.size() || excluded.size() >= records.size())
            {
                error = "Invalid detached prefab index.";
                return false;
            }
            std::size_t write = 0;
            for (std::uint32_t i = 0; i < records.size(); ++i)
                if (!excluded.count(i))
                    records[write++] = records[i];
            records.resize(write);
        }
        if (records.size() * plan.proxies.size() > 16384 || records.size() * plan.groups.size() > 1000000)
        {
            error = "Prefab exceeds proxy or instance budget.";
            return false;
        }
    }
    std::map<std::string, SceneNode*> previous;
    std::set<std::string> occupied;
    for (auto* child : Owner()->Children())
    {
        if (child->IsPrefabDerived())
            previous.emplace(child->Name(), child);
        else
            occupied.insert(child->Name());
    }
    for (const auto& g : plan.groups)
        if (!occupied.insert(g.name).second)
        {
            error = "Prefab group name conflict: " + g.name;
            return false;
        }
    for (const auto& p : plan.proxies)
        if (!occupied.insert("proxy_" + p.name).second)
        {
            error = "Prefab collider name conflict: " + p.name;
            return false;
        }
    auto acquire = [&](const std::string& name) -> SceneNode&
    {
        auto it = previous.find(name);
        if (it != previous.end())
        {
            auto* child = it->second;
            previous.erase(it);
            return *child;
        }
        auto& child = scene->CreateNode(name, Owner());
        child.prefabDerived_ = true;
        return child;
    };

    // Instance matrices are local to their own model, so precompose the joint before each placement.
    auto place = [&](SceneNode& child, const Transform& local, Vector4f tint, bool tintable)
    {
        const Transform wanted = instances.is_null() ? local : Transform{};
        auto current = child.LocalTransform().GetMatrix();
        auto desired = wanted.GetMatrix();
        if (std::memcmp(&current, &desired, sizeof(current)) != 0)
            child.SetLocalTransform(wanted);
        if (instances.is_null() && (!tintable || (tint.x == 1 && tint.y == 1 && tint.z == 1)))
        {
            if (child.GetComponent<InstanceComponent>())
                child.RemoveComponent<InstanceComponent>();
            return;
        }
        auto placed = records;
        for (auto& r : placed)
        {
            if (!instances.is_null())
            {
                auto t = Transform::FromMatrix(local.GetMatrix() * BuildInstanceLocalMatrix(r));
                r.position = t.GetTranslation();
                r.rotation = t.GetRotation();
                r.scale = t.GetScale();
            }
            if (!tintable)
                r.colorTint = Vector4f(1, 1, 1, 1);
            r.colorTint.x *= tint.x;
            r.colorTint.y *= tint.y;
            r.colorTint.z *= tint.z;
        }
        auto& inst = child.AddComponent<InstanceComponent>();
        const auto same = [](const InstanceRecord& a, const InstanceRecord& b)
        {
            const auto x = PackGpuInstanceData(a), y = PackGpuInstanceData(b);
            return std::memcmp(&x, &y, sizeof(x)) == 0;
        };
        if (inst.mode_ != InstanceDistributionMode::Explicit ||
            !std::equal(placed.begin(), placed.end(), inst.explicitInstances_.begin(), inst.explicitInstances_.end(),
                        same))
            inst.SetExplicitInstances(std::move(placed));
    };
    for (const auto& g : plan.groups)
    {
        auto& child = acquire(g.name);
        auto& model = child.AddComponent<ModelComponent>();
        if (model.prefabGeometry_ != g.geometry)
        {
            model.source_ = ModelSource::Procedural;
            model.prefabGeometry_ = g.geometry;
            model.proceduralAsset_ = "@prefab/" + std::to_string(g.geometry->token);
            model.localBounds_ = g.geometry->bounds;
            model.MarkGeometryDirty();
        }
        const auto& sphere = plan.lodSphere;
        const auto center = g.transform.Inverse().TransformPoint(Vector3f(sphere.x, sphere.y, sphere.z));
        model.prefabLodSphere_ = Vector4f(center.x, center.y, center.z, sphere.w);
        model.forcedLod_ = forcedLod;
        place(child, g.transform, g.tint, g.tintable);
    }
    for (const auto& p : plan.proxies)
    {
        auto& child = acquire("proxy_" + p.name);
        auto& collider = child.AddComponent<ColliderComponent>();
        ColliderComponent desired;
        if (!desired.ApplyPatch(p.collider, false, error))
            return false;
        const auto old = collider.Serialize(AgentDetailLevel::Full);
        if (old != desired.Serialize(AgentDetailLevel::Full))
        {
            collider = desired;
            collider.MarkColliderDirty();
        }
        place(child, p.transform, Vector4f(1, 1, 1, 1), false);
    }
    for (const auto& removed : previous)
        if (!scene->DeleteNode(removed.second->Id(), true, error))
            return false;
    lastBuild_ = std::make_shared<PrefabAssembly>(std::move(plan));
    ++buildCount_;
    MarkSceneDirty("prefab.rebuild");
    return true;
}
} // namespace Aurora
