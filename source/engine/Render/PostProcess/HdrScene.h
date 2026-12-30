#pragma once

#include "Shader/ShaderAsset.h"
#include "Math/Matrix.h"
#include "Render/PostProcess/BloomPass.h"
#include "Render/PostProcess/ImageSettings.h"
#include "Render/Diagnostics/RenderVisualization.h"

#include <functional>
#include <memory>
#include <string>

namespace Aurora
{
class PhysicalSky;
class RenderTarget;
class Texture;

// Runs once per HDR draw, including a replay after an unsuccessful FXAA resolve.
// prepare may sample both targets. draw resumes them with their contents intact
// and must use separate snapshots if it needs to sample the opaque scene.
struct HdrOpaqueExtension
{
    std::function<bool(RenderTarget* color, RenderTarget* depth, std::string&)> prepare;
    std::function<bool(std::string&)> draw;
};

class HdrScene
{
public:
    static constexpr char SkyShaderId[] = "studio-sky";
    static constexpr char TonemapShaderId[] = "tonemap";
    static constexpr char ImageResolveShaderId[] = "image-resolve";

    HdrScene();
    ~HdrScene();
    // Keep the sky texture alive while this pass is in use.
    bool Create(IShaderAssetLibrary& assets, Texture& sky, std::string& error);
    bool Create(IShaderAssetLibrary& assets, Texture* sky, std::string& error);
    void Reset();
    explicit operator bool() const { return resources_ != nullptr; }

    // Runs after the opaque extension and transparent draws, before image resolve and bloom.
    using Composite = std::function<bool(RenderTarget&, RenderTarget&, std::string&)>;

    // Uses the active viewport and a single-sample UNORM output without hardware sRGB encoding.
    // Width and height cover the full output and depth buffer. The caller clears depth before drawing.
    // The opaque callback writes linear RGB and alpha 1. Uncovered pixels retain the output color
    // unless bloom halo spills outside the silhouette. Exposure is specified in EV from -8 to +8.
    bool Draw(unsigned width, unsigned height, const Matrix4f* clipToSky, float exposureEv,
        const std::function<void()>& drawOpaque, std::string& error);
    bool Draw(unsigned width, unsigned height, const Matrix4f* clipToSky, float exposureEv,
        const BloomSettings& bloom, const std::function<void()>& drawOpaque, std::string& error);
    bool Draw(unsigned width, unsigned height, const Matrix4f* clipToSky, float exposureEv,
        const BloomSettings& bloom, RenderVisualizationMode visualization,
        const std::function<void()>& drawOpaque, std::string& error,
        RenderTarget* externalDepth = nullptr, PhysicalSky* sky = nullptr,
        const ImageSettings& image = {}, const Matrix4f& projection = Matrix4f::IDENTITY,
        const HdrOpaqueExtension* extension = nullptr, const Composite& composite = {},
        bool fractionalCoverage = false);

    // Borrowed until the next Draw/Reset. Excludes alpha-blended surfaces with depth writes off.
    RenderTarget* ImageDepth() const;

private:
    struct Resources;
    std::unique_ptr<Resources> resources_;
};

} // namespace Aurora
