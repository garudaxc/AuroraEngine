#include "Render/MeshGen/DualContouring.h"
#include "Render/MeshGen/GlbExporter.h"
#include "Render/MeshGen/Heightfield2D.h"
#include "Render/MeshGen/MeshGraph.h"
#include "Render/MeshGen/MeshOps.h"
#include "Render/MeshGen/MeshTopology.h"
#include "Render/MeshGen/MeshQuality.h"
#include "Render/MeshGen/MeshOptimize.h"
#include "Render/MeshGen/MeshRefine.h"
#include "Render/MeshGen/ProceduralMaterial.h"
#include "Render/MeshGen/Sdf2D.h"
#include "Render/MeshGen/Sdf3D.h"
#include "Resource/GltfStaticScene.h"
#include "Scene/Procedural/ProceduralPrefab.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include "Scene/ColliderComponent.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <unordered_map>

namespace
{

using namespace Aurora;
using namespace Aurora::MeshGen;
using nlohmann::json;

int gMeshGenFailures = 0;

void MgCheck(bool cond, const char* expr, int line)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL MeshGenTests (line %d): %s\n", line, expr);
        ++gMeshGenFailures;
    }
}

#define MG_CHECK(cond) MgCheck((cond), #cond, __LINE__)

double ComputeSignedVolume(const ProceduralModelData& m)
{
    double vol = 0.0;
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3)
    {
        const auto& a = m.vertices[m.indices[i + 0]].position;
        const auto& b = m.vertices[m.indices[i + 1]].position;
        const auto& c = m.vertices[m.indices[i + 2]].position;
        const double cx = static_cast<double>(b[1]) * c[2] - static_cast<double>(b[2]) * c[1];
        const double cy = static_cast<double>(b[2]) * c[0] - static_cast<double>(b[0]) * c[2];
        const double cz = static_cast<double>(b[0]) * c[1] - static_cast<double>(b[1]) * c[0];
        vol += a[0] * cx + a[1] * cy + a[2] * cz;
    }
    return vol / 6.0;
}

bool AllFiniteAndUnitTangents(const ProceduralModelData& m)
{
    if (m.vertices.empty() || m.indices.empty() || m.subMeshes.empty())
        return false;
    for (const auto& v : m.vertices)
    {
        for (float f : v.position) if (!std::isfinite(f)) return false;
        for (float f : v.normal) if (!std::isfinite(f)) return false;
        for (float f : v.tangent) if (!std::isfinite(f)) return false;
        for (float f : v.uv0) if (!std::isfinite(f)) return false;
        const float nLen = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]);
        if (std::fabs(nLen - 1.0f) > 0.02f) return false;
        if (std::fabs(v.tangent[3]) < 0.5f) return false;
    }
    return true;
}

void TestSdf2DAndContours()
{
    auto box = MakeBox2D({2.0f, 2.0f}, 0.0f);
    MG_CHECK(box->Eval({0.0f, 0.0f}) < -0.9f);
    MG_CHECK(std::fabs(box->Eval({1.0f, 0.0f})) < 1e-4f);
    MG_CHECK(box->Eval({1.5f, 0.0f}) > 0.49f);

    auto hole = MakeCircle2D(0.5f);
    auto archProfile = MakeBool2D(SdfBoolOp::Subtract, box, hole);
    AABB2D bounds = archProfile->EstimateBounds();
    bounds.Expand(0.2f);
    std::vector<ContourLoop> loops;
    std::string err;
    MG_CHECK(ExtractSdf2DContours(*archProfile, bounds, 48, 6.0f, loops, err));
    MG_CHECK(loops.size() == 2);

    bool hasOuter = false, hasHole = false;
    for (const auto& l : loops)
    {
        if (l.signedArea > 0.0f) hasOuter = true;
        if (l.signedArea < 0.0f) hasHole = true;
    }
    MG_CHECK(hasOuter && hasHole);

    RawTriangleMesh raw;
    MeshEvalBudget budget;
    MG_CHECK(BuildContourExtrudeMesh(loops, 0.8f, 0.05f, 2, "stone", 1.0f, budget, raw, err));
    ProceduralModelData ext;
    MG_CHECK(FinalizeMesh(raw, 40.0f, budget, ext, err));
    MG_CHECK(AllFiniteAndUnitTangents(ext));
    MG_CHECK(ext.subMeshes.size() == 1 && ext.subMeshes[0].materialSlot == "stone");
    MG_CHECK(ComputeSignedVolume(ext) > 1.5); // box(4) - circle(pi*0.25) * 0.8 ~ 2.57

    // Analytic contour lathe (full 360 & partial 180)
    auto ringProf = MakeTransform2D(MakeCircle2D(0.2f), {0.6f, 0.0f}, 0.0f, {1.0f, 1.0f});
    std::vector<ContourLoop> latheLoops;
    AABB2D lb = ringProf->EstimateBounds();
    lb.Expand(0.1f);
    MG_CHECK(ExtractSdf2DContours(*ringProf, lb, 32, 6.0f, latheLoops, err));
    MG_CHECK(BuildContourLatheMesh(latheLoops, 0.0f, 360.0f, 24, "ceramic", 1.0f, budget, raw, err));
    ProceduralModelData torus;
    MG_CHECK(FinalizeMesh(raw, 60.0f, budget, torus, err));
    MG_CHECK(AllFiniteAndUnitTangents(torus));
    MG_CHECK(ComputeSignedVolume(torus) > 0.2);
    if (!(ComputeSignedVolume(torus) > 0.2)) std::fprintf(stderr, "  torus vol = %f\n", ComputeSignedVolume(torus));

    // Partial sweep lathe with end caps
    MG_CHECK(BuildContourLatheMesh(latheLoops, 0.0f, 180.0f, 16, "ceramic", 1.0f, budget, raw, err));
    ProceduralModelData halfTorus;
    MG_CHECK(FinalizeMesh(raw, 45.0f, budget, halfTorus, err));
    MG_CHECK(AllFiniteAndUnitTangents(halfTorus));
    MG_CHECK(ComputeSignedVolume(halfTorus) > 0.1);
    if (!(ComputeSignedVolume(halfTorus) > 0.1)) std::fprintf(stderr, "  halfTorus vol = %f\n", ComputeSignedVolume(halfTorus));
}

void TestHeightfieldAndBoolean3D()
{
    auto fbm1 = MakeFbmHeight(0.4f, 4, 2.0f, 0.5f, 123);
    auto fbm2 = MakeFbmHeight(0.4f, 4, 2.0f, 0.5f, 123);
    MG_CHECK(fbm1->Eval({1.3f, -2.7f}) == fbm2->Eval({1.3f, -2.7f}));

    auto ramp = MakeRampHeight({1.0f, 0.0f}, -2.0f, 2.0f, 0.0f, 1.0f);
    auto terraced = MakeTerraceHeight(ramp, 4, 0.05f);
    MG_CHECK(terraced->Eval({-1.5f, 0.0f}) <= terraced->Eval({0.0f, 0.0f}));
    MG_CHECK(terraced->Eval({0.0f, 0.0f}) <= terraced->Eval({1.5f, 0.0f}));

    RawTriangleMesh raw;
    MeshEvalBudget budget;
    std::string err;
    MG_CHECK(BuildHeightfieldMesh(*terraced, {4.0f, 4.0f}, 24, 24, 0.0f, 1.0f, true, -0.5f, "ground", 1.0f, budget, raw, err));
    ProceduralModelData hf;
    MG_CHECK(FinalizeMesh(raw, 45.0f, budget, hf, err));
    MG_CHECK(AllFiniteAndUnitTangents(hf));
    MG_CHECK(ComputeSignedVolume(hf) > 8.0);

    // Heightfield3D carved by 3D sphere boolean
    auto hf3d = MakeHeightfield3D(MakeRadialHeight({0.0f, 0.0f}, 2.0f, 1.0f, 1.5f), {3.0f, 3.0f}, 0.0f, 1.0f, 0.8f, 0.6f);
    auto cutter = MakeTransform3D(MakeSphere3D(0.6f), {0.0f, 0.0f, 0.6f}, {0, 0, 0}, {1, 1, 1});
    auto carved = MakeBool3D(SdfBoolOp::Subtract, hf3d, cutter);
    MaterialSlotTable slots;
    DualContouringParams dp;
    dp.resX = dp.resY = dp.resZ = 24;
    MG_CHECK(ExtractSdfDualContouring(*carved, slots, dp, budget, raw, err));
    ProceduralModelData carvedMesh;
    MG_CHECK(FinalizeMesh(raw, 45.0f, budget, carvedMesh, err));
    MG_CHECK(AllFiniteAndUnitTangents(carvedMesh));
}

