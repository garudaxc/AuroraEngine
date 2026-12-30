#pragma once

#include <functional>
#include <memory>
#include <string>

namespace Aurora
{
class Color;
class IShaderAssetLibrary;

class PostProcess
{
public:
    struct Viewport
    {
        unsigned x, y, width, height;
    };

    static constexpr char FxaaShaderId[] = "fxaa";

    PostProcess();
    ~PostProcess();
    bool Create(IShaderAssetLibrary& assets, std::string& error);
    void Reset();
    explicit operator bool() const { return resources_ != nullptr; }

    // The active output is single-sample UNORM with the supplied viewport and freshly cleared depth.
    // Draw the display-encoded scene, then apply FXAA to the active output. UI is drawn by the caller.
    // If this returns false, the caller can render the scene directly with the original output and depth.
    bool TryDrawFxaa(unsigned width, unsigned height, const Viewport& viewport, const Color& clearColor,
        const std::function<void()>& drawScene, std::string& error);

private:
    struct Resources;
    std::unique_ptr<Resources> resources_;
};

} // namespace Aurora
