#include "Physics/PhysicsWorld.h"
#include "Scene/ColliderComponent.h"
#include "Scene/SceneComponents.h"

#include <cstdio>

int RunPhysicsUnitTests()
{
    using namespace Aurora;
    int failures = 0;
    auto check = [&](bool condition, const char* message) {
        if (!condition)
        {
            std::fprintf(stderr, "PhysicsTests: %s\n", message);
            ++failures;
        }
    };

    PhysicsWorld world;
    PhysicsWorldConfig config;
    config.deterministicSingleThread = true;
    config.enableDefaultGroundPlane = false;
    if (!world.Initialize(config))
    {
        check(false, "failed to initialize Jolt");
        return failures;
    }

    // Keep the physics world across scene replacements. Fresh scenes reuse the same
    // node ID, asset name, asset revision and component revisions.
    for (const auto mode : {ColliderMode::ConvexHull, ColliderMode::Mesh})
    {
        NodeId id = InvalidNodeId;
        auto replace = [&](int width, int depth) {
            Scene scene;
            auto graph = nlohmann::json::parse(R"({
                "parameters":{"width":1},
                "nodes":{"box":{"op":"mesh_beveled_box","size":[{"$param":"width"},1,1]}},
                "output":"box"
            })");
            graph["nodes"]["box"]["size"][1] = depth;
            std::string error;
            check(scene.ProceduralAssets().DefineMesh("probe", graph, {}, error), "define probe");
            auto& node = scene.CreateNode("Probe");
            if (id == InvalidNodeId)
                id = node.Id();
            check(node.Id() == id, "expected a reused node ID");
            auto& model = node.AddComponent<ModelComponent>();
            model.source_ = ModelSource::Procedural;
            model.proceduralAsset_ = "probe";
            model.proceduralParams_ = {{"width", width}};
            node.AddComponent<ColliderComponent>().mode_ = mode;
            check(world.SyncFromScene(scene, {}, &error), "sync replacement scene");
        };
        auto hitsProbe = [&](float x, float y) {
            PhysicsHit hit;
            return world.Raycast(Vector3f(x, y, 3.f), Vector3f(0.f, 0.f, -1.f), 5.f, kPhysicsMaskStatic, hit)
                && hit.nodeId == id;
        };

        replace(1, 1);
        check(hitsProbe(.1f, 0.f) && !hitsProbe(1.5f, 0.f), "initial narrow collider");
        replace(4, 1);
        check(hitsProbe(1.5f, 0.f) && !hitsProbe(0.f, .8f), "parameters changed at equal revision");
        replace(4, 2);
        check(hitsProbe(0.f, .8f), "mesh graph changed at equal revision");
        replace(1, 2);
        check(hitsProbe(.1f, 0.f) && !hitsProbe(1.5f, 0.f), "old wide collider survived shrink");
    }
    return failures;
}