void TestDualContouringSharpnessAndCulling()
{
    MaterialSlotTable slots;
    const auto idStone = slots.Intern("stone");
    const auto idGold = slots.Intern("gold");
    auto cube = MakeMaterial3D(MakeBox3D({2.0f, 2.0f, 2.0f}, 0.0f), idStone);
    auto orb = MakeMaterial3D(MakeTransform3D(MakeSphere3D(0.6f), {0.8f, 0.8f, 0.8f}, {0, 0, 0}, {1, 1, 1}), idGold);
    auto combined = MakeBool3D(SdfBoolOp::SmoothUnion, cube, orb, 0.05f);

    MeshEvalBudget budget;
    DualContouringParams dp;
    dp.resX = dp.resY = dp.resZ = 28;
    dp.sharpness = 0.95f;
    dp.useBlockCulling = true;

    RawTriangleMesh rawCulled, rawFull;
    std::string err;
    MG_CHECK(ExtractSdfDualContouring(*cube, slots, dp, budget, rawCulled, err));
    ProceduralModelData boxCulled;
    MG_CHECK(FinalizeMesh(rawCulled, 35.0f, budget, boxCulled, err));
    MG_CHECK(AllFiniteAndUnitTangents(boxCulled));
    const double volBox = ComputeSignedVolume(boxCulled);
    MG_CHECK(volBox > 7.5 && volBox < 8.5);
    if (!(volBox > 7.5 && volBox < 8.5)) std::fprintf(stderr, "  volBox = %f, verts=%zu, tris=%zu\n", volBox, boxCulled.vertices.size(), boxCulled.indices.size() / 3);
    // Sharp corner accuracy: box bounds should tightly match [-1, +1] within 1e-2.
    MG_CHECK(std::fabs(boxCulled.bounds.vMax.x - 1.0f) < 0.02f);
    MG_CHECK(std::fabs(boxCulled.bounds.vMin.z + 1.0f) < 0.02f);

    // Block culling equivalence vs full grid scan.
    dp.useBlockCulling = false;
    MG_CHECK(ExtractSdfDualContouring(*cube, slots, dp, budget, rawFull, err));
    ProceduralModelData boxFull;
    MG_CHECK(FinalizeMesh(rawFull, 35.0f, budget, boxFull, err));
    MG_CHECK(boxCulled.vertices.size() == boxFull.vertices.size());
    MG_CHECK(boxCulled.indices.size() == boxFull.indices.size());

    // Multi-material splitting check.
    dp.useBlockCulling = true;
    RawTriangleMesh rawMulti;
    MG_CHECK(ExtractSdfDualContouring(*combined, slots, dp, budget, rawMulti, err));
    ProceduralModelData multi;
    MG_CHECK(FinalizeMesh(rawMulti, 45.0f, budget, multi, err));
    MG_CHECK(multi.subMeshes.size() == 2);
}

void TestMeshGraphValidationAndComplexArch()
{
    const json archDoc = {
        {"schema_version", 1},
        {"parameters", {{"width", 3.0}, {"height", 3.0}, {"thickness", 0.6}, {"arch_r", 0.8}}},
        {"nodes", {
            {"wall",       {{"op", "box_2d"}, {"size", {json{{"$param", "width"}}, json{{"$param", "height"}}}}, {"round", 0.04}}},
            {"arch_top",   {{"op", "circle_2d"}, {"radius", json{{"$param", "arch_r"}}}}},
            {"arch_top_t", {{"op", "transform_2d"}, {"source", "arch_top"}, {"translate", {0.0, -0.2}}}},
            {"arch_leg",   {{"op", "box_2d"}, {"size", {1.6, 1.4}}}},
            {"arch_leg_t", {{"op", "transform_2d"}, {"source", "arch_leg"}, {"translate", {0.0, -0.9}}}},
            {"arch_hole",  {{"op", "union_2d"}, {"a", "arch_top_t"}, {"b", "arch_leg_t"}}},
            {"gate_prof",  {{"op", "subtract_2d"}, {"a", "wall"}, {"b", "arch_hole"}}},
            {"gate_3d",    {{"op", "extrude_2d"}, {"profile", "gate_prof"}, {"height", json{{"$param", "thickness"}}}, {"bevel", 0.03}}},
            {"gate_up",    {{"op", "transform"}, {"source", "gate_3d"}, {"rotate_euler_deg", {90, 0, 0}}}},
            {"gate_mat",   {{"op", "material"}, {"source", "gate_up"}, {"slot", "stone"}}},
            {"cap_box",    {{"op", "box"}, {"size", {3.3, 0.85, 0.25}}, {"round", 0.03}}},
            {"cap_t",      {{"op", "transform"}, {"source", "cap_box"}, {"translate", {0, 0, 1.55}}}},
            {"cap_mat",    {{"op", "material"}, {"source", "cap_t"}, {"slot", "wood"}}},
            {"combined",   {{"op", "smooth_union"}, {"a", "gate_mat"}, {"b", "cap_mat"}, {"k", 0.02}}},
            {"rail_prof",  {{"op", "circle_2d"}, {"radius", 0.08}}},
            {"rail_3d",    {{"op", "sweep_2d"}, {"profile", "rail_prof"},
                            {"points", json::array({{-1.5, 0.4, 0.0}, {0.0, 0.8, 0.4}, {1.5, 0.4, 0.0}})},
                            {"subdivisions", 6}}},
            {"rail_mat",   {{"op", "material"}, {"source", "rail_3d"}, {"slot", "gold"}}},
            {"all_sdf",    {{"op", "union"}, {"a", "combined"}, {"b", "rail_mat"}}},
            {"raw_mesh",   {{"op", "sdf_to_mesh"}, {"source", "all_sdf"}, {"resolution", 32}, {"sharpness", 0.9}}},
            {"uv_mesh",    {{"op", "uv_map"}, {"source", "raw_mesh"}, {"mode", "triplanar_box"}, {"world_scale", 0.5}}},
            {"final",      {{"op", "mesh_transform"}, {"source", "uv_mesh"}, {"pivot", "bottom"}}},
        }},
        {"output", "final"},
    };

    MeshGraph graph;
    std::string err;
    MG_CHECK(MeshGraph::FromJson(archDoc, graph, err));
    if (!err.empty()) std::fprintf(stderr, "  arch FromJson err = %s\n", err.c_str());
    ProceduralModelData out;
    err.clear();
    MG_CHECK(graph.Evaluate(out, err, {{"width", 3.2}}));
    if (!err.empty()) std::fprintf(stderr, "  arch Evaluate err = %s\n", err.c_str());
    MG_CHECK(AllFiniteAndUnitTangents(out));
    MG_CHECK(out.subMeshes.size() >= 2);
    MG_CHECK(std::fabs(out.bounds.vMin.z) < 0.02f); // pivot bottom aligned to z=0

    // Schema self-inspection
    const json sumSchema = MeshGraph::DescribeSchema(AgentDetailLevel::Summary);
    const json fullSchema = MeshGraph::DescribeSchema(AgentDetailLevel::Full);
    MG_CHECK(sumSchema.contains("ops") && sumSchema["ops"]["sdf3d"].size() >= 30);
    MG_CHECK(fullSchema.contains("ops") && fullSchema["ops"].is_array());

    // Error rejections: cycle, type mismatch, unknown field, budget exceeded.
    MeshGraph bad;
    MG_CHECK(!MeshGraph::FromJson({{"nodes", {{"a", {{"op", "round"}, {"source", "a"}, {"radius", 0.1}}}}}, {"output", "a"}}, bad, err));
    MG_CHECK(!MeshGraph::FromJson({{"nodes", {{"c", {{"op", "circle_2d"}, {"radius", 1.0}}}, {"m", {{"op", "sdf_to_mesh"}, {"source", "c"}}}}}, {"output", "m"}}, bad, err));
    MG_CHECK(!MeshGraph::FromJson({{"nodes", {{"s", {{"op", "sphere"}, {"radius", 1.0}, {"typo_field", 1}}}, {"m", {{"op", "sdf_to_mesh"}, {"source", "s"}}}}}, {"output", "m"}}, bad, err));
    MG_CHECK(!MeshGraph::FromJson({{"nodes", {{"s", {{"op", "sphere"}, {"radius", 1.0}}}, {"m", {{"op", "sdf_to_mesh"}, {"source", "s"}, {"resolution", 512}}}}}, {"output", "m"}}, bad, err));
}

