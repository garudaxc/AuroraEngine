#include "Scene/Procedural/ProceduralPrefab.h"
#include "Scene/Procedural/ProceduralQuality.h"
#include "Scene/Procedural/ProceduralAssetLibrary.h"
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

std::unique_ptr<SceneComponent> PrefabInstance::Clone() const
{
    auto copy=std::make_unique<PrefabInstance>(*this);
    copy->sourceId=0;
    copy->serialStart=0;
    copy->lastBuild_.reset();
    copy->buildCount_=0;
    if (copy->instances.contains("explicit_instances"))
        for (auto& row:copy->instances["explicit_instances"]) row.erase("serial");
    return copy;
}

json PrefabInstance::Serialize(AgentDetailLevel detail) const
{
    json obj = {{"asset", asset}, {"seed", seed}, {"angles", angles}, {"params", params}};
    if (!offsets.empty()) obj["offsets"]=offsets;
    if (sourceId) obj["source_id"]=sourceId;
    if (serialStart) obj["serial_start"]=serialStart;
    if (!materialVariant.empty()) obj["variant"]=materialVariant;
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
    auto positive=[&](const char* key,uint64_t maxValue) {
        return !data.contains(key) || (data.at(key).is_number_integer() && data.at(key)>0 && data.at(key)<=maxValue);
    };
    if (!positive("source_id",UINT64_MAX) || !positive("serial_start",999999999) ||
        (data.contains("variant") && !data.at("variant").is_string()))
    {
        error="Invalid prefab source_id, serial_start or variant";
        return false;
    }
    sourceId=data.value("source_id",uint64_t{0});
    serialStart=data.value("serial_start",0u);
    materialVariant=data.value("variant","");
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
    offsets = data.value("offsets", json::object());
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
                geometryBytes += level.mesh.vertices.size() * sizeof(GltfStaticVertex) + level.mesh.masks.size()*4 +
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
                              {"slots", l.mesh.subMeshes.size()},
                              {"vertex_stride",l.mesh.masks.empty()?48:52},
                              {"mask_bytes",l.mesh.masks.size()*4}});
            ProceduralQuality::DescribeProcessing(l.mesh.processing, levels.back());
            if (detail == AgentDetailLevel::Full)
                for (const auto& input : l.inputs)
                    levels.back()["material_inputs"].push_back(input.Describe());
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
    json appearance={{"source_id",sourceId},{"placement_count",placements.size()},{"variants",variants},
                     {"marking_count",markings.size()},{"blocks",blocks.size()}};
    size_t quads=0,atlasBytes=0,bufferBytes=0;
    std::set<std::string> pages;
    for (const auto& block:blocks)
    {
        quads+=block.glyphs;
        const auto& page=*block.geometry->markingPage;
        if (pages.insert(page.key).second) atlasBytes+=page.Bytes();
        for (auto& level:block.geometry->levels)
            bufferBytes+=level.mesh.vertices.size()*sizeof(GltfStaticVertex)+level.mesh.indices.size()*4;
        if (detail==AgentDetailLevel::Full)
            appearance["draws"].push_back({{"name",block.name},{"glyphs",block.glyphs},
                                           {"geometry_token",block.geometry->token},{"page",page.key}});
    }
    appearance["glyphs"]=quads;
    appearance["atlas_bytes"]=atlasBytes;
    appearance["atlas_pages"]=pages.size();
    appearance["geometry_bytes"]=bufferBytes;
    const size_t placementLimit=detail==AgentDetailLevel::Full?4096:4;
    for (size_t i=0;i<(std::min)(placements.size(),placementLimit);++i)
    {
        const auto& p=placements[i];
        appearance["placements"].push_back({{"index",p.index},{"id",p.id},{"serial",p.serial},
                                             {"variant",p.variant},{"labels",p.labels}});
    }
    if (placements.size()>placementLimit) omitted+=placements.size()-placementLimit;
    return {{"appearance",std::move(appearance)},
            {"lod_sphere", {lodSphere.x, lodSphere.y, lodSphere.z, lodSphere.w}},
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
    detached.offsets = offsets;
    detached.seed = seed;
    detached.forcedLod = forcedLod;
    const auto& r = placements[index];
    root.SetLocalTransform(Transform::FromMatrix(BuildInstanceLocalMatrix(r)));
    const auto c = r.colorTint;
    detached.instances = {
        {"mode", "explicit"},
        {"explicit_instances", json::array({{{"position", {0, 0, 0}}, {"color_tint", {c.x, c.y, c.z, c.w}}}})}};
    if (lastBuild_ && !lastBuild_->placements.empty())
    {
        auto& item=detached.instances.at("explicit_instances").at(0);
        if (instances.contains("explicit_instances"))
        {
            const auto& original=instances.at("explicit_instances").at(index);
            if (original.contains("labels")) item["labels"]=original.at("labels");
        }
        for (const auto& p:lastBuild_->placements)
            if (p.index==index)
            {
                detached.sourceId=sourceId;
                item["placement_id"]=p.id;
                if (p.serial) item["serial"]=p.serial;
                if (!p.variant.empty()) item["variant"]=p.variant;
            }
    }
    excluded.insert(index);
    if (!Rebuild(error) || !detached.Rebuild(error))
        return nullptr;
    return &root;
}

