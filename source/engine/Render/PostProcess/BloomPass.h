#pragma once

#include "Math/Vector.h"
#include "Shader/ShaderAsset.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Aurora
{
class RenderTarget;
class Texture;

struct BloomSettings
{
    bool enabled = true;
    float threshold = 1.0f;
    float softKnee = 0.5f;
    float intensity = 0.25f;
    float scatter = 0.68f;
    float filterRadius = 1.0f;
    float clampMax = 64.0f;
    bool karisAverage = true;
    unsigned maxMipCount = 6;
    Vector3f tint{1.0f, 1.0f, 1.0f};

    bool IsActive() const;
    BloomSettings Sanitized() const;
};

class BloomPass
{
public:
    struct Viewport
    {
        unsigned x = 0;
        unsigned y = 0;
        unsigned width = 0;
        unsigned height = 0;
    };

    static constexpr char PrefilterShaderId[] = "bloom-prefilter";
    static constexpr char ComputePrefilterShaderId[] = "bloom-prefilter-compute";
    static constexpr char FinalUpsampleShaderId[] = "bloom-upsample-final";
    static constexpr char DownsampleShaderId[] = "bloom-downsample";
    static constexpr char UpsampleShaderId[] = "bloom-upsample";
    static constexpr unsigned MaxPyramidMips = 8;

    static std::vector<std::pair<unsigned, unsigned>> ComputeMipSizes(
        unsigned viewportWidth, unsigned viewportHeight, unsigned maxMipCount);

    BloomPass();
    ~BloomPass();
    bool Create(IShaderAssetLibrary& assets, std::string& error);
    void Reset();
    explicit operator bool() const { return resources_ != nullptr; }

    // Full, even-sized views with at least two mips can share prefilter taps in
    // compute. Unsupported devices, shader packs and pass contexts use pixels.
    RenderTarget* Execute(Texture& sceneColor, const Viewport& viewport, float exposureEv,
        const BloomSettings& settings, std::string& error);

private:
    struct Resources;
    std::unique_ptr<Resources> resources_;
};

} // namespace Aurora