void CheckClosedMesh(const ProceduralModelData& model)
{
    using Point = std::array<long long, 3>;
    std::map<std::pair<Point, Point>, unsigned> edges;
    auto point = [&](size_t i)
    {
        const auto& p = model.vertices[model.indices[i]].position;
        return Point{std::llround(p[0] * 1e5), std::llround(p[1] * 1e5), std::llround(p[2] * 1e5)};
    };
    for (size_t i = 0; i < model.indices.size(); i += 3)
        for (size_t j = 0; j < 3; ++j)
            ++edges[{point(i + j), point(i + (j + 1) % 3)}];
    for (const auto& [edge, count] : edges)
    {
        if (count != 1 || !edges.count({edge.second, edge.first}))
            std::fprintf(stderr, "Unpaired edge (%lld,%lld,%lld) -> (%lld,%lld,%lld) multiplicity %u\n", edge.first[0],
                         edge.first[1], edge.first[2], edge.second[0], edge.second[1], edge.second[2], count);
        MG_CHECK(count == 1 && edges.count({edge.second, edge.first}) == 1);
    }
    MG_CHECK(ComputeSignedVolume(model) > 0);
    MG_CHECK(model.degenerateRemoved == 0);
    MG_CHECK(AllFiniteAndUnitTangents(model));
}

void TestProfileMeshes()
{
    const json section = {{-0.1, -0.1}, {0.1, -0.1}, {0.1, 0.1}, {-0.1, 0.1}};
    auto run = [&](json node, bool valid = true, bool closed = true)
    {
        MeshGraph graph;
        ProceduralModelData m;
        std::string err;
        const bool parsed = MeshGraph::FromJson({{"nodes", {{"body", node}}}, {"output", "body"}}, graph, err);
        const bool ok = parsed && graph.Validate(err) && graph.Evaluate(m, err);
        if (ok != valid)
            std::fprintf(stderr, "profile: %s %s\n", node.dump().c_str(), err.c_str());
        MG_CHECK(ok == valid);
        if (!valid)
            MG_CHECK(!err.empty());
        if (ok && closed)
            CheckClosedMesh(m);
        return m;
    };
    auto cube = run({{"op", "mesh_beveled_box"}, {"size", {2, 3, 4}}});
    MG_CHECK(cube.indices.size() == 36 && std::fabs(ComputeSignedVolume(cube) - 24) < 1e-5);
    auto rounded = run({{"op", "mesh_beveled_box"}, {"size", {2, 3, 4}}, {"bevel", 0.1}});
    MG_CHECK(ComputeSignedVolume(rounded) < 24 && ComputeSignedVolume(rounded) > 23);
    run({{"op", "mesh_beveled_cylinder"}, {"radius", 0.5}, {"height", 2}, {"bevel", 0.1}});
    run({{"op", "mesh_profile_extrude"}, {"section", {{0, 0}, {1, 0}, {1, 1}, {0.5, 0.4}, {0, 1}}}, {"height", 2}});
    run({{"op", "mesh_loft"}, {"sections", {section, section}}, {"heights", {-1, 1}}});
    run({{"op", "mesh_sweep"}, {"section", section}, {"path", {{0, 0, 0}, {0, 0, 1}, {1, 1, 2}}}});
    run({{"op", "mesh_sweep"},
         {"section", section},
         {"closed", true},
         {"path", {{0, 0, 0}, {2, 0, 0}, {2, 2, 1}, {0, 2, 0}}}});
    const auto sheet = run({{"op", "mesh_corrugate"}, {"size", {3, 0.04, 2}}, {"periods", 4}}, true, false);
    MG_CHECK(sheet.indices.size() == 102 && AllFiniteAndUnitTangents(sheet));
    run({{"op", "mesh_beveled_box"}, {"size", {1, 1, 1}}, {"bevel", 0.5}}, false);
    run({{"op", "mesh_profile_extrude"}, {"height", 2}, {"section", {{0, 0}, {1, 1}, {1, 0}, {0, 1}}}}, false);
    run({{"op", "mesh_loft"}, {"sections", {section, section}}, {"heights", {1, 1}}}, false);
    run({{"op", "mesh_sweep"}, {"section", section}, {"path", {{0, 0, 0}, {0, 0, 1}, {0, 0, 0}}}}, false);
}

void TestPrefabAssembly()
{
    Scene scene;
    auto& lib = scene.ProceduralAssets();
    std::string error;
    auto box = json::parse(R"({
        "parameters":{"width":2},
        "nodes":{"panel":{"op":"mesh_beveled_box","size":[{"$param":"width"},0.1,2],"bevel":0.02}},
        "output":"panel"
    })");
    MG_CHECK(lib.DefineMesh("panel", box, {}, error));
    auto source = json::parse(R"({
      "schema_version":1,
      "parameters":{"width":{"type":"float","min":1,"max":4,"default":2},
                    "paint":{"type":"color_srgb","default":"#888888"}},
      "parts":[
        {"id":"door","mesh":"panel","params":{"width":{"$param":"width"}},
         "attach":"frame.pivot","mobility":"joint","joint":{"type":"hinge","axis":[0,0,1],"limits_deg":[-100,0]},
         "mesh_offset":[{"mul":[0.5,{"$param":"width"}]},0,0],"tint":{"$param":"paint"},
         "collider":{"mode":"box","box_half_extents":[{"mul":[0.5,{"$param":"width"}]},0.05,1]}},
        {"id":"frame","mesh":"panel","anchors":{"pivot":{"position":[-1,0,0]}}}],
      "lods":[{"level":0,"screen_size":1},{"level":1,"screen_size":0.2,"segments_scale":0}]
    })");
    MG_CHECK(lib.DefinePrefab("cargo", source, error));
    auto decorated = source;
    decorated["parts"].push_back(json::parse(R"({
        "id":"stud","mesh":"panel","repeat":2,"last_lod":0,
        "tint":{"select":[{"eq":[{"$index":true},0]},"#FF0000","#0000FF"]}
    })"));
    MG_CHECK(lib.DefinePrefab("decorated", decorated, error));
    PrefabInstance detail;
    detail.asset = "decorated";
    PrefabAssembly assembly;
    MG_CHECK(detail.Compile(lib, assembly, error));
    int hidden = 0;
    bool red = false, blue = false;
    for (const auto& group : assembly.groups)
    {
        if (!group.geometry->levels.back().mesh.indices.empty())
            continue;
        ++hidden;
        red |= group.tint.x == 1 && group.tint.z == 0;
        blue |= group.tint.z == 1 && group.tint.x == 0;
    }
    MG_CHECK(hidden == 2 && red && blue);
    auto& root = scene.CreateNode("Cargo");
    auto& component = root.AddComponent<PrefabInstance>();
    component.asset = "cargo";
    if (!component.Rebuild(error))
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        MG_CHECK(false);
        return;
    }
    auto* door = scene.FindByPath("/Cargo/door");
    auto* proxy = scene.FindByPath("/Cargo/proxy_door");
    if (!door || !proxy)
    {
        MG_CHECK(false);
        return;
    }
    const auto geometry = door->GetComponent<ModelComponent>()->prefabGeometry_;
    MG_CHECK(geometry && geometry->levels.size() == 2 && geometry->levels[1].mesh.indices.size() == 36);
    auto revision = proxy->GetComponent<ColliderComponent>()->colliderRevision_;
    component.params["paint"] = "#774433";
    MG_CHECK(component.Rebuild(error));
    MG_CHECK(scene.FindByPath("/Cargo/door") == door &&
             door->GetComponent<ModelComponent>()->prefabGeometry_ == geometry);
    MG_CHECK(scene.FindByPath("/Cargo/proxy_door") == proxy &&
             proxy->GetComponent<ColliderComponent>()->colliderRevision_ == revision);
    component.angles["door"] = -90;
    MG_CHECK(component.Rebuild(error));
    MG_CHECK((proxy->WorldPosition() - Vector3f(-1, -1, 0)).Length() < 0.0001f);
    MG_CHECK(door->GetComponent<ModelComponent>()->prefabGeometry_ == geometry);
    component.params["width"] = 3;
    MG_CHECK(component.Rebuild(error));
    MG_CHECK(door->GetComponent<ModelComponent>()->prefabGeometry_ != geometry);
    MG_CHECK(proxy->GetComponent<ColliderComponent>()->colliderRevision_ != revision);
    MG_CHECK((proxy->WorldPosition() - Vector3f(-1, -1.5f, 0)).Length() < 0.0001f);
    MG_CHECK(scene.DuplicateNode(root.Id(), nullptr, error) != nullptr);
    const json save = scene.Serialize();
    MG_CHECK(save["root"]["children"][0]["children"].empty());
    MG_CHECK(scene.Deserialize(save, error));
    MG_CHECK(scene.FindByPath("/Cargo_Copy/door") && scene.FindByPath("/Cargo/door"));
    auto bad = save;
    bad["procedural_assets"]["prefabs"]["cargo"]["parts"][1]["attach"] = "door.pivot";
    MG_CHECK(!scene.Deserialize(bad, error));
    MG_CHECK(scene.FindByPath("/Cargo/door") != nullptr);
}

