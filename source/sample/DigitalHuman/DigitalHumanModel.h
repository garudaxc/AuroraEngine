#pragma once

#include "DigitalHumanProfile.h"
#include "Render/Renderer.h"
#include "Render/ShadowRender.h"
#include "Resource/GltfStaticScene.h"
#include "Resource/Texture.h"
#include "Scene/AABB.h"
#include "Scene/CGeometry.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace DigitalHuman
{

struct DigitalHumanMaterialGpu
{
    std::string name;
    MaterialRole role = MaterialRole::Skin;
    MaterialProfileEntry params;

    Aurora::Texture* base = nullptr;
    Aurora::Texture* normal = nullptr;
    Aurora::Texture* roughness = nullptr;
    Aurora::Texture* ao = nullptr;
    Aurora::Texture* detailNormal = nullptr;
    Aurora::Texture* thickness = nullptr;
    Aurora::Texture* cavity = nullptr;
    Aurora::Texture* irisHeight = nullptr;
    Aurora::Texture* eyelidAo = nullptr;
    Aurora::Texture* hairData0 = nullptr;
    Aurora::Texture* hairFlow = nullptr;
};

struct DigitalHumanDrawItem
{
    std::string name;
    std::uint32_t firstIndex = 0;
    std::uint32_t indexCount = 0;
    int materialIndex = 0;
    Aurora::AABB bounds;
};

class DigitalHumanModel
{
public:
    bool Load(const std::filesystem::path& pathOrProfile, std::string& error);
    void Reset();

    bool IsLoaded() const { return geometryBuffer_ != nullptr; }
    const std::string& Name() const { return name_; }
    const std::filesystem::path& EnvironmentHdrPath() const { return environmentHdrPath_; }
    const Aurora::AABB& Bounds() const { return bounds_; }

    Aurora::RenderOperator MakeDrawOp(const DigitalHumanDrawItem& item) const;
    const DigitalHumanMaterialGpu& GetMaterial(int index) const;
    std::vector<Aurora::ShadowCasterDraw> BuildShadowCasters() const;

    const std::vector<DigitalHumanDrawItem>& SkinDraws() const { return skinDraws_; }
    const std::vector<DigitalHumanDrawItem>& OralDraws() const { return oralDraws_; }
    const std::vector<DigitalHumanDrawItem>& EyeInnerDraws() const { return eyeInnerDraws_; }
    const std::vector<DigitalHumanDrawItem>& EyeCorneaDraws() const { return eyeCorneaDraws_; }
    const std::vector<DigitalHumanDrawItem>& EyeWetnessDraws() const { return eyeWetnessDraws_; }
    const std::vector<DigitalHumanDrawItem>& HairCoreDraws() const { return hairCoreDraws_; }
    const std::vector<DigitalHumanDrawItem>& HairFringeDraws() const { return hairFringeDraws_; }
    const std::vector<DigitalHumanDrawItem>& LashesDraws() const { return lashesDraws_; }

    std::size_t TotalTriangles() const { return totalIndices_ / 3; }

private:
    Aurora::Texture* LoadTextureCached(const std::filesystem::path& path, bool srgb, std::string& error);

    std::string name_;
    std::filesystem::path environmentHdrPath_;
    Aurora::AABB bounds_;
    std::size_t totalIndices_ = 0;

    Aurora::CVertexFactory vertexFactory_;
    std::unique_ptr<Aurora::CGPUGeometryBuffer> geometryBuffer_;

    std::vector<std::unique_ptr<Aurora::Texture>> ownedTextures_;
    std::unordered_map<std::string, Aurora::Texture*> textureCache_;

    std::unique_ptr<Aurora::Texture> defaultWhite_;
    std::unique_ptr<Aurora::Texture> defaultMidGray_;
    std::unique_ptr<Aurora::Texture> defaultFlatNormal_;
    std::unique_ptr<Aurora::Texture> defaultHairFlow_;
    std::unique_ptr<Aurora::Texture> defaultHairData0_;

    std::vector<DigitalHumanMaterialGpu> materials_;
    DigitalHumanMaterialGpu fallbackMaterial_;

    std::vector<DigitalHumanDrawItem> skinDraws_;
    std::vector<DigitalHumanDrawItem> oralDraws_;
    std::vector<DigitalHumanDrawItem> eyeInnerDraws_;
    std::vector<DigitalHumanDrawItem> eyeCorneaDraws_;
    std::vector<DigitalHumanDrawItem> eyeWetnessDraws_;
    std::vector<DigitalHumanDrawItem> hairCoreDraws_;
    std::vector<DigitalHumanDrawItem> hairFringeDraws_;
    std::vector<DigitalHumanDrawItem> lashesDraws_;
};

} // namespace DigitalHuman
