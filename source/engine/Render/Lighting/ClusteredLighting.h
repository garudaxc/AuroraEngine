#pragma once

#include "Render/Lighting/LightRig.h"
#include "Math/Matrix.h"
#include "Scene/SceneTypes.h"

#include <memory>
#include <string>
#include <vector>

namespace Aurora
{
class Scene;
class IShaderAssetLibrary;
class PostProcessComponent;
struct ExtractedCamera;
struct ExtractedRenderScene;
struct ViewLights;

// The CPU and both shader stages use positive view depth and the exact viewport.
struct ClusterGrid
{
    unsigned width = 0, height = 0, columns = 0, rows = 0, slices = 0;
    unsigned tile = 0, words = 0;
    float nearZ = 0, logScale = 0, invProjX = 0, invProjY = 0;
    bool Configure(const ExtractedCamera& camera, unsigned w, unsigned h, bool low);
    void FitLightDepth(const ExtractedCamera& camera, const ViewLights& lights);
    // Point/spot cluster input. View Z is positive, unlike the camera view matrix.
    static void TransformLight(const ExtractedCamera& camera, const AnalyticLight& light,
        Vector4f& sphere, Vector4f& axisAndPeak);
    unsigned Slice(float depth) const;
    void Bounds(unsigned x, unsigned y, unsigned z, Vector3f& lo, Vector3f& hi) const;
};

struct ViewLight
{
    NodeId id = InvalidNodeId;
    AnalyticLight light;
    int priority = 0;
    bool castsShadow = false;
    bool visible = true;
    std::uint32_t distanceBin = 0;
    int slot = -1;
    int shadowTile = -1;
    Matrix4f worldToShadow = Matrix4f::IDENTITY;
};

// Borrowed from the strand renderer for this view. The projection is fitted
// to the groom independently of the opaque shadow atlas.
struct HairShadowMap
{
    Texture* depth = nullptr;
    Texture* transmission = nullptr;
    Vector4f x{0,0,0,0}, y{0,0,0,0}, w{0,0,0,0};
    Vector4f params{0,0,0,0}; // local slot + 1, inverse size, radius (m) * focal length in UV, strength
};

struct ViewLights
{
    std::vector<ViewLight> candidates;
    NodeId sunId = InvalidNodeId;
    bool modern = false, requested = false, supported = false, active = false;
    bool low = false, invalidSun = false, hasLocalBox = false;
    bool pretransformed = false, reused = false;
    unsigned visibleLocal = 0, localCount = 0, directionalCount = 0, localShadows = 0;
    unsigned localCapacity = 256, maxLightsPerTile = 0;
    int maxClusterLights = -1;
    std::string fallback;
    ClusterGrid grid;
    Texture* table = nullptr;
    Texture* masks = nullptr;
    Texture* localAtlas = nullptr;
    HairShadowMap hairShadows[2]{};
    unsigned shadowTiles = 0, shadowColumns = 0, tileSize = 0;
    Vector3f forward = Vector3f::UNIT_Y;
    unsigned Capacity() const { return localCapacity; }
    bool PointSpotOnly() const { return localCount && !hasLocalBox && !localAtlas && !shadowTiles; }
    bool CanUseCompactIterator() const
    {
        return active && PointSpotOnly() && grid.words == 2 && Capacity() > 16;
    }
    bool UseCompactPass() const;
    static Vector4f Receiver(unsigned mask, bool receiveShadow)
    {
        return {float((~mask) & 0xffffu), receiveShadow ? 1.0f : 0.0f, 0.0f, 0.0f};
    }
    bool Bind(const ShaderProgram& program, ShaderProgram::Parameters& view,
        ShaderProgram::Parameters& material, const LightRig& directions,
        unsigned mask = 0xffff, bool receiveShadow = true) const;
};

void RegisterForwardPlusCVars();
void ResolveViewLights(const Scene& scene, ExtractedRenderScene& frame,
    const PostProcessComponent& post, bool eligible);

class ClusteredLighting
{
public:
    ClusteredLighting();
    ~ClusteredLighting();
    void Build(IShaderAssetLibrary& assets, ExtractedRenderScene& frame, unsigned width,
        unsigned height, bool hdr, bool exact);
    bool Export(std::vector<std::uint8_t>& rgba, unsigned& width, unsigned& height,
        float& minCount, float& maxCount, std::string& error) const;
private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace Aurora