void TestPrefabDependencies()
{
    using Kind = AssetDependencyKind;
    Scene scene;
    auto& lib = scene.ProceduralAssets();
    std::string err;
    const auto graph = json::parse(R"({"nodes":{"box":{"op":"mesh_beveled_box","size":[1,0.1,1]}},"output":"box"})");
    MG_CHECK(lib.DefineMaterial("blue", json::object(), err));
    MG_CHECK(lib.DefineMaterial("gold", json::object(), err));
    MG_CHECK(lib.DefineMesh("tile", graph, {{"default", "blue"}}, err));
    MG_CHECK(lib.DefineMesh("other", graph, {}, err));
    auto defs = json::parse(R"({
      "aisle":{"schema_version":1,"parts":[
          {"id":"unit","prefab":"row","repeat":2,"position":[{"mul":[{"$index":true},4]},0,0]}]},
      "row":{"schema_version":1,"parts":[
          {"id":"leaf","prefab":"unit","position":[0,2,0]},
          {"id":"knob","mesh":"other","attach":"leaf/door.tip"}]},
      "unit":{"schema_version":1,"parts":[
          {"id":"door","mesh":"tile","mobility":"joint","position":[0,0,1],
           "joint":{"type":"hinge","axis":[0,0,1],"limits_deg":[-90,90]},
           "anchors":{"tip":{"position":[1,0,{"random":"offset"}]}}}]}
    })");
    MG_CHECK(lib.DefinePrefabs(defs, err));
    const auto version = lib.Revision();
    MG_CHECK(lib.DefinePrefabs(defs, err) && lib.Revision() == version);
    const std::set<std::string> all{"aisle", "row", "unit"};
    MG_CHECK(lib.AffectedPrefabs({Kind::Material, "blue"}) == all);
    MG_CHECK(lib.AffectedPrefabs({Kind::Mesh, "tile"}) == all);
    MG_CHECK(lib.AffectedPrefabs({Kind::Prefab, "unit"}) == all);
    MG_CHECK(!lib.RemoveMesh("tile") && !lib.RemoveMaterial("blue"));
    auto& root = scene.CreateNode("Aisle").AddComponent<PrefabInstance>();
    root.asset = "aisle";
    root.seed = 42;
    if (!root.Rebuild(err))
    {
        std::fprintf(stderr, "%s\n", err.c_str());
        MG_CHECK(false);
        return;
    }
    const auto first = root.LastBuild()->anchors;
    const std::string a = "unit#0/leaf/door.tip", b = "unit#1/leaf/door.tip";
    MG_CHECK(first.contains(a) && first.contains(b));
    MG_CHECK(first.at(a)["position"][2] != first.at(b)["position"][2]);
    root.angles["unit#1/leaf/door"] = 90;
    MG_CHECK(root.Rebuild(err));
    const auto& rotated = root.LastBuild()->anchors;
    MG_CHECK(first.at(a) == rotated.at(a));
    MG_CHECK(std::abs(rotated.at(b)["position"][0].get<float>() - 4.f) < .0001f);
    MG_CHECK(std::abs(rotated.at(b)["position"][1].get<float>() - 3.f) < .0001f);
    MG_CHECK(root.LastBuild()->scopesReused == 5 && root.LastBuild()->groupsReused == 2);
    MG_CHECK(root.LastBuild()->meshEvaluations == 0);
    const auto save = scene.Serialize();
    const auto expected = rotated;
    MG_CHECK(scene.Deserialize(save, err));
    auto* reloaded = scene.FindByPath("/Aisle");
    MG_CHECK(reloaded && reloaded->GetComponent<PrefabInstance>()->LastBuild()->anchors == expected);
    MG_CHECK(lib.AffectedPrefabs({Kind::Material, "blue"}) == all);
    MG_CHECK(lib.DefineMesh("tile", graph, {{"default", "gold"}}, err));
    MG_CHECK(lib.AffectedPrefabs({Kind::Material, "blue"}).empty());
    MG_CHECK(lib.AffectedPrefabs({Kind::Material, "gold"}) == all);
    auto replace = defs["unit"];
    replace["parts"][0]["mesh"] = "other";
    MG_CHECK(lib.DefinePrefab("unit", replace, err));
    MG_CHECK(lib.AffectedPrefabs({Kind::Material, "gold"}).empty());
    MG_CHECK(lib.AffectedPrefabs({Kind::Mesh, "tile"}).empty());
    MG_CHECK(lib.AffectedPrefabs({Kind::Mesh, "other"}) == all);

    auto cycle = json::parse(R"({"schema_version":1,"parts":[{"id":"loop","prefab":"aisle","when":false}]})");
    auto before = lib.Serialize();
    MG_CHECK(!lib.DefinePrefab("unit", cycle, err) && err.find("cycle") != std::string::npos);
    MG_CHECK(lib.Serialize() == before);
    cycle["parts"][0]["prefab"] = "missing";
    MG_CHECK(!lib.DefinePrefab("unit", cycle, err));
    cycle["parts"][0]["mesh"] = "tile";
    MG_CHECK(!lib.DefinePrefab("unit", cycle, err));
    MG_CHECK(lib.Serialize() == before);
    auto deep = json::object();
    for (int i = 1; i < 8; ++i)
    {
        std::string child = i == 7 ? "unit" : "d" + std::to_string(i + 1);
        deep["d" + std::to_string(i)] = {{"schema_version", 1},
                                         {"parts", json::array({{{"id", "next"}, {"prefab", child}}})}};
    }
    MG_CHECK(lib.DefinePrefabs(deep, err));
    MG_CHECK(!lib.DefinePrefab("d0", {{"schema_version", 1}, {"parts", json::array({{{"id", "x"}, {"prefab", "d1"}}})}},
                               err));
    MG_CHECK(err.find("exceeds 8") != std::string::npos);
    auto large = defs["aisle"];
    large["parts"][0]["repeat"] = 4096;
    MG_CHECK(lib.DefinePrefab("large", large, err));
    PrefabInstance probe;
    probe.asset = "large";
    PrefabAssembly out;
    MG_CHECK(!probe.Compile(lib, out, err) && err.find("part budget") != std::string::npos);
}

void TestMeshMask()
{
    const auto graph = json::parse(R"({"nodes":{
      "a":{"op":"mesh_beveled_box","size":[1,1,2]},
      "b":{"op":"mesh_vertex_mask","source":"a"},
      "c":{"op":"mesh_taper","source":"b","end_scale":0.5},
      "d":{"op":"uv_map","source":"c","mode":"triplanar_box"}
    },"output":"d"})");
    std::string error;
    MeshGraph g;
    ProceduralModelData model;
    MG_CHECK(MeshGraph::FromJson(graph, g, error) && g.Evaluate(model, error));
    MG_CHECK(!model.masks.empty() && model.masks.size() == model.vertices.size());
    for (size_t i = 0; i < model.masks.size(); ++i)
    {
        const auto& p = model.vertices[i].position;
        MG_CHECK(model.masks[i][AxisMask] == (p[2] > 0 ? 1.f : 0.f));
        MG_CHECK(std::fabs(std::fabs(p[0]) - (p[2] > 0 ? .25f : .5f)) < 1e-5f);
    }
}