bool PrefabInstance::Rebuild(std::string& error, ProceduralBuild* build)
{
    auto* scene = OwnerScene();
    if (!scene)
    {
        error = "Detached prefab.";
        return false;
    }
    PrefabAssembly plan;
    if (!Compile(scene->ProceduralAssets(), plan, error, build))
        return false;
    std::vector<InstanceRecord> records(1);
    if (!instances.is_null() && !Placements(instances, records, error)) return false;
    if (!PrepareAppearance(plan, records, scene->ProceduralAssets(), error)) return false;
    if (!instances.is_null())
    {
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
    struct DrawGroup
    {
        const PrefabAssembly::Group* group;
        std::string name,variant;
    };
    std::vector<DrawGroup> draws;
    const auto& library=scene->ProceduralAssets();
    for (const auto& g:plan.groups)
    {
        bool variants=false;
        for (const auto& ref:g.geometry->materials)
        {
            const auto* named=ref.is_string()?library.FindMaterial(ref.get<std::string>()):nullptr;
            variants|=(named?named->definition:ref).contains("variants");
        }
        if (!variants || plan.variants.empty()) draws.push_back({&g,g.name,{}});
        else
            for (const auto& item:plan.variants)
                draws.push_back({&g,g.name+(item.first.empty()?"":"#"+item.first),item.first});
    }
    for (const auto& draw:draws)
        if (!occupied.insert(draw.name).second)
        {
            error="Prefab group name conflict: "+draw.name;
            return false;
        }
    for (const auto& block:plan.blocks)
        if (!occupied.insert(block.name).second)
        {
            error="Marking name conflict: "+block.name;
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

    // Factor a single placement into the node. Keep its tint/instance identity in
    // the existing stream. This also covers extract_prefab with one explicit row.
    plan.single = records.size() == 1;
    if (plan.single)
        plan.placement = Transform::FromMatrix(BuildInstanceLocalMatrix(records.front()));
    auto output = [&](SceneNode& child, const std::string& owner, const Transform& offset, bool proxy) {
        if (plan.single && !owner.empty())
            plan.outputs.push_back({plan.jointIndices.at(owner), child.Id(), offset, proxy});
    };
    auto place = [&](SceneNode& child, const Transform& local, Vector4f tint, bool tintable, const std::string* variant=nullptr)
    {
        const Transform wanted = plan.single ? Transform::FromMatrix(local.GetMatrix() * plan.placement.GetMatrix()) : Transform{};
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
        std::vector<InstanceRecord> placed;
        if (!variant) placed=records;
        else
            for (size_t i=0;i<records.size();++i)
                if (plan.placements[i].variant==*variant) placed.push_back(records[i]);
        auto multiply=[](float a,float b) {
            if (a==1 || b==1) return a*b;
            auto linear=[](float c) {return c<=.04045f?c/12.92f:std::pow((c+.055f)/1.055f,2.4f);};
            const auto v=linear(a)*linear(b);
            return v<=.0031308f?12.92f*v:1.055f*std::pow(v,1.f/2.4f)-.055f;
        };
        for (auto& r : placed)
        {
            if (plan.single)
            {
                r.position = Vector3f::ZERO;
                r.rotation = Quaternionf::IDENTITY;
                r.scale = Vector3f(1, 1, 1);
            }
            else if (!instances.is_null())
            {
                auto t = Transform::FromMatrix(local.GetMatrix() * BuildInstanceLocalMatrix(r));
                r.position = t.GetTranslation();
                r.rotation = t.GetRotation();
                r.scale = t.GetScale();
            }
            if (!tintable)
                r.colorTint = Vector4f(1, 1, 1, 1);
            r.colorTint.x = multiply(r.colorTint.x,tint.x);
            r.colorTint.y = multiply(r.colorTint.y,tint.y);
            r.colorTint.z = multiply(r.colorTint.z,tint.z);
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
    for (const auto& draw : draws)
    {
        const auto& g=*draw.group;
        auto& child = acquire(draw.name);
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
        model.prefabMaterialVariant_=draw.variant;
        const bool partition=plan.variants.size()>1 &&
            (draw.name!=g.name || std::any_of(draws.begin(),draws.end(),[&](auto& d){return d.group==&g && d.name!=g.name;}));
        output(child, g.owner, {}, false);
        place(child,g.transform,g.tint,g.tintable,partition?&draw.variant:nullptr);
    }
    for (const auto& block:plan.blocks)
    {
        auto& child=acquire(block.name);
        child.SetLocalTransform(block.local);
        output(child, block.owner, {}, false);
        auto& model=child.AddComponent<ModelComponent>();
        if (model.prefabGeometry_!=block.geometry)
        {
            model.source_=ModelSource::Procedural;
            model.prefabGeometry_=block.geometry;
            model.proceduralAsset_="@prefab/"+std::to_string(block.geometry->token);
            model.localBounds_=block.geometry->bounds;
            model.MarkGeometryDirty();
        }
        model.prefabLodSphere_=block.lodSphere;
        model.overrideMaterial_=false;
        model.castShadow_=false;
        model.forcedLod_=forcedLod;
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
        output(child, p.owner, p.offset, true);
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
