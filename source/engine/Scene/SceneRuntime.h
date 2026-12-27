#pragma once

#include "Physics/PhysicsWorld.h"

namespace Aurora
{
class SceneRenderer;
struct SceneAgentHooks;

// Optional bridge for hosts with terrain and collision. Scene and renderer
// outlive this runtime. Static scene players need no physics world.
class SceneRuntime
{
public:
    SceneRuntime(Scene& scene, SceneRenderer& renderer) : scene_(scene), renderer_(renderer) {}
    PhysicsWorld& Physics() { return physics_; }
    std::shared_ptr<const TerrainCpuField> TerrainField(NodeId id) const;
    bool SyncPhysics(std::string& error);
    bool SyncPhysics();
    bool FlushTerrain(bool sync, std::string& error);
    void BindTerrainPhysics(SceneAgentHooks& hooks);

private:
    Scene& scene_;
    SceneRenderer& renderer_;
    PhysicsWorld physics_;
};
} // namespace Aurora