void TestSurfaceProcessing()
{
    auto doc = json::parse(R"({"nodes":{
      "a":{"op":"mesh_beveled_box","size":[2,2,2]},
      "b":{"op":"mesh_bevel","source":"a","width":0.1,"segments":3,"bevel_slot":"trim"},
      "c":{"op":"mesh_curvature_mask","source":"b"},
      "d":{"op":"mesh_occlusion_mask","source":"c","radius":1},
      "e":{"op":"uv_map","source":"d","mode":"triplanar_box"}
    },"output":"e"})");
    auto& nodes = doc["nodes"];
    auto run = [&](bool valid = true)
    {
        MeshGraph g;
        ProceduralModelData m;
        std::string err;
        bool ok = MeshGraph::FromJson(doc, g, err) && g.Validate(err) && g.Evaluate(m, err);
        if (ok != valid)
            std::fprintf(stderr, "surface: %s %s\n", doc.dump().c_str(), err.c_str());
        MG_CHECK(ok == valid);
        if (ok)
            CheckClosedMesh(m);
        else
            MG_CHECK(!err.empty());
        return m;
    };
    auto cube = run();
    MG_CHECK(cube.processing.beveledEdges == 12 && cube.subMeshes.size() == 2);
    MG_CHECK(cube.masks.size() == cube.vertices.size());
    MG_CHECK(cube.indices.size() / 3 == 12 + 12 * 2 * 3 + 8 * 3 * 3);
    for (const auto& mask : cube.masks)
        MG_CHECK(mask[ConcaveMask] < 1e-4f);
    MG_CHECK(ComputeSignedVolume(cube) < 8 && ComputeSignedVolume(cube) > 7.8);
    nodes["b"]["width"] = 1.5;
    run(false);
    nodes["b"]["clamp_width"] = true;
    MG_CHECK(run().processing.bevelWidth == .75f);
    nodes["b"]["width"] = .05;
    nodes["b"]["clamp_width"] = false;
    nodes["b"]["selection"] = "concave";
    auto sharp = run();
    MG_CHECK(sharp.processing.beveledEdges == 0);
    for (auto& m : sharp.masks)
        MG_CHECK(m[ConvexMask] == 1 && m[ConcaveMask] == 0 && m[OcclusionMask] == 0);
    nodes["a"] = {
        {"op", "mesh_profile_extrude"}, {"height", 1}, {"section", {{0, 0}, {2, 0}, {2, 1}, {1, 1}, {1, 2}, {0, 2}}}};
    auto inside = run();
    MG_CHECK(inside.processing.beveledEdges == 1);
    MG_CHECK(std::any_of(inside.masks.begin(), inside.masks.end(), [](auto m) { return m[ConcaveMask] > .1f; }));
    nodes["b"]["selection"] = "both";
    MG_CHECK(run().processing.beveledEdges == 18);
    nodes["a"] = {{"op", "mesh_beveled_cylinder"}, {"height", 2}, {"radius", 1}, {"segments", 64}};
    MG_CHECK(run().processing.beveledEdges == 128);
    nodes["f"] = {{"op", "mesh_simplify"}, {"source", "e"}, {"ratio", .5}, {"target_error", .1}};
    doc["output"] = "f";
    auto reduced = run();
    MG_CHECK(reduced.processing.simplifyInput > reduced.processing.simplifyOutput);
    MG_CHECK(reduced.processing.simplifyOutput == reduced.indices.size() / 3 &&
             reduced.processing.simplifyError <= .1f);
    MG_CHECK(reduced.subMeshes.size() == 2 && reduced.masks.size() == reduced.vertices.size());
    nodes["f"]["ratio"] = 0;
    run(false);

    RawTriangleMesh plates;
    plates.positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {-2, -2, .1f}, {0, 3, .1f}, {3, -2, .1f}};
    plates.triangles = {{{0, 1, 2}, 0}, {{3, 4, 5}, 0}};
    std::string error;
    MG_CHECK(CurvatureMask(plates, 90, error) && plates.masks[0][ConvexMask] == 0);
    MG_CHECK(OcclusionMaskBake(plates, .05f, 64, error) && plates.masks[0][OcclusionMask] == 0);
    MG_CHECK(OcclusionMaskBake(plates, 1, 64, error) && plates.masks[0][OcclusionMask] > .8f);
    auto before = plates.masks;
    MG_CHECK(OcclusionMaskBake(plates, 1, 64, error) && plates.masks == before);
    BevelOptions bevel;
    bevel.width = .1f;
    bevel.clampWidth = true;
    MG_CHECK(!BevelEdges(plates, bevel, {}, error) && error.find("edge") != std::string::npos);
    plates.triangles.push_back(plates.triangles.front());
    MG_CHECK(!BevelEdges(plates, bevel, {}, error) && error.find("non-manifold") != std::string::npos);
}

void TestMeshOptimization()
{
    RawTriangleMesh quad;
    quad.positions = {{0, 0, 0}, {2, 0, 0}, {2, 1, 0}, {0, 4, 0}};
    quad.uvs = {{0, 0}, {2, 0}, {2, 1}, {0, 4}};
    quad.triangles = {{{0, 1, 3}, 0}, {{1, 2, 3}, 0}};
    RetriangulateOptions settings;
    settings.minAngleDeg = 30;
    std::string err;
    auto check = quad;
    MG_CHECK(RetriangulateMesh(check, settings, err));
    MG_CHECK(check.processing.edgeFlips == 1 && check.processing.minAngleAfter > check.processing.minAngleBefore);
    MG_CHECK(check.processing.movedVertices == 0);
    MeshQuality q;
    MG_CHECK(DiagnoseMesh(check, {}, q, err) && q.passed && q.area == 5 && q.Count(MeshIssue::Boundary) == 4);
    check = quad;
    check.triangles.back().matId = check.materials.Intern("separate");
    MG_CHECK(RetriangulateMesh(check, settings, err) && check.processing.edgeFlips == 0);
    check = quad;
    check.uvs[2].y = 2;
    MG_CHECK(RetriangulateMesh(check, settings, err) && check.processing.edgeFlips == 0);
    check = quad;
    check.masks.resize(4);
    check.masks[0][AxisMask] = 1;
    MG_CHECK(RetriangulateMesh(check, settings, err) && check.processing.edgeFlips == 0);
    check = quad;
    check.positions[2].z = .25f;
    MG_CHECK(RetriangulateMesh(check, settings, err) && check.processing.edgeFlips == 0);

    RawTriangleMesh fan;
    fan.positions = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {.02f, .4f, 0}};
    fan.triangles = {{{0, 1, 4}, 0}, {{1, 2, 4}, 0}, {{2, 3, 4}, 0}, {{3, 0, 4}, 0}};
    settings.maxDisplacement = .12f;
    settings.iterations = 12;
    check = fan;
    MG_CHECK(RetriangulateMesh(check, settings, err));
    MG_CHECK(check.processing.movedVertices == 1 && check.processing.maxDisplacement <= .12f);
    MG_CHECK(check.processing.minAngleAfter > check.processing.minAngleBefore);
    for (size_t i = 0; i < 4; ++i)
        MG_CHECK((check.positions[i] - fan.positions[i]).LengthSQ() == 0);
    MG_CHECK((check.positions[4] - fan.positions[4]).Length() <= .12f);
    auto again = fan;
    MG_CHECK(RetriangulateMesh(again, settings, err) && (again.positions[4] - check.positions[4]).LengthSQ() == 0);
    check = fan;
    check.triangles[0].matId = check.materials.Intern("fixed");
    MG_CHECK(RetriangulateMesh(check, settings, err) && check.processing.movedVertices == 0);
    check = fan;
    check.positions.push_back(check.positions[4]);
    check.triangles[0].idx[2] = 5;
    check.uvs.resize(6, Vector2f::ZERO);
    check.uvs[5].x = 1;
    MG_CHECK(RetriangulateMesh(check, settings, err) && check.processing.movedVertices == 0);

    // A split at the other end of a spoke also anchors the center.
    check = fan;
    check.positions.push_back(check.positions[0]);
    check.triangles[0].idx[0] = 5;
    check.masks.resize(6);
    check.masks[5][AxisMask] = 1;
    MG_CHECK(RetriangulateMesh(check, settings, err) && check.processing.movedVertices == 0);
    check = fan;
    check.positions[4].z = .05f;
    settings.creaseDeg = 10;
    MG_CHECK(RetriangulateMesh(check, settings, err) && check.processing.movedVertices == 0);
    settings.creaseDeg = 180;
    MG_CHECK(RetriangulateMesh(check, settings, err) && check.processing.movedVertices == 1);
    MG_CHECK(check.processing.maxDisplacement <= settings.maxDisplacement);

    // Only the internal vertex can collapse. Both diagonals of the square
    // violate the configured length limit. The old thin fan may survive.
    check = fan;
    MG_CHECK(SimplifyMesh(check, {.5f, 1, 5, 1.25f}, err));
    MG_CHECK(check.triangles.size() == 4 && check.processing.simplifyTarget == 2);
    MG_CHECK(check.processing.qualityRetries > 0 || check.processing.retainedSlots > 0);
    check = fan;
    MG_CHECK(SimplifyMesh(check, {.5f, 1, 5, 0}, err) && check.triangles.size() == 2);
    MG_CHECK(DiagnoseMesh(check, {}, q, err) && q.minAngleDeg > 44.99f);
    check = fan;
    MG_CHECK(SimplifyMesh(check, {.5f, 1, 50, 0}, err) && check.triangles.size() == 4);
    // A protected fan must not prevent reduction in another material.
    check = fan;
    auto slot = check.materials.Intern("small");
    for (auto v : fan.positions)
        check.positions.push_back(v * .5f + Vector3f(2, 0, 0));
    for (auto face : fan.triangles)
    {
        for (auto& i : face.idx)
            i += 5;
        face.matId = slot;
        check.triangles.push_back(face);
    }
    auto sameSlot = check;
    for (auto& tri : sameSlot.triangles)
        tri.matId = 0;
    MG_CHECK(SimplifyMesh(sameSlot, {.5f, 1, 5, 1.25f}, err));
    MG_CHECK(sameSlot.triangles.size() == 6 && sameSlot.processing.retainedSlots == 0);
    MG_CHECK(SimplifyMesh(check, {.5f, 1, 5, 1.25f}, err));
    MG_CHECK(check.triangles.size() == 6 && check.processing.simplifyTarget == 4);
    MG_CHECK(std::count_if(check.triangles.begin(), check.triangles.end(),
                           [&](auto& tri) { return tri.matId == slot; }) == 2);
    auto doc = json::parse(R"({"nodes":{
       "body":{"op":"mesh_beveled_box","size":[1,1,1]},
       "opt":{"op":"mesh_retriangulate","source":"body","max_displacement":-1},
       "coarse":{"op":"mesh_simplify","source":"opt","ratio":0.3}
    },"output":"coarse"})");
    MeshGraph graph;
    MG_CHECK(!MeshGraph::FromJson(doc, graph, err));
    doc["nodes"]["opt"]["max_displacement"] = .01;
    doc["nodes"]["coarse"]["min_angle_deg"] = 61;
    MG_CHECK(!MeshGraph::FromJson(doc, graph, err));
    doc["nodes"]["coarse"]["min_angle_deg"] = 5;
    doc["nodes"]["coarse"]["max_edge"] = -1;
    MG_CHECK(!MeshGraph::FromJson(doc, graph, err));
}

