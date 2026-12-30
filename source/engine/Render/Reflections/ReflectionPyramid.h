#pragma once

#include "Render/RHI/Renderer.h"
#include "Resource/Texture.h"

#include <memory>
#include <string>

namespace Aurora
{
class IShaderAssetLibrary;

// A detached snapshot for one view. Mip zero is a full-resolution copy.
// Coarser levels store area-averaged linear RGBA and nearest depth (standard Z).
class ReflectionPyramid
{
public:
    static constexpr char ShaderId[] = "ssr-pyramid";
    bool Prepare(IShaderAssetLibrary& assets, RenderTarget* color, RenderTarget* depth, std::string& error);
    Texture* Color() const { return ready_ ? color_.get() : nullptr; }
    Texture* Depth() const { return ready_ ? depth_.get() : nullptr; }
    void Reset();

private:
    bool ready_ = false;
    uint64 generation_ = 0;
    std::unique_ptr<GPUShaderObject> shader_;
    std::unique_ptr<Texture> color_, depth_;
};
} // namespace Aurora
