#include "Render/Terrain/TerrainGenerator.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <thread>

int TestTerrainFeatures()
{
    using namespace Aurora;
    using nlohmann::json;
    int failures = 0;
    auto check = [&](bool ok, const char* expr, int line) {
        if (!ok)
        {
            std::fprintf(stderr, "TerrainFeatureTests: FAIL (%d): %s\n", line, expr);
            ++failures;
        }
    };
#define GA_CHECK(cond) check((cond), #cond, __LINE__)
    TerrainComponent component;
    component.preset_ = "flat";
    component.heightmapResolution_ = 128;
    component.splatmapResolution_ = 256;
    component.worldSizeXY_ = {127, 90};
    component.features_ = json::parse(R"([
        {"type":"road","points_xy":[[-48,-40],[-46,0],[-50,40]],"layer":1,"width":6},
        {"type":"river","points_xy":[[5,44],[10,0],[3,-45]],"bed_layer":3,"bank_layer":1,"width":10},
        {"type":"mountain_range","points_xy":[[45,-32],[52,34]],"width":34,"height":28,"branches":3},
        {"type":"road","mode":"auto","start_xy":[-23,-36],"end_xy":[-20,36],"layer":2}
    ])");
    std::string error;
    TerrainRecipe recipe;
    GA_CHECK(ParseTerrainRecipe(component, Vector3f(0,0,17), recipe, error));
    auto a = BuildSharedTerrainField(recipe, nullptr, error);
    if (!a) { std::fprintf(stderr, "%s\n", error.c_str()); return failures+1; }
    GA_CHECK(a->paths.size() == 3);
    GA_CHECK(a->SampleMask("road", -46, 0) > .98f);
    GA_CHECK(a->SampleAll(-46, 0).splatWeights[1] > .98f);
    GA_CHECK(a->SampleAll(-23, -36).splatWeights[2] > .9f);
    GA_CHECK(a->SampleAll(10, 0).splatWeights[3] > .98f);
    GA_CHECK(a->SampleHeight(10, 0) < 15.5f);
    GA_CHECK(a->SampleMask("riverbed", 10, 0) > .98f);
    GA_CHECK(a->SampleMask("riverbank", 16, 0) > .6f);
    GA_CHECK(a->SampleMask("vegetation_exclusion", -46, 0) > .98f);
    GA_CHECK(a->SampleMask("mountain", 48, 0) > .5f);
    GA_CHECK(a->SampleMask("missing", 48, 0) == 0.f);
    for (size_t i = 0; i < a->splatRgba8.size(); i += 4)
    {
        auto px = a->splatRgba8.data() + i;
        GA_CHECK(px[0] + px[1] + px[2] + px[3] == 255);
    }
    // A moved node is not allowed to reuse the previous origin's cached field.
    TerrainRecipe moved;
    GA_CHECK(ParseTerrainRecipe(component, Vector3f(1,0,25), moved, error));
    auto b = BuildSharedTerrainField(moved, nullptr, error);
    GA_CHECK(b && a != b && std::abs(b->SampleHeight(-46,0) - 25.f) < .003f);
    GA_CHECK(BuildSharedTerrainField(recipe, nullptr, error) == a);

    // Automatic overlays cover a CPU-readable external splat, manual paint wins last.
    TextureMipPayload base;
    base.width = base.height = 4;
    base.mipLevels = 1;
    base.format = Surface::FMT_R8G8B8A8;
    base.mips.emplace_back(64u, uint8_t{0});
    for (int i = 0; i < 16; ++i) base.mips[0][4*i] = 255;
    TerrainSplatOp paint;
    paint.op = "paint_disk";
    paint.layerIndex = 3;
    paint.centerXY = {-46, 0};
    paint.radius = 2.f;
    recipe.splatOps.push_back(paint);
    TerrainCpuField painted = *a;
    painted.splatResolution = recipe.splatmapResolution = 64;
    GA_CHECK(GenerateTerrainSplatRgba8(recipe, *a, &base, painted.splatRgba8, nullptr, error));
    GA_CHECK(painted.SampleSplatWeights(-46,0)[3] > .95f);
    GA_CHECK(painted.SampleSplatWeights(-46,12)[1] > .8f);
    GA_CHECK(painted.SampleSplatWeights(-35,0)[0] > .99f);

    component.features_ = json::parse(R"([
        {"type":"mountain_range","width":60,"height":25},
        {"type":"river","width":5,"branches":2},
        {"type":"road","width":3,"max_slope_deg":9}
    ])");
    component.erosion_ = json::parse(R"({"hydraulic":{"iterations":3},"thermal":{"iterations":2}})");
    component.MarkTerrainDirty();
    GA_CHECK(ParseTerrainRecipe(component, Vector3f::ZERO, recipe, error));
    std::shared_ptr<const TerrainCpuField> worker;
    std::thread job([&] { std::string detail; worker = BuildSharedTerrainField(recipe, nullptr, detail); });
    auto automatic = BuildSharedTerrainField(recipe, nullptr, error);
    job.join();
    GA_CHECK(worker && automatic == worker);
    if (!automatic) { std::fprintf(stderr, "%s\n", error.c_str()); return failures+1; }
    GA_CHECK(automatic->paths.size() >= 2);
    for (const auto& path : automatic->paths)
    {
        for (size_t i = 1; i < path.points.size(); ++i)
        {
            const auto delta = path.points[i] - path.points[i - 1];
            if (path.type == "road")
                GA_CHECK(std::abs(delta.z) <= std::tan(.15708f) * std::hypot(delta.x, delta.y) + .001f);
            else
                GA_CHECK(delta.z <= .0001f);
        }
    }
    component.MarkTerrainDirty();
    GA_CHECK(ParseTerrainRecipe(component, Vector3f::ZERO, recipe, error));
    auto again = BuildSharedTerrainField(recipe, nullptr, error);
    GA_CHECK(again && again != automatic && automatic->heightUnorm16 == again->heightUnorm16 &&
        automatic->splatRgba8 == again->splatRgba8 && automatic->masks == again->masks);

    // These two routes used to leave the north edge between valid control points.
    for (unsigned seed : {7u, 17u})
    {
        TerrainComponent edge;
        edge.preset_ = "custom";
        edge.seed_ = seed;
        edge.worldSizeXY_ = {192, 192};
        edge.heightmapResolution_ = edge.splatmapResolution_ = 256;
        edge.maxHeight_ = 100;
        edge.heightOps_ = json::parse(R"([{"op":"fbm","amplitude":12,"frequency":0.01,"octaves":4}])");
        edge.features_ = json::parse(R"([
            {"type":"mountain_range","width":80,"height":38,"branches":8},
            {"type":"river","width":7,"depth":1.8,"branches":3},
            {"type":"road","width":4}
        ])");
        edge.erosion_ = json::parse(R"({"hydraulic":{"iterations":4},"thermal":{"iterations":2}})");
        GA_CHECK(ParseTerrainRecipe(edge, Vector3f::ZERO, recipe, error));
        auto field = BuildSharedTerrainField(recipe, nullptr, error);
        GA_CHECK(field && !field->paths.empty());
        if (!field) continue;
        for (const auto& path : field->paths)
            for (const auto& p : path.points)
            {
                GA_CHECK(field->ContainsWorldXY(p.x, p.y));
                if (path.type == "road")
                {
                    GA_CHECK(std::abs(p.x) <= 93.f && std::abs(p.y) <= 93.f);
                    GA_CHECK(field->SampleMask("road", p.x, p.y) > .95f);
                }
            }
    }

    component.features_ = json::parse(R"([
        {"type":"river","points_xy":[[0,45],[0,-45]]},
        {"type":"road","start_xy":[-42,0],"end_xy":[42,0]}
    ])");
    component.MarkTerrainDirty();
    GA_CHECK(ParseTerrainRecipe(component, Vector3f::ZERO, recipe, error));
    GA_CHECK(!BuildSharedTerrainField(recipe, nullptr, error) && error.find("river") != std::string::npos);
#undef GA_CHECK
    return failures;
}
