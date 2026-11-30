#pragma once

#include "FbxScene.h"

#include "Core/stdheader.h"
#include "Render/Renderer.h"

#include <memory>
#include <unordered_map>

namespace FbxViewer
{

struct PreviewOrbit
{
    float azimuth = -0.9f;
    float elevation = 0.55f;
    float zoom = 1.0f;
};

enum class MaterialMap { BaseColor, Normal, Metallic, Roughness };

struct PreviewModel
{
    std::filesystem::path path;
    Scene scene;
    std::unique_ptr<Aurora::CGPUGeometryBuffer> geometry;
    std::vector<std::unique_ptr<Aurora::Texture>> textures;
    std::vector<std::unique_ptr<Aurora::Texture>> dataTextures;
    std::optional<std::size_t> checkerNode;
    std::size_t checkerSet = 0;
    std::unordered_map<std::uint32_t, std::size_t> nodeIndices;
    std::vector<std::vector<std::size_t>> children;
    std::vector<std::size_t> roots;
    std::array<double, 3> center{};
    double radius = 0.0;

    std::array<float, 3> DisplayPosition(const Vertex& vertex) const;
    const UvSet* CheckerUv(std::size_t node) const;
    const Material* MaterialFor(const DrawRange& range) const;
    Aurora::Texture* DataTexture(const TextureReference& reference, const TextureUv& uv) const;
};

class PreviewSession
{
public:
    PreviewSession();
    bool OpenModel(const std::filesystem::path& path, std::string& error);
    bool ReplaceModel(const std::filesystem::path& path, Scene scene, std::string& error);
    bool SetMaterialTexture(std::size_t node, std::size_t slot, MaterialMap map,
                            const std::filesystem::path& path, std::string& error);
    bool SetCheckerUv(std::optional<std::size_t> node, std::size_t set, std::string& error);
    void Clear();

    const PreviewModel* Model() const { return model_.get(); }
    Aurora::CVertexFactory& VertexFactory() { return vertexFactory_; }

    PreviewOrbit orbit;
    std::optional<std::uint32_t> selectedNode;

private:
    Aurora::CVertexFactory vertexFactory_;
    std::unique_ptr<PreviewModel> model_;
    std::size_t importedMaterialCount_ = 0;
    std::size_t importedTextureCount_ = 0;
};

} // namespace FbxViewer
