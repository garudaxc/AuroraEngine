#pragma once

#include "Shader/ShaderAsset.h"
#include "Render/SkinningRender.h"

#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

class SkinningPass
{
public:
    static constexpr char ShaderId[] = "skinning-linear";

    SkinningPass();
    ~SkinningPass();

    bool Execute(const std::shared_ptr<const ShaderAsset>& shader, SkinnedGeometry& geometry,
        const std::vector<Matrix4f>& boneMatrices, float invRadius, std::string& error);
    void Reset();

private:
    struct Resources;
    std::unique_ptr<Resources> resources_;
};

} // namespace Aurora
