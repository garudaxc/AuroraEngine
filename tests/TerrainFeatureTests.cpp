#include "Render/Terrain/TerrainGenerator.h"
#include "Render/Terrain/TerrainFeatures.h"

#include <algorithm>
#include <array>
#include <atomic>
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
    auto normalized = [](const std::vector<uint8_t>& weights) {
        if (weights.empty() || weights.size() % 4 != 0) return false;
        for (size_t i = 0; i < weights.size(); i += 4)
            if (weights[i] + weights[i+1] + weights[i+2] + weights[i+3] != 255) return false;
        return true;
    };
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
    GA_CHECK(recipe.watershed && !recipe.HasLandforms());
    GA_CHECK(ParseTerrainRecipe(component, Vector3f(0,0,17), recipe, error));
    GA_CHECK(recipe.watershed && recipe.HasLandforms());
    GA_CHECK(recipe.features.size() == 4 && !recipe.features[1].naturalRiver && !recipe.erosion.multiFlow);
    auto a = BuildSharedTerrainField(recipe, nullptr, error);
    if (!a) { std::fprintf(stderr, "%s\n", error.c_str()); return failures+1; }
    GA_CHECK(a->masks.count("channel") && a->masks.count("divide"));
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
    GA_CHECK(normalized(a->splatRgba8));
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

    // A shallow tributary joins a deeper bend. Use flat ground and a nonzero
    // world Z to isolate grading, including the reference level at the join.
    {
        TerrainComponent valley;
        valley.preset_ = "flat";
        valley.seed_ = 3107;
        valley.heightmapResolution_ = 128;
        valley.splatmapResolution_ = 256;
        valley.worldSizeXY_ = {127, 127};
        valley.features_ = json::parse(R"([
            {"type":"river","profile":"natural","width":12,"depth":2.4,"bed_layer":3,"bank_layer":1,
             "points_xy":[[8,58],[-14,26],[0,0],[10,-27],[-8,-58]]},
            {"type":"river","profile":"natural","width":6,"depth":1.1,"bed_layer":3,"bank_layer":1,
             "points_xy":[[55,30],[32,12],[17,14],[0,0]]}
        ])");
        TerrainRecipe rivers;
        GA_CHECK(ParseTerrainRecipe(valley, Vector3f(0,0,17), rivers, error));
        GA_CHECK(rivers.features.size() == 2 && rivers.features[0].naturalRiver && rivers.features[1].naturalRiver);
        auto field = BuildSharedTerrainField(rivers, nullptr, error);
        GA_CHECK(field && field->paths.size() == 2);
        if (field && field->paths.size() == 2)
        {
            const auto& main = field->paths[0];
            const auto& feeder = field->paths[1];
            auto join = std::find_if(main.points.begin(), main.points.end(), [](const Vector3f& p) {
                return std::abs(p.x) + std::abs(p.y) < .001f;
            });
            GA_CHECK(join != main.points.end() && !feeder.points.empty());
            if (join != main.points.end() && !feeder.points.empty())
            {
                GA_CHECK((feeder.points.back() - *join).LengthSQ() < 1.e-6f);
                GA_CHECK(field->SampleHeight(0,0) < join->z - .5f);
            }
            GA_CHECK(field->actualMaxZ <= 17.003f);
            for (const auto& path : field->paths)
            {
                GA_CHECK(path.points.size() >= 2 && path.sectionScales.size() == path.points.size() &&
                    path.depthScales.size() == path.points.size());
                for (size_t i = 1; i < path.points.size(); ++i)
                    GA_CHECK(path.points[i].z <= path.points[i-1].z + .0001f);
            }
            for (const auto* scales : {&main.sectionScales, &main.depthScales})
            {
                const auto range = std::minmax_element(scales->begin(), scales->end());
                GA_CHECK(!scales->empty() && *range.first > 0.f && *range.second - *range.first > .01f);
            }
            GA_CHECK(main.sectionScales != main.depthScales);
            GA_CHECK(normalized(field->splatRgba8));

            // The overlay mixes the existing substrate into an unpainted
            // bend, while an explicit disk at the junction still wins.
            TerrainCpuField overlay = *field;
            paint.layerIndex = 2;
            paint.centerXY = {0, 0};
            rivers.splatOps.push_back(paint);
            GA_CHECK(GenerateTerrainSplatRgba8(rivers, *field, &base, overlay.splatRgba8, nullptr, error));
            const auto mix = overlay.SampleSplatWeights(-14,26);
            GA_CHECK(mix[3] > .25f && mix[3] < .99f && mix[0] > .01f);
            GA_CHECK(overlay.SampleSplatWeights(0,0)[2] > .99f);
            GA_CHECK(normalized(overlay.splatRgba8));
        }

        // Pre-route the natural river with D8, then use MFD for transport.
        // The final flow rebuild must not add a second trunk.
        valley.features_ = json::parse(R"([
            {"type":"river","profile":"natural","start_xy":[0,0],"width":8,"branches":0}
        ])");
        valley.erosion_ = json::parse(R"({"hydraulic":{"routing":"mfd","iterations":2}})");
        valley.MarkTerrainDirty();
        GA_CHECK(ParseTerrainRecipe(valley, Vector3f::ZERO, rivers, error) && rivers.erosion.multiFlow);
        auto routed = BuildSharedTerrainField(rivers, nullptr, error);
        GA_CHECK(routed && routed->masks.count("flow") && routed->masks.count("erosion") &&
            routed->paths.size() == 1 && routed->paths[0].points.size() >= 2 &&
            routed->paths[0].sectionScales.size() == routed->paths[0].points.size() &&
            routed->paths[0].depthScales.size() == routed->paths[0].points.size());
        valley.features_[0]["profile"] = "unknown";
        GA_CHECK(!ParseTerrainRecipe(valley, Vector3f::ZERO, rivers, error) && error.find("profile") != std::string::npos);
        valley.features_[0]["profile"] = "uniform";
        valley.erosion_["hydraulic"]["routing"] = "unknown";
        GA_CHECK(!ParseTerrainRecipe(valley, Vector3f::ZERO, rivers, error) && error.find("routing") != std::string::npos);
        valley.erosion_["hydraulic"]["routing"] = "d8";
        GA_CHECK(ParseTerrainRecipe(valley, Vector3f::ZERO, rivers, error) && !rivers.erosion.multiFlow &&
            rivers.features.size() == 1 && !rivers.features[0].naturalRiver);
    }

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

    // Switch the same non-square valley in place. Use independent height and
    // splat grids, and keep the original field alive to detect stale cache hits.
    {
        TerrainComponent valley;
        valley.preset_ = "custom";
        valley.seed_ = 3107;
        valley.worldSizeXY_ = {192, 128};
        valley.heightmapResolution_ = 128;
        valley.splatmapResolution_ = 256;
        valley.heightOps_ = json::parse(R"([{"op":"fbm","frequency":0.018,"amplitude":8,"octaves":4}])");
        valley.features_ = json::parse(R"([
            {"type":"mountain_range","height":41,"width":62,"branches":5,
             "points_xy":[[-72,-55],[-56,-5],[-68,56]]},
            {"type":"mountain_range","height":37,"width":66,"branches":4,
             "points_xy":[[62,57],[72,8],[59,-56]]},
            {"type":"river","profile":"natural","width":9,"depth":2,
             "points_xy":[[7,55],[-8,21],[6,-9],[-4,-64]]}
        ])");
        valley.erosion_ = json::parse(R"({"hydraulic":{"enabled":true,"routing":"mfd","iterations":4}})");
        TerrainRecipe r;
        GA_CHECK(valley.ApplyPatch(json{{"landform_mode", "classic"}}, false, error));
        GA_CHECK(ParseTerrainRecipe(valley, Vector3f::ZERO, r, error) && !r.watershed);
        const auto originalRevision = r.revision;
        auto classic = BuildSharedTerrainField(r, nullptr, error);
        GA_CHECK(classic && !classic->masks.count("channel") && !classic->masks.count("divide"));
        GA_CHECK(!valley.ApplyPatch(json{{"landform_mode", "unknown"}}, false, error));
        GA_CHECK(valley.terrainRevision_ == originalRevision && valley.landformMode_ == "classic");
        GA_CHECK(valley.ApplyPatch(json{{"landform_mode", "watershed"}}, false, error));
        GA_CHECK(ParseTerrainRecipe(valley, Vector3f::ZERO, r, error) && r.watershed &&
            r.revision != originalRevision && r.erosion.multiFlow && r.erosion.hydraulicIterations == 4);
        auto basin = BuildSharedTerrainField(r, nullptr, error);
        GA_CHECK(basin && classic && basin != classic && basin->heightUnorm16 != classic->heightUnorm16);
        if (!basin) { std::fprintf(stderr, "%s\n", error.c_str()); return failures+1; }
        GA_CHECK(basin->CellSizeX() > basin->CellSizeY() && basin->paths.size() == 1);
        GA_CHECK(basin->splatRgba8.size() == 4u * 256u * 256u && normalized(basin->splatRgba8));
        for (const char* key : {"channel", "divide"})
        {
            const auto it = basin->masks.find(key);
            GA_CHECK(it != basin->masks.end() && it->second.size() == 128u * 128u);
            if (it == basin->masks.end() || it->second.size() != 128u * 128u) continue;
            const auto& values = it->second;
            std::array<bool, 256> levels{};
            for (uint8_t v : values) levels[v] = true;
            GA_CHECK(std::count(levels.begin(), levels.end(), true) >= 8);
            const auto peak = std::max_element(values.begin(), values.end());
            const size_t index = size_t(peak - values.begin());
            const auto lo = basin->WorldMinXY();
            const float x = lo.x + float(index % 128) * basin->CellSizeX();
            const float y = lo.y + float(index / 128) * basin->CellSizeY();
            GA_CHECK(std::abs(basin->SampleMask(key, x, y) - *peak / 255.f) < .001f);
        }

        // A serialized copy must rebuild independently and reproduce all CPU data.
        TerrainComponent copy;
        GA_CHECK(copy.Deserialize(valley.SerializeSource(), error));
        GA_CHECK(ParseTerrainRecipe(copy, Vector3f::ZERO, r, error) && r.watershed);
        auto replay = BuildSharedTerrainField(r, nullptr, error);
        GA_CHECK(replay && replay != basin && replay->heightUnorm16 == basin->heightUnorm16 &&
            replay->masks == basin->masks && replay->splatRgba8 == basin->splatRgba8);
        GA_CHECK(valley.ApplyPatch(json{{"landform_mode", "classic"}}, false, error));
        GA_CHECK(ParseTerrainRecipe(valley, Vector3f::ZERO, r, error) && !r.watershed);
        auto restored = BuildSharedTerrainField(r, nullptr, error);
        GA_CHECK(restored && classic && restored->heightUnorm16 == classic->heightUnorm16 &&
            restored->masks == classic->masks && restored->splatRgba8 == classic->splatRgba8);

        // Selecting a mode without features or active erosion must keep the base
        // terrain path, without extra allocation, analysis or painting.
        valley.features_ = json::array();
        valley.erosion_["hydraulic"]["enabled"] = false;
        valley.MarkTerrainDirty();
        GA_CHECK(ParseTerrainRecipe(valley, Vector3f::ZERO, r, error) && !r.HasLandforms());
        TerrainCpuField reference;
        GA_CHECK(GenerateTerrainHeightField(r, nullptr, reference, nullptr, error));
        GA_CHECK(valley.ApplyPatch(json{{"landform_mode", "watershed"}}, false, error));
        GA_CHECK(ParseTerrainRecipe(valley, Vector3f::ZERO, r, error) && r.watershed &&
            !r.HasLandforms() && r.erosion.hydraulicIterations == 0);
        auto unchanged = BuildSharedTerrainField(r, nullptr, error);
        GA_CHECK(unchanged && unchanged->heightUnorm16 == reference.heightUnorm16 &&
            unchanged->masks.empty() && unchanged->featureLayers.empty() && !unchanged->timingsMs.count("watershed"));

        // No height_ops means cancellation must reach the landform stage.
        valley.heightOps_ = json::array();
        valley.erosion_["hydraulic"]["enabled"] = true;
        valley.MarkTerrainDirty();
        GA_CHECK(ParseTerrainRecipe(valley, Vector3f::ZERO, r, error) && r.erosion.hydraulicIterations > 0);
        std::atomic<bool> cancel{true};
        GA_CHECK(!BuildSharedTerrainField(r, &cancel, error) && error.find("Cancel") != std::string::npos);
        cancel.store(false);
        auto blank = BuildSharedTerrainField(r, &cancel, error);
        GA_CHECK(blank && blank->paths.empty() && blank->actualMinZ == blank->actualMaxZ &&
            blank->masks.count("channel") && blank->masks.count("divide") && normalized(blank->splatRgba8));

        // The low-level API also accepts grids smaller than a Terrain component.
        TerrainCpuField tiny;
        tiny.resolution = 3;
        std::vector<float> heights(9);
        GA_CHECK(ApplyTerrainFeatures(r, tiny, heights, nullptr, error));
        heights.pop_back();
        GA_CHECK(!ApplyTerrainFeatures(r, tiny, heights, nullptr, error));

        // A narrow east-west bed on elongated cells must not cover the entire map.
        valley.worldSizeXY_ = {8192, 16};
        valley.heightmapResolution_ = 128;
        valley.features_ = json::parse(R"([{"type":"river","width":2,"points_xy":[[-4096,0],[4096,0]]}])");
        valley.MarkTerrainDirty();
        GA_CHECK(ParseTerrainRecipe(valley, Vector3f::ZERO, r, error));
        auto narrow = BuildSharedTerrainField(r, nullptr, error);
        GA_CHECK(narrow && narrow->SampleMask("channel", 0.f, 0.f) > .9f &&
            narrow->SampleMask("channel", 0.f, 6.f) < .9f);
    }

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
