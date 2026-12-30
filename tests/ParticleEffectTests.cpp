#include "Core/AgentServer.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Scene/ParticleEffect.h"
#include "Scene/Agent/SceneAgentBridge.h"
#include "Scene/SceneComponents.h"

#include <cmath>
#include <cstdio>
#include <limits>

int RunParticleEffectUnitTests()
{
    using namespace Aurora;
    using nlohmann::json;
    int failures = 0;
    auto check = [&](bool condition, const std::string& message) {
        if (!condition)
        {
            std::fprintf(stderr, "ParticleEffectTests: %s\n", message.c_str());
            ++failures;
        }
    };
    try
    {
        std::string error;
        const auto example = ParticleEffectSchema().at("example");
        ParticleEffectAsset asset;
        check(CompileParticleEffect(example, asset, error) && asset.peakCandidates == 24, "runnable schema example");
        const auto original = asset.layers.at(0);
        auto changed = example;
        changed["layers"][0]["render"]["color"] = "#80808080";
        changed["layers"].insert(changed["layers"].begin(), json{{"id", "other"}});
        check(CompileParticleEffect(changed, asset, error) && asset.layers.at(1).salt == original.salt &&
            asset.layers.at(0).salt != original.salt, "inserting a layer or changing color preserves the seed");
        const auto& color = asset.layers.at(1).color;
        check(std::abs(color.x - .21586f) < .0001f && std::abs(color.w - .50196f) < .0001f,
            "sRGB conversion leaves alpha linear");
        auto invalid = [&](const json& doc, const char* path) {
            check(!CompileParticleEffect(doc, asset, error) && error.find(path) != std::string::npos &&
                asset.definition == changed, std::string("atomic failure with path ") + path + " (" + error + ")");
        };
        auto bad = example;
        bad["layers"].push_back(json{{"id", "sparks"}});
        invalid(bad, "layers[1].id");
        bad = example;
        bad["layers"][0]["emit"]["lifetime"] = {1, .2};
        invalid(bad, "emit.lifetime");
        bad["layers"][0]["emit"]["lifetime"] = std::numeric_limits<double>::infinity();
        invalid(bad, "emit.lifetime");
        bad = example;
        bad["layers"][0]["motion"]["direction"] = {0, 0, 0};
        invalid(bad, "motion.direction");
        bad = example;
        bad["layers"][0]["curves"]["diameter"] = {{0, 1}, {0, 2}};
        invalid(bad, "curves.diameter[1]");
        bad = example;
        bad["layers"][0]["render"]["intensitiy"] = 3;
        invalid(bad, "render.intensitiy");
        bad = example;
        auto& mask = bad["layers"][0]["render"]["mask"];
        mask = {{"file", "../private.png"}};
        invalid(bad, "mask.file");
        mask = {{"recipe", "unknown"}};
        invalid(bad, "mask.recipe");
        mask = {{"graph", json::parse(R"({"nodes":{"ring":{"op":"Shape","shape":"ring","radius":0.3,"width":0.05}},"output":"ring"})")},
                {"node", "missing"}};
        invalid(bad, "mask.graph");
        mask["node"] = "ring";
        ParticleEffectAsset masked;
        check(CompileParticleEffect(bad, masked, error), "inline graph and selected node");
        bad = example;
        bad["layers"][0]["emit"]["burst"] = 65536;
        bad["layers"].push_back(json{{"id", "one_more"}});
        invalid(bad, "layers[1].emit");
        bad = example;
        bad["period"] = .001;
        invalid(bad, "emit.lifetime");

        auto doc = json::parse(R"({
            "version":1, "period":1,
            "layers":[{"id":"dust","emit":{"burst":3,"rate":2.5,"lifetime":[0.07,1.25]}}]
        })");
        check(CompileParticleEffect(doc, asset, error) && asset.peakCandidates == 11,
            "peak includes both sides of a short loop seam");
        const auto& l = asset.layers.at(0);
        const auto count = [](const std::vector<EffectBirthRange>& spans) {
            unsigned sum = 0;
            for (const auto& span : spans) sum += span.count;
            return sum;
        };
        check(count(EffectBirths(l, 1, 0)) == 4, "tick zero includes burst and the first rate birth");
        check(count(EffectBirths(l, 1, 2)) == 11, "loop maximum includes surviving candidates");
        check(count(EffectBirths(l, 1, 1.25, 0)) == 0, "exclusive death and inclusive stop");
        check(count(EffectBirths(l, 1, 1.2, 0)) == 4, "stop drains both streams");
        check(EffectBirths(l, 1, 1e6, 1.25).empty(), "long after stop");
        const auto tail = EffectBirths(l, 0, 1.75);
        check(tail.size() == 1 && tail.front().first == 5 && tail.front().count == 1 &&
            std::abs(tail.front().firstAge - .95f) < .00001f, "one-shot rate ordinals survive prefix expiration");
        const auto future = EffectBirths(l, .1, 10000.0);
        check(!future.empty() && future.back().cycle == 100000 && future.back().firstAge < 1e-6f,
            "repeated decimal periods do not move boundary births");

        // Compare the range solver with a deliberately simple, independent birth enumeration.
        for (double rate : {0., 3., 5.5, 17.})
        for (double life : {.025, .2, .35, .5, 1.2})
        {
            doc["period"] = .5;
            auto& layer = doc["layers"][0];
            layer["start"] = .05;
            layer["emit"]["rate"] = rate;
            layer["emit"]["lifetime"] = life;
            check(CompileParticleEffect(doc, asset, error), "compile boundary fixture");
            for (double stop : {-1., 1.05})
            for (int tick = 0; tick <= 240; ++tick)
            {
                const double time = tick / 60.;
                unsigned expected = 0;
                for (int cycle = 0; cycle <= 8; ++cycle)
                {
                    const auto birth = .05 + cycle * .5;
                    const auto alive = [&](double t) {
                        return t <= time + 1e-9 && t + life > time + 1e-9 && (stop < 0 || t <= stop + 1e-9);
                    };
                    if (alive(birth)) expected += 3;
                    if (rate > 0)
                        for (int k = 0; k / rate < .45 - 1e-9; ++k)
                            if (alive(birth + k / rate)) ++expected;
                }
                const auto found = count(EffectBirths(asset.layers.at(0), asset.period, time, stop));
                check(found == expected && found <= asset.peakCandidates, "birth enumeration and peak bound");
            }
        }

        Scene scene;
        AgentServer server;
        SceneAgentBridge bridge(scene);
        bridge.Attach(server);
        const auto call = [&](const char* command, const json& params = json::object()) {
            return server.DispatchEnvelope({{"command", command}, {"params", params}});
        };
        const auto rev = server.Revision();
        const auto schema = call("vfx.schema");
        check(schema.at("result").at("example") == example &&
            call("vfx.schema", {{"module", "emit"}}).at("result").at("fields").contains("lifetime"),
            "read-only schema and module lookup");
        check(call("vfx.validate", {{"definition", example}}).at("result").at("valid") == true &&
            call("vfx.validate", {{"definition", bad}}).at("ok") == false && server.Revision() == rev,
            "read-only validation has no side effects");
        const json define{{"op","define_effect"},{"name","hit"},{"definition",example}};
        const json create{{"op","create_node"},{"name","Hit"},{"components",{{"ParticleEffect",{{"effect","hit"}}}}}};
        const json batch{{"ops",json::array({define,create})}};
        check(call("scene.batch", batch).at("ok") == false && !scene.ProceduralAssets().FindEffect("hit"),
            "read-only cannot define assets");
        server.SetMode(AgentMode::Dev);
        check(call("scene.batch", batch).at("ok") == true && scene.ProceduralAssets().FindEffect("hit"),
            "define and instantiate in one transaction");
        const auto saved = scene.Serialize(AgentDetailLevel::Full);
        Scene loaded;
        check(loaded.Deserialize(saved, error) && loaded.ProceduralAssets().FindEffect("hit") &&
            loaded.ProceduralAssets().FindEffect("hit")->definition == example, "effect library round trip");
        auto dangling = saved;
        dangling.erase("procedural_assets");
        check(!loaded.Deserialize(dangling, error) && loaded.ProceduralAssets().FindEffect("hit"),
            "scene load rejects unbound effects without replacing the old scene");
        auto missing = create;
        missing["components"]["ParticleEffect"]["effect"] = "missing";
        check(call("scene.set", {{"node","/Hit"},{"dry_run",true},{"components",missing.at("components")}}).at("ok") == false,
            "dry run checks unresolved effect ids");
        auto replacement = define;
        replacement["definition"] = changed;
        check(call("scene.batch", {{"ops",json::array({replacement,missing})}}).at("ok") == false &&
            scene.ProceduralAssets().FindEffect("hit")->definition == example, "failed batch rolls back asset replacement");
        const auto action = [&](const char* name, const json& args) {
            return call("scene.invoke", {{"node","/Hit"},{"component","ParticleEffect"},{"action",name},{"args",args}});
        };
        check(action("seek", {{"tick", 8}}).at("ok") == true && action("isolate", {{"solo","sparks"}}).at("ok") == true &&
            action("isolate", {{"solo","missing"}}).at("ok") == false, "preview actions check layer names");
        check(call("scene.undo").at("ok") == true && !scene.ProceduralAssets().FindEffect("hit") &&
            call("scene.redo").at("ok") == true && scene.ProceduralAssets().FindEffect("hit"),
            "preview does not pollute undo or redo");
        const auto restored = scene.FindComponents<ParticleEffectComponent>(false);
        check(restored.size() == 1 && restored[0]->tick_ == 8 && restored[0]->solo_.empty(),
            "redo preserves seek time but drops temporary isolation");
        auto& effect = *restored.at(0);
        auto& owner = *effect.Owner();
        effect.triggered_ = false;
        owner.SetWorldPosition({1,0,0});
        const auto before = scene.Serialize(AgentDetailLevel::Full);
        auto extracted = ExtractRenderScene(scene, 1.0f);
        check(extracted.effects.size() == 1 && !effect.triggered_ &&
            scene.Serialize(AgentDetailLevel::Full) == before, "render extraction leaves trigger state unchanged");
        owner.SetWorldPosition({2,0,0});
        effect.Restart();
        owner.SetWorldPosition({3,0,0});
        extracted = ExtractRenderScene(scene, 1.0f);
        check(extracted.effects.at(0).triggerWorld._41 == 2 && extracted.effects.at(0).world._41 == 3,
            "restart captures a stable transform independently of later motion");
    }
    catch (const std::exception& e)
    {
        check(false, e.what());
    }
    return failures;
}
