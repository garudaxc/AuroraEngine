#include "Render/MeshGen/DualContouring.h"
#include "Render/MeshGen/GlbExporter.h"
#include "Render/MeshGen/Heightfield2D.h"
#include "Render/MeshGen/MeshGraph.h"
#include "Render/MeshGen/MeshOps.h"
#include "Render/MeshGen/ProceduralMaterial.h"
#include "Render/MeshGen/Sdf2D.h"
#include "Render/MeshGen/Sdf3D.h"
#include "Resource/GltfStaticScene.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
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
    MG_CHECK(matSet.Find("stone") && matSet.Find("stone")->normalTex.has_value());
    MG_CHECK(matSet.Find("stone")->normalTex->format == TextureOutput::RGBA16F);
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
    TestProceduralMaterialAndGlbRoundtrip();
    return gMeshGenFailures;
}