void TestMeshQuality()
{
    using I = MeshIssue;
    MeshQuality q;
    QualityOptions options;
    options.intersections = true;
    options.maxEdge = 1.1f;
    std::string err;
    RawTriangleMesh sheet;
    sheet.positions = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
    sheet.triangles = {{{0, 1, 2}, 0}, {{2, 3, 0}, 0}};
    MG_CHECK(DiagnoseMesh(sheet, options, q, err) && q.passed && !q.closed && q.topologyValid);
    MG_CHECK(q.Count(I::Boundary) == 4 && q.Count(I::LongEdge) == 1 && q.Count(I::Intersection) == 0);
    MG_CHECK(q.area == 1 && q.edges == 5 && q.minAngleDeg > 44.99);
    options.requireClosed = true;
    MG_CHECK(DiagnoseMesh(sheet, options, q, err) && !q.passed);
    options.requireClosed = false;
    options.pairBudget = 0;
    MG_CHECK(DiagnoseMesh(sheet, options, q, err) && !q.complete && !q.passed);
    options.pairBudget = 1000;
    auto damaged = sheet;
    damaged.triangles[1].idx = {0, 3, 2};
    MG_CHECK(DiagnoseMesh(damaged, options, q, err) && !q.topologyValid && q.Count(I::Winding) == 1);
    damaged.triangles.push_back(sheet.triangles.front());
    damaged.triangles.push_back({{1, 2, 2}, 0});
    damaged.triangles.push_back({{3, 4, 5}, 0});
    MG_CHECK(DiagnoseMesh(damaged, options, q, err) && !q.passed && q.Count(I::NonManifoldEdge) == 1);
    MG_CHECK(q.Count(I::InvalidIndex) == 1 && q.Count(I::Degenerate) == 1 && q.Count(I::Duplicate) == 1);
    damaged = sheet;
    damaged.positions.insert(damaged.positions.end(), {{-1, 0, 0}, {0, -1, 0}});
    damaged.triangles.push_back({{0, 4, 5}, 0});
    MG_CHECK(DiagnoseMesh(damaged, options, q, err) && q.Count(I::DisconnectedFan) == 1);
    damaged = sheet;
    damaged.triangles.resize(1);
    damaged.positions.insert(damaged.positions.end(), {{.6f, .1f, -1}, {.6f, .1f, 1}, {.8f, .3f, 0}});
    damaged.triangles.push_back({{4, 5, 6}, 0});
    MG_CHECK(DiagnoseMesh(damaged, options, q, err) && q.Count(I::Intersection) == 1 && !q.passed);
    MG_CHECK(q.Count(I::Unused) == 1 && q.topologyValid);
    damaged.positions[4] = {.5f, .1f, 0};
    damaged.positions[5] = {.9f, .1f, 0};
    MG_CHECK(DiagnoseMesh(damaged, options, q, err) && q.Count(I::Intersection) == 1);
    damaged.positions[6].y = .10001f;
    damaged.uvs.resize(damaged.positions.size(), Vector2f::ZERO);
    MG_CHECK(DiagnoseMesh(damaged, options, q, err) && q.Count(I::Thin) == 1 && q.Count(I::CollapsedUV) == 2);
    options.intersections = false;
    MG_CHECK(DiagnoseMesh(damaged, options, q, err) && q.pairs == 0);
}

void TestRefineMesh()
{
    // Splitting a rectangular strip across its width should not create
    // a row of slivers along the old diagonal or move a mask discontinuity.
    RawTriangleMesh strip, split;
    strip.positions = {{0, 0, 0}, {8, 0, 0}, {8, 1, 0}, {0, 1, 0}};
    strip.triangles = {{{0, 1, 2}, 0}, {{0, 2, 3}, 0}};
    RefineOptions settings;
    settings.maxEdge = 1.5f;
    settings.iterations = 3;
    MeshQuality stripQuality;
    std::string stripError;
    MG_CHECK(RefineMesh(strip, settings, {}, split, stripError) && split.triangles.size() == 16);
    MG_CHECK(DiagnoseMesh(split, {}, stripQuality, stripError) && stripQuality.minAngleDeg > 44.9f &&
             stripQuality.area == 8);
    strip.masks.resize(4);
    strip.masks[2][AxisMask] = 1;
    strip.processing.channels = 1u << AxisMask;
    settings.iterations = 1;
    MG_CHECK(RefineMesh(strip, settings, {}, split, stripError) && split.triangles.size() == 6);

    using S = RefineOptions::Selection;
    RawTriangleMesh sheet, out;
    sheet.positions = {{0, 0, 0}, {2, 0, 0}, {1, 1, 0}, {0, 0, 0}, {1, 1, 0}, {0, 2, 0}};
    sheet.uvs = {{0, 0}, {2, 0}, {1, 1}, {10, 0}, {11, 1}, {10, 2}};
    sheet.masks.resize(6);
    sheet.masks[1][AxisMask] = 1;
    sheet.processing.channels = 1u << AxisMask;
    sheet.triangles = {{{0, 1, 2}, 0}, {{3, 4, 5}, sheet.materials.Intern("back")}};
    RefineOptions p;
    p.selection = S::Bounds;
    p.lower = {1.6f, 0, 0};
    p.upper = {1.7f, .1f, 0};
    std::string err;
    MeshQuality q;
    MG_CHECK(RefineMesh(sheet, p, {}, out, err));
    MG_CHECK(out.positions.size() == 10 && out.triangles.size() == 6);
    MG_CHECK(DiagnoseMesh(out, {}, q, err) && q.topologyValid && q.area == 2);
    MG_CHECK(q.uvSeams == 2 && q.materialEdges == 2 && q.Count(MeshIssue::Boundary) == 6);
    MG_CHECK(out.masks.size() == out.positions.size() && out.uvs.size() == out.positions.size());
    if (out.positions.size() == 10)
    {
        MG_CHECK(out.masks[6][AxisMask] == .5f && out.uvs[8].x == .5f && out.uvs[9].x == 10.5f);
        MG_CHECK((out.positions[8] - out.positions[9]).LengthSQ() == 0);
    }
    p.selection = S::Mask;
    MG_CHECK(RefineMesh(sheet, p, {}, out, err) && out.triangles.size() == 4);
    MG_CHECK(DiagnoseMesh(out, {}, q, err) && q.topologyValid && q.area == 2 && q.materialEdges == 1);
    p.channel = OcclusionMask;
    MG_CHECK(!RefineMesh(sheet, p, {}, out, err));
    p.selection = S::Boundary;
    p.maxEdge = 1.5f;
    MG_CHECK(RefineMesh(sheet, p, {}, out, err) && out.triangles.size() == 4);
    p.selection = S::Crease;
    MG_CHECK(RefineMesh(sheet, p, {}, out, err) && out.triangles.size() == 2);
    p.selection = S::All;
    p.maxEdge = 0;
    p.iterations = 2;
    MeshEvalBudget budget;
    budget.maxTriangles = 12;
    MG_CHECK(!RefineMesh(sheet, p, budget, out, err) && out.triangles.size() == 2);
    budget = {};
    budget.maxVertices = 6;
    MG_CHECK(!RefineMesh(sheet, p, budget, out, err) && err.find("budget") != std::string::npos);

    auto doc = json::parse(R"({"nodes":{
      "box":{"op":"mesh_beveled_box","size":[2,2,2]},
      "selected":{"op":"mesh_curvature_mask","source":"box"},
      "refine":{"op":"mesh_refine","source":"selected","selection":"crease","angle_deg":45,"iterations":3},
      "rebake":{"op":"mesh_curvature_mask","source":"refine"}
    },"output":"rebake"})");
    MeshNodeValue v;
    std::vector<MeshNodeSample> samples;
    for (auto node : {"refine", "rebake"})
    {
        bool ok = MeshGraph::EvaluateNode(doc, node, v, err);
        MG_CHECK(ok);
        if (!ok)
            continue;
        QualityOptions opt;
        opt.intersections = true;
        MG_CHECK(DiagnoseMesh(v.mesh, opt, q, err) && q.passed && q.closed && std::abs(q.signedVolume - 8) < 1e-6);
        MG_CHECK(v.mesh.processing.refineInput == 12 && v.mesh.processing.refineOutput < 12 * 64);
        MG_CHECK(v.Sample({{0, 0, 0}}, samples, err) && samples[0].hit);
        if (!samples.empty())
            MG_CHECK(samples[0].masks[ConvexMask] == (v.id == "refine" ? 1.f : 0.f));
    }
    MeshGraph graph;
    ProceduralModelData model;
    MG_CHECK(MeshGraph::FromJson(doc, graph, err) && graph.Evaluate(model, err));
    CheckClosedMesh(model);
    doc["nodes"]["refine"]["iterations"] = 7;
    MG_CHECK(!MeshGraph::FromJson(doc, graph, err));
    doc["nodes"]["refine"]["iterations"] = 1;
    doc["nodes"]["refine"]["selection"] = "bounds";
    MG_CHECK(!MeshGraph::FromJson(doc, graph, err));
}

