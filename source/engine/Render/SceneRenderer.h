#pragma once

#include "Render/SceneFrame.h"
#include <filesystem>
#include <memory>

namespace Aurora
{
class SceneDynamicRenderer;
class SceneParticlePass;
class TerrainRenderer;
class TextureGenerator;

struct RendererConfig
{
    bool ground = true;
    bool terrain = true;
    bool hiZ = true;
    bool requireHdr = true;
    bool followEnvironment = true;
    bool customEnvironmentForwardPlus = false; // Host shaders bind ViewLights even with custom HDRI.
    bool useVisualizationCVar = true;
    unsigned shadowSize = 0; // Use r.Shadow.Directional.MapSize unless overridden.
    std::filesystem::path texturePack, particleDensity, oceanDetail;
    std::filesystem::path effectDirectory;
    // A non-empty library selects prebaked surfaces only, without a compute shader pack.
    std::filesystem::path surfaceLibrary;
    std::function<bool(StudioEnvironment&, const ExtractedRenderScene&, std::string&)> buildEnvironment;
    std::function<bool(std::string&)> onTerrainPrepared;
};

// Per scene and render device. Assets and any supplied texture generator must
// outlive the renderer. Window management, GUI, readback and Present stay with
// the host. Reset before closing the render device.
class SceneRenderer
{
public:
    SceneRenderer();
    ~SceneRenderer();
    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    bool Initialize(IShaderAssetLibrary& assets, Scene& scene, std::string& error,
        const RendererConfig& config = {});
    void Reset();
    bool PrepareSkin(SkinnedModel& model, std::string& error);
    bool RayTracingReady() const;
    bool HdrAvailable() const;
    StudioEnvironment& Environment();
    SceneDynamicRenderer& Dynamic();
    TerrainRenderer& Terrain() const;
    SceneParticlePass& Particles();
    void SetTextureGenerator(TextureGenerator* textures);
    void Update(float dt);
    void Update(Scene& scene, float dt);
    FrameResult Render(Scene& scene, const SceneViewRequest& request,
        const SceneSkin* skin = nullptr, const SceneDrawSource* source = nullptr);

private:
    struct State;
    std::unique_ptr<State> state_;
    std::uint64_t nextRequestId_ = 0;
};
} // namespace Aurora
