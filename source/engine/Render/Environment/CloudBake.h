#pragma once

#include "Render/RHI/Renderer.h"
#include "Resource/Texture.h"
#include "Shader/ShaderAsset.h"
#include "tinygltf/json.hpp"
#include <array>
#include <memory>

namespace Aurora
{
struct ExtractedRenderScene;
class ViewTimings;
class PhysicalSky;

void RegisterCloudCVars();

// Static upper-hemisphere cache. Only the visible sky can read this resource.
class CloudBake
{
public:
    void Prepare(IShaderAssetLibrary& assets, const ExtractedRenderScene& scene, PhysicalSky& sky,
        ViewTimings* timing = nullptr);
    Texture* Map() const { return active_ ? map_.get() : nullptr; }
    nlohmann::json Stats() const;

private:
    struct Key
    {
        const void* owner = nullptr;
        std::uint64_t lighting = 0;
        uint32 width = 0, seed = 0, viewSteps = 0, shadowSteps = 0;
        std::array<float, 4> layer{};
        bool operator==(const Key& b) const
        {
            return owner == b.owner && lighting == b.lighting && width == b.width &&
                seed == b.seed && viewSteps == b.viewSteps && shadowSteps == b.shadowSteps &&
                layer == b.layer;
        }
    };
    Key requestedKey_{}, publishedKey_{};
    bool requested_ = false, active_ = false, rebuilt_ = false, supported_ = false;
    std::uint64_t generation_ = 0, count_ = 0, input_ = 0, published_ = 0;
    uint32 noiseSeed_ = 0;
    std::string fallback_;
    std::unique_ptr<GPUShaderObject> noiseShader_, bakeShader_;
    std::unique_ptr<Texture> noise_, map_, candidate_;
    std::unique_ptr<GPUBuffer> noiseParams_, bakeParams_;
};
} // namespace Aurora