void TestMeshGraphDiscovery()
{
    const json schema = MeshGraph::DescribeSchema(AgentDetailLevel::Full);
    const json summary = MeshGraph::DescribeSchema(AgentDetailLevel::Summary);
    std::size_t count = 0;
    for (const auto& group : summary.at("ops")) count += group.size();
    MG_CHECK(schema.at("ops").size() == count);
    for (const auto& desc : schema.at("ops"))
    {
        const std::string op = desc.at("op").get<std::string>();
        const auto& fields = desc.at("fields");
        const auto& node = desc.at("example");
        MG_CHECK(desc.at("params").is_string() && fields.is_object() && !fields.empty());
        MG_CHECK(node.at("op") == op);
        json doc = {{"nodes", schema.at("example_nodes")}, {"output", "example"}};
        doc["nodes"]["example"] = node;
        for (auto it = fields.begin(); it != fields.end(); ++it)
        {
            const auto& f = it.value();
            MG_CHECK(f.contains("type") && f.at("required").is_boolean());
            if (f.at("required") == true) MG_CHECK(node.contains(it.key()));
            if (f.at("type") == "node") MG_CHECK(f.contains("ref_type"));
        }
        for (auto it = node.begin(); it != node.end(); ++it)
            MG_CHECK(it.key() == "op" || fields.contains(it.key()));
        if (op == "capsule" || op == "capsule_2d")
            MG_CHECK(fields.at("a").at("type") == "array" && !fields.at("b").contains("ref_type"));
        if (op == "heightfield_to_mesh")
        {
            MG_CHECK(fields.at("height").at("ref_type") == "height2d");
            MG_CHECK(fields.at("resolution_xy").at("maximum") == MeshEvalBudget{}.maxHeightfieldAxis);
            MG_CHECK(fields.at("resolution_xy").at("default") == 64);
        }
        if (op == "union")
            MG_CHECK(desc.at("one_of_required").size() == 2 && fields.at("inputs").at("ref_type") == "sdf3d");
        if (op == "mesh_array")
            MG_CHECK(fields.at("mode").at("enum").size() == 3 && fields.at("rows").at("default") == 3);
        MeshNodeValue value;
        std::string error;
        const bool ok = MeshGraph::EvaluateNode(doc, "", value, error);
        if (!ok) std::fprintf(stderr, "  schema example %s: %s\n", op.c_str(), error.c_str());
        MG_CHECK(ok && value.type == desc.at("output_type"));
    }
}

void TestMeshNodeSampling()
{
    const json doc = {
        {"parameters", {{"peak", 1}}},
        {"nodes", {
            {"hill", {{"op", "radial_height"}, {"radius", 2}, {"peak", {{"$param", "peak"}}}}},
            {"ground", {{"op", "heightfield_to_mesh"}, {"height", "hill"}, {"size_xy", {4, 4}},
                {"resolution_xy", 2}, {"base_z", 3}, {"scale_z", 2}, {"slot", "grass"}}},
            {"layer", {{"op", "mesh_transform"}, {"source", "ground"}, {"translate", {0, 0, 2}}}},
            {"rock", {{"op", "assign_material"}, {"source", "layer"}, {"slot", "rock"}}},
            {"merged", {{"op", "mesh_merge"}, {"inputs", {"ground", "rock"}}}},
            {"cap2", {{"op", "capsule_2d"}, {"a", {-1, 0}}, {"b", {1, 0}}, {"radius", 0.5}}},
            {"cap3", {{"op", "capsule"}, {"a", {0, 0, -1}}, {"b", {0, 0, 1}}, {"radius", 0.5}}},
            {"paint", {{"op", "material"}, {"source", "cap3"}, {"slot", "snow"}}},
        }},
        {"output", "merged"},
    };
    std::string error;
    MeshGraph graph;
    MG_CHECK(MeshGraph::FromJson(doc, graph, error));
    MeshNodeValue value;
    std::vector<MeshNodeSample> samples;
    const json params = {{"peak", 2}};
    const std::vector<Vector3f> positions = {{0.5f, 0, -20}, {3, 0, 0}, {2, 0, 0}, {0, 0, 0}};
    MG_CHECK(MeshGraph::EvaluateNode({{"mesh_graph", doc}}, "hill", value, error, params));
    MG_CHECK(value.height2d && value.type == "height2d" && value.id == "hill");
    MG_CHECK(value.Sample(positions, samples, error));
    if (samples.size() != positions.size()) { MG_CHECK(false); return; }
    MG_CHECK(std::fabs(samples[0].value - 1.125f) < 1e-5f);
    MG_CHECK(samples[0].normal.x > 0.5f && samples[0].normal.z > 0.5f);
    MG_CHECK(samples[1].hit && samples[1].value == 0.0f);
    MG_CHECK(MeshGraph::EvaluateNode(doc, "ground", value, error, params));
    MG_CHECK(value.Sample(positions, samples, error));
    // At this resolution the exact triangle Z is 6, not the continuous field's 5.25.
    MG_CHECK(samples[0].hit && std::fabs(samples[0].position.z - 6.0f) < 1e-5f);
    MG_CHECK(samples[0].normal.z > 0 && samples[0].triangle < value.mesh.triangles.size());
    MG_CHECK(std::fabs(samples[0].uv.x - 2.5f) < 1e-5f && value.materials.NameOf(samples[0].matId) == "grass");
    MG_CHECK(!samples[1].hit && samples[2].hit && samples[2].value == 3 && samples[3].value == 7);
    MG_CHECK(MeshGraph::EvaluateNode(doc, "", value, error, params));
    MG_CHECK(value.Sample(positions, samples, error));
    MG_CHECK(samples[0].value == 8 && value.materials.NameOf(samples[0].matId) == "rock");

    json fieldOnly = doc;
    fieldOnly["output"] = "paint";
    MG_CHECK(!MeshGraph::FromJson(fieldOnly, graph, error)); // Model creation still requires mesh.
    MG_CHECK(MeshGraph::EvaluateNode(fieldOnly, "", value, error));
    MG_CHECK(value.Sample({{0.75f, 0, 0}, {0, 0, 0}}, samples, error));
    MG_CHECK(samples[0].value == 0.25f && samples[0].normal.x > 0.99f && samples[1].value == -0.5f);
    MG_CHECK(value.materials.NameOf(samples[0].matId) == "snow");
    MG_CHECK(MeshGraph::EvaluateNode(doc, "cap2", value, error));
    MG_CHECK(value.Sample({{0, 0.75f, 0}}, samples, error));
    MG_CHECK(samples[0].value == 0.25f && samples[0].normal.y > 0.99f);
    MG_CHECK(!value.Sample({{0, 0, 0}}, samples, error, 0));
    MG_CHECK(!value.Sample({{0, std::numeric_limits<float>::infinity(), 0}}, samples, error));
    MG_CHECK(!MeshGraph::EvaluateNode(doc, "unknown", value, error));
    MeshEvalBudget budget;
    budget.maxVertices = 4;
    MG_CHECK(MeshGraph::EvaluateNode(doc, "hill", value, error, params, budget));
    MG_CHECK(!MeshGraph::EvaluateNode(doc, "ground", value, error, params, budget));
    fieldOnly["nodes"]["cap2"]["a"] = "cap3";
    MG_CHECK(!MeshGraph::EvaluateNode(fieldOnly, "cap2", value, error));
}

