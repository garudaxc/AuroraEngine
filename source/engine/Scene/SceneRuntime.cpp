#include "Core/stdheader.h"
#include "Scene/SceneRuntime.h"
#include "Core/Log.h"
#include "Render/Pipeline/SceneRenderer.h"
#include "Render/Terrain/TerrainRenderer.h"
#include "Scene/Agent/SceneAgentBridge.h"

namespace Aurora
{
std::shared_ptr<const TerrainCpuField> SceneRuntime::TerrainField(NodeId id) const
{
    const auto* node = scene_.FindById(id);
    auto& terrain = renderer_.Terrain();
    return node && terrain.IsInitialized() ? terrain.GetCpuField(*node) : nullptr;
}

bool SceneRuntime::SyncPhysics(std::string& error)
{
    return !physics_->IsInitialized() ||
        physics_->SyncFromScene(scene_, [this](NodeId id) { return TerrainField(id); }, &error);
}

bool SceneRuntime::SyncPhysics()
{
    std::string error;
    const bool synced = SyncPhysics(error);
    if (!synced && !error.empty() && GLog)
        GLog->Warning("Scene physics synchronization failed: %s", error.c_str());
    return synced;
}

bool SceneRuntime::FlushTerrain(bool sync, std::string& error)
{
    auto& terrain = renderer_.Terrain();
    if (!terrain.IsInitialized()) return true;
    uint width = 0, height = 0;
    if (GRenderDevice) GRenderDevice->GetFrameBufferSize(width, height);
    const float aspect = width && height ? static_cast<float>(width) / height : 16.0f / 9.0f;
    auto extracted = ExtractRenderScene(scene_, aspect);
    return terrain.Prepare(extracted, sync, error) && (!sync || terrain.FlushAll(error));
}

void SceneRuntime::BindTerrainPhysics(SceneAgentHooks& hooks)
{
    hooks.onGetTerrainField = [this](NodeId id) { return TerrainField(id); };
    hooks.onPrepareTerrainEdit = [this](TerrainComponent& candidate, const Vector3f& origin,
        std::shared_ptr<const TerrainCpuField>& field, SceneAgentHooks::CommitTerrainEdit& commit,
        std::string& error) {
        return renderer_.Terrain().PrepareEdit(candidate, origin, field, commit, error);
    };
    hooks.onFlushTerrain = [this](bool sync, std::string& error) { return FlushTerrain(sync, error); };
    hooks.onGetPhysicsWorld = [this]() { return physics_->IsInitialized() ? physics_.get() : nullptr; };
    hooks.onSyncPhysics = [this](std::string& error) { return SyncPhysics(error); };
}
} // namespace Aurora
