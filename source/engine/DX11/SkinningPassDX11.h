#pragma once

#include "DX11/ShaderAssetsDX11.h"
#include "Render/SkinningRender.h"

#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

class SkinningPassDX11
{
public:
    static constexpr char ShaderId[] = "skinning-linear";

    SkinningPassDX11();
    ~SkinningPassDX11();

    bool Execute(const std::shared_ptr<const ShaderAssetDX11>& shader, SkinnedGeometry& geometry,
        const std::vector<Matrix4f>& boneMatrices, float invRadius, std::string& error);
    void Reset();

private:
    struct Resources;
    std::unique_ptr<Resources> resources_;
};

} // namespace Aurora