void TestMeshScatterTransforms()
{
    RawTriangleMesh target, instance, baked;
    target.positions = {{0, 0, 0}, {4, 0, 0}, {0, 4, 0}, {0, 0, 4}};
    target.triangles = {{{0, 1, 2}, 0}, {{0, 1, 3}, 0}};
    instance.positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    instance.triangles = {{{0, 1, 2}, 0}};
    MeshScatterParams params;
    params.count = 12;
    params.maxSlopeDeg = 20;
    params.minDistance = 0.25f;
    params.offsetAlongNormal = 0.25f;
    MeshEvalBudget budget;
    MeshScatterStats stats;
    std::vector<Transform> transforms;
    std::string error;
    MG_CHECK(SampleMeshScatter(target, params, budget, transforms, stats, error));
    MG_CHECK(stats.requested == params.count && stats.placed == params.count && stats.rejected == 0);
    MG_CHECK(stats.slopeRejectedTriangles == 1 && stats.eligibleTriangles == 1);
    MG_CHECK(stats.attempts == stats.placed + stats.distanceRejected);
    MG_CHECK(BuildMeshScatter(target, instance, params, budget, baked, error));
    MG_CHECK(baked.positions.size() == transforms.size() * instance.positions.size());
    for (std::size_t i = 0; i < transforms.size(); ++i)
    {
        MG_CHECK(transforms[i].GetTranslation().z == 0.25f);
        for (std::size_t j = 0; j < i; ++j)
            MG_CHECK((transforms[i].GetTranslation() - transforms[j].GetTranslation()).Length() >= params.minDistance);
        for (std::size_t j = 0; j < instance.positions.size(); ++j)
            MG_CHECK((baked.positions[i * 3 + j] - transforms[i].TransformPoint(instance.positions[j])).Length() < 1e-5f);
    }
    params.minDistance = 100;
    params.count = 3;
    MG_CHECK(SampleMeshScatter(target, params, budget, transforms, stats, error));
    MG_CHECK(stats.placed == 1 && stats.rejected == 2 && stats.attempts == 160 && stats.distanceRejected == 159);
    budget.maxVertices = 3;
    MG_CHECK(BuildMeshScatter(target, instance, params, budget, baked, error) && baked.positions.size() == 3);
    budget.maxVertices = 2;
    MG_CHECK(!BuildMeshScatter(target, instance, params, budget, baked, error) && baked.positions.empty());
    MG_CHECK(SampleMeshScatter(target, params, budget, transforms, stats, error)); // No geometry copied.
    budget.maxArrayCopies = 2;
    MG_CHECK(!SampleMeshScatter(target, params, budget, transforms, stats, error));
    MG_CHECK(transforms.empty() && stats.placed == 0 && stats.rejected == 3);
    params.count = 1;
    target.triangles.erase(target.triangles.begin());
    MG_CHECK(!SampleMeshScatter(target, params, budget, transforms, stats, error));
    MG_CHECK(stats.eligibleTriangles == 0 && stats.slopeRejectedTriangles == 1);
}

void TestProceduralMaterialAndGlbRoundtrip()
{
    const json matDoc = {
        {"stone", {
            {"roughness", 0.85},
            {"metallic", 0.0},
            {"shared_graph", {
                {"resolution", 64},
                {"seed", 42},
                {"tileable", true},
                {"normal_strength", 2.5},
                {"nodes", {
                    {"tiles", {{"op", "Tile"}, {"columns", 4}, {"rows", 4}, {"gap", 0.05}}},
                    {"noise", {{"op", "FBM"}, {"frequency", 8}, {"octaves", 4}}},
                    {"albedo", {{"op", "GradientMap"}, {"source", "tiles"}, {"colors", {"#44403C", "#A8A29E"}}}},
                }},
                {"outputs", {
                    {"base_color", "albedo"},
                    {"height", "tiles"},
                    {"roughness", "noise"},
                }},
            }},
        }},
        {"gold", {
            {"base_color", {0.95, 0.78, 0.32, 1.0}},
            {"metallic", 0.95},
            {"roughness", 0.22},
        }},
    };
    ProceduralMaterialSet matSet;
    std::string err;
    std::size_t dispatches = 0;
    MG_CHECK(ValidateProceduralMaterials(matDoc, err, &dispatches));
    MG_CHECK(dispatches > 0);
    MG_CHECK(ParseProceduralMaterialSet(matDoc, matSet, err));
    MG_CHECK(matSet.Find("stone") && matSet.Find("stone")->surface && matSet.Find("stone")->surface->Has("normal"));
    MG_CHECK(matSet.Find("stone")->surface->maps[size_t(TextureGen::Map::Normal)].size.format == TextureOutput::RGBA8);
    MG_CHECK(matSet.Find("gold") && matSet.Find("gold")->metallic > 0.9f);

    // Export multi-material procedural model with embedded PNG textures and reload via LoadGltfStaticScene.
    const json meshDoc = {
        {"nodes", {
            {"b", {{"op", "box"}, {"size", {1.2, 0.8, 0.6}}, {"round", 0.05}}},
            {"bm", {{"op", "material"}, {"source", "b"}, {"slot", "stone"}}},
            {"s", {{"op", "sphere"}, {"radius", 0.35}}},
            {"st", {{"op", "transform"}, {"source", "s"}, {"translate", {0.0, 0.0, 0.5}}}},
            {"sm", {{"op", "material"}, {"source", "st"}, {"slot", "gold"}}},
            {"u", {{"op", "union"}, {"a", "bm"}, {"b", "sm"}}},
            {"m", {{"op", "sdf_to_mesh"}, {"source", "u"}, {"resolution", 24}}},
        }},
        {"output", "m"},
    };
    MeshGraph graph;
    ProceduralModelData model;
    MG_CHECK(MeshGraph::FromJson(meshDoc, graph, err));
    MG_CHECK(graph.Evaluate(model, err));

    std::unordered_map<std::string, BakedMaterialImages> baked;
    BakedTextureImage img;
    img.width = 4;
    img.height = 4;
    img.rgba.resize(4 * 4 * 4, 180);
    for (std::size_t i = 0; i < 16; ++i) img.rgba[i * 4 + 3] = 255;
    baked["stone"].baseColorSrgb = img;
    baked["stone"].metallicRoughness = img;
    BakedTextureImage nrm = img;
    for (std::size_t i = 0; i < 16; ++i)
    {
        nrm.rgba[i * 4 + 0] = 128;
        nrm.rgba[i * 4 + 1] = 128;
        nrm.rgba[i * 4 + 2] = 255;
        nrm.rgba[i * 4 + 3] = 255;
    }
    baked["stone"].normalUnorm = nrm;

    const auto tmpGlb = std::filesystem::temp_directory_path() / "aurora_meshgen_roundtrip.glb";
    MG_CHECK(ExportProceduralGlb(tmpGlb, model, &matSet, &baked, err));

    GltfStaticScene loaded;
    MG_CHECK(LoadGltfStaticScene(tmpGlb, loaded, err));
    MG_CHECK(loaded.vertices.size() == model.vertices.size());
    if (loaded.vertices.size() != model.vertices.size())
        std::fprintf(stderr, "  glb verts loaded=%zu exported=%zu\n", loaded.vertices.size(), model.vertices.size());
    MG_CHECK(loaded.indices.size() == model.indices.size());
    MG_CHECK(loaded.subMeshes.size() == model.subMeshes.size());
    MG_CHECK(loaded.materials.size() == 2);
    MG_CHECK(loaded.images.size() >= 3);
    MG_CHECK(std::fabs(loaded.bounds.vMin.x - model.bounds.vMin.x) < 1e-3f);
    MG_CHECK(std::fabs(loaded.bounds.vMax.y - model.bounds.vMax.y) < 1e-3f);
    MG_CHECK(std::fabs(loaded.bounds.vMax.z - model.bounds.vMax.z) < 1e-3f);

    std::error_code ec;
    std::filesystem::remove(tmpGlb, ec);
}

} // namespace

int RunMeshGenUnitTests()
{
    gMeshGenFailures = 0;
    TestSdf2DAndContours();
    TestHeightfieldAndBoolean3D();
    TestDualContouringSharpnessAndCulling();
    TestMeshGraphValidationAndComplexArch();
    TestProfileMeshes();
    TestMeshMask();
    TestSurfaceProcessing();
    TestMeshQuality();
    TestMeshOptimization();
    TestRefineMesh();
    TestPrefabAssembly();
    TestPrefabDependencies();
    TestMeshGraphDiscovery();
    TestMeshNodeSampling();
    TestMeshScatterTransforms();
    TestProceduralMaterialAndGlbRoundtrip();
    return gMeshGenFailures;
}
