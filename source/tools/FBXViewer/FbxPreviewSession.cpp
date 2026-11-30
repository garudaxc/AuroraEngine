#include "FbxPreviewSession.h"
#include "DX11/ShaderProgramDX11.h"
#include "Scene/TangentSpace.h"

#include "ufbx.h"

#include <cmath>
#include <cstring>
#include <limits>

namespace FbxViewer
{
namespace
{

struct RenderVertex
{
    Vertex geometry;
    Uv materialUv;
    Uv checkerUv;
    VertexColor color;
    Uv normalUv, metallicUv, roughnessUv;
    std::array<float, 4> tangent;
};

static_assert(sizeof(RenderVertex) == 24 * sizeof(float));
constexpr VertexColor MissingColor{0.5f, 0.5f, 0.5f, 1.0f};

std::vector<Aurora::Vector4f> BuildTangents(const PreviewModel& model, const SceneNode& node, const UvSet& uv)
{
    using namespace Aurora;
    std::vector<TangentCorner> corners;
    corners.reserve(uv.corners.size());
    const float invalidUv = std::numeric_limits<float>::quiet_NaN();
    for (size_t i = 0; i < uv.corners.size(); ++i)
    {
        const auto& vertex = model.scene.vertices[model.scene.indices[node.firstIndex + i]];
        const auto position = model.DisplayPosition(vertex);
        const auto coord = uv.corners[i].value_or(Uv{invalidUv, invalidUv});
        corners.push_back({Vector3f(position.data()), Vector3f(vertex.normal.data()), Vector2f(coord.data())});
    }
    auto tangents = ComputeCornerTangents(corners);
    const bool hasImported = uv.tangents.corners.size() == corners.size() && uv.bitangents.corners.size() == corners.size();
    for (size_t i = 0; i + 2 < corners.size(); i += 3)
    {
        const float sign = tangents[i].w;
        if (sign == 0.0f || tangents[i + 1].w != sign || tangents[i + 2].w != sign)
        {
            std::fill_n(tangents.begin() + i, 3, Vector4f::ZERO);
            continue;
        }
        if (hasImported)
        {
            std::array<Vector4f, 3> imported;
            for (size_t j = 0; j < 3; ++j)
                imported[j] = MakeTangent(corners[i + j].normal,
                    Vector3f(uv.tangents.corners[i + j].data()), Vector3f(uv.bitangents.corners[i + j].data()));
            if (imported[0].w != 0.0f && imported[1].w == imported[0].w && imported[2].w == imported[0].w)
                std::copy(imported.begin(), imported.end(), tangents.begin() + i);
        }
    }
    return tangents;
}

std::unique_ptr<Aurora::CGPUGeometryBuffer> UploadGeometry(
    const PreviewModel& model, const std::vector<DrawRange>& ranges,
    Aurora::CVertexFactory& factory, std::string& error)
{
    const auto& scene = model.scene;
    if (scene.indices.empty() || scene.indices.size() > (std::numeric_limits<std::int32_t>::max)() / sizeof(RenderVertex))
    {
        error = "model exceeds the supported DX11 buffer size";
        return {};
    }

    std::vector<RenderVertex> vertices;
    vertices.reserve(scene.indices.size());
    std::map<std::pair<size_t, size_t>, std::vector<Aurora::Vector4f>> tangents;
    for (const auto& range : ranges)
    {
        const auto& node = scene.nodes[range.node];
        const auto* materialUv = range.materialUv ? &node.uvSets[*range.materialUv] : nullptr;
        const auto* checkerUv = model.CheckerUv(range.node);
        const auto copyUv = [&](const TextureUv& resolved, size_t corner) {
            return resolved.index ? node.uvSets[*resolved.index].corners[corner].value_or(Uv{}) : Uv{};
        };
        const std::vector<Aurora::Vector4f>* normalTangents = nullptr;
        if (range.normalUv.index)
        {
            const auto key = std::make_pair(range.node, *range.normalUv.index);
            auto entry = tangents.try_emplace(key);
            if (entry.second)
                entry.first->second = BuildTangents(model, node, node.uvSets[*range.normalUv.index]);
            normalTangents = &entry.first->second;
        }
        for (std::size_t i = range.firstIndex; i < range.firstIndex + range.indexCount; ++i)
        {
            RenderVertex vertex{scene.vertices[scene.indices[i]], {}, {}, MissingColor, {}, {}, {}, {}};
            vertex.geometry.position = model.DisplayPosition(vertex.geometry);
            const auto corner = i - node.firstIndex;
            if (materialUv)
                vertex.materialUv = materialUv->corners[corner].value_or(Uv{});
            if (checkerUv)
                vertex.checkerUv = checkerUv->corners[corner].value_or(Uv{});
            if (!node.vertexColors.empty())
                vertex.color = node.vertexColors[corner].value_or(MissingColor);
            vertex.normalUv = copyUv(range.normalUv, corner);
            vertex.metallicUv = copyUv(range.metallicUv, corner);
            vertex.roughnessUv = copyUv(range.roughnessUv, corner);
            if (normalTangents)
            {
                const auto& tangent = (*normalTangents)[corner];
                vertex.tangent = {tangent.x, tangent.y, tangent.z, tangent.w};
            }
            vertices.push_back(vertex);
        }
    }

    ufbx_vertex_stream stream{vertices.data(), vertices.size(), sizeof(RenderVertex)};
    std::vector<std::uint32_t> indices(vertices.size());
    ufbx_error indexError{};
    const auto vertexCount = ufbx_generate_indices(&stream, 1, indices.data(), indices.size(), nullptr, &indexError);
    if (!vertexCount)
    {
        char message[1024]{};
        ufbx_format_error(message, sizeof(message), &indexError);
        error = message;
        return {};
    }

    using GeometryVertex = Aurora::Vertex;
    Aurora::CGeometry geometry(static_cast<unsigned>(vertexCount), static_cast<unsigned>(indices.size() / 3));
    auto* positions = geometry.AddStream(GeometryVertex::USAGE_POSITION, GeometryVertex::TYPE_FLOAT3);
    auto* normals = geometry.AddStream(GeometryVertex::USAGE_NORMAL, GeometryVertex::TYPE_FLOAT3);
    auto* materialUvs = geometry.AddStream(GeometryVertex::USAGE_TEXCOORD, GeometryVertex::TYPE_FLOAT2);
    auto* checkerUvs = geometry.AddStream(GeometryVertex::USAGE_TEXCOORD, GeometryVertex::TYPE_FLOAT2);
    auto* colors = geometry.AddStream(GeometryVertex::USAGE_COLOR, GeometryVertex::TYPE_FLOAT4);
    auto* normalUvs = geometry.AddStream(GeometryVertex::USAGE_TEXCOORD, GeometryVertex::TYPE_FLOAT2);
    auto* metallicUvs = geometry.AddStream(GeometryVertex::USAGE_TEXCOORD, GeometryVertex::TYPE_FLOAT2);
    auto* roughnessUvs = geometry.AddStream(GeometryVertex::USAGE_TEXCOORD, GeometryVertex::TYPE_FLOAT2);
    auto* vertexTangents = geometry.AddStream(GeometryVertex::USAGE_TANGENT, GeometryVertex::TYPE_FLOAT4);
    for (std::size_t i = 0; i < vertexCount; ++i)
    {
        const auto& vertex = vertices[i];
        std::memcpy(positions + i * sizeof(vertex.geometry.position), vertex.geometry.position.data(), sizeof(vertex.geometry.position));
        std::memcpy(normals + i * sizeof(vertex.geometry.normal), vertex.geometry.normal.data(), sizeof(vertex.geometry.normal));
        std::memcpy(materialUvs + i * sizeof(Uv), vertex.materialUv.data(), sizeof(Uv));
        std::memcpy(checkerUvs + i * sizeof(Uv), vertex.checkerUv.data(), sizeof(Uv));
        std::memcpy(colors + i * sizeof(VertexColor), vertex.color.data(), sizeof(VertexColor));
        std::memcpy(normalUvs + i * sizeof(Uv), vertex.normalUv.data(), sizeof(Uv));
        std::memcpy(metallicUvs + i * sizeof(Uv), vertex.metallicUv.data(), sizeof(Uv));
        std::memcpy(roughnessUvs + i * sizeof(Uv), vertex.roughnessUv.data(), sizeof(Uv));
        std::memcpy(vertexTangents + i * sizeof(VertexColor), vertex.tangent.data(), sizeof(VertexColor));
    }
    auto* indexData = geometry.AddStream(GeometryVertex::USAGE_INDEX, GeometryVertex::TYPE_UINT);
    std::memcpy(indexData, indices.data(), indices.size() * sizeof(indices[0]));

    std::unique_ptr<Aurora::CGPUGeometryBuffer> result(Aurora::CreateShaderGeometryDX11(&geometry, &factory));
    if (!result)
        error = "DX11 mesh upload failed";
    return result;
}

std::unique_ptr<Aurora::Texture> UploadTexture(const TextureImage& image, bool srgb)
{
    Aurora::Texture::Desc desc{};
    desc.nWidth = image.width;
    desc.nHeight = image.height;
    desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = srgb ? Aurora::Surface::FMT_R8G8B8A8_SRGB : Aurora::Surface::FMT_R8G8B8A8;
    return Aurora::GRenderDevice->CreateTexture2D(desc, {image.rgba.data(), image.rgba.size(), desc.nWidth * 4});
}

} // namespace

std::array<float, 3> PreviewModel::DisplayPosition(const Vertex& vertex) const
{
    std::array<float, 3> position{};
    for (std::size_t axis = 0; axis < position.size(); ++axis)
        position[axis] = static_cast<float>((vertex.position[axis] - center[axis]) / radius);
    return position;
}

const UvSet* PreviewModel::CheckerUv(std::size_t node) const
{
    const auto& sets = scene.nodes[node].uvSets;
    return sets.empty() ? nullptr : &sets[checkerNode == node ? checkerSet : 0];
}

const Material* PreviewModel::MaterialFor(const DrawRange& range) const
{
    if (!range.materialSlot)
        return nullptr;
    const auto material = scene.nodes[range.node].materialSlots[*range.materialSlot];
    return material ? &scene.materials[*material] : nullptr;
}

Aurora::Texture* PreviewModel::DataTexture(const TextureReference& reference, const TextureUv& uv) const
{
    return uv.index && reference.image ? dataTextures[*reference.image].get() : nullptr;
}

PreviewSession::PreviewSession()
{
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_POSITION, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_NORMAL, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT2, Aurora::Vertex::USAGE_TEXCOORD, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT2, Aurora::Vertex::USAGE_TEXCOORD, 1});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT4, Aurora::Vertex::USAGE_COLOR, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT2, Aurora::Vertex::USAGE_TEXCOORD, 2});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT2, Aurora::Vertex::USAGE_TEXCOORD, 3});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT2, Aurora::Vertex::USAGE_TEXCOORD, 4});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT4, Aurora::Vertex::USAGE_TANGENT, 0});
    vertexFactory_.mStride = sizeof(RenderVertex);
}

bool PreviewSession::OpenModel(const std::filesystem::path& path, std::string& error)
{
    try
    {
        auto scene = LoadFbx(path, error);
        return scene && ReplaceModel(path, std::move(*scene), error);
    }
    catch (const std::exception& failure)
    {
        error = failure.what();
        return false;
    }
}

bool PreviewSession::ReplaceModel(const std::filesystem::path& path, Scene scene, std::string& error)
{
    auto next = std::make_unique<PreviewModel>();
    next->path = path;
    next->scene = std::move(scene);
    const auto size = BoundsSize(next->scene.boundsMin, next->scene.boundsMax);
    for (std::size_t axis = 0; axis < size.size(); ++axis)
        next->center[axis] = (next->scene.boundsMin[axis] - next->scene.vertexOrigin[axis]) + size[axis] * 0.5;
    next->radius = std::hypot(size[0] * 0.5, size[1] * 0.5, size[2] * 0.5);
    if (next->radius <= 0.0 || !std::isfinite(next->radius))
    {
        error = "model bounds have no usable extent";
        return false;
    }
    next->geometry = UploadGeometry(*next, next->scene.ranges, vertexFactory_, error);
    if (!next->geometry)
        return false;
    next->textures.resize(next->scene.images.size());
    next->dataTextures.resize(next->scene.images.size());
    std::vector<bool> colorImages(next->scene.images.size()), dataImages(next->scene.images.size());
    for (const auto& material : next->scene.materials)
    {
        if (material.texture.image)
            colorImages[*material.texture.image] = true;
        for (const auto* map : {&material.normalMap, &material.metallic.texture, &material.roughness.texture})
        {
            if (map->image)
                dataImages[*map->image] = true;
        }
    }
    for (size_t i = 0; i < next->scene.images.size(); ++i)
    {
        const auto& image = next->scene.images[i];
        if (colorImages[i])
            next->textures[i] = UploadTexture(image, true);
        if (dataImages[i])
            next->dataTextures[i] = UploadTexture(image, false);
    }
    for (auto& material : next->scene.materials)
    {
        auto& texture = material.texture;
        if (texture.image && !next->textures[*texture.image])
        {
            texture.image.reset();
            texture.status = "upload_failed";
        }
        for (auto* map : {&material.normalMap, &material.metallic.texture, &material.roughness.texture})
        {
            if (map->image && !next->dataTextures[*map->image])
            {
                map->image.reset();
                map->status = "upload_failed";
            }
        }
    }
    next->scene.images.clear();
    const auto& nodes = next->scene.nodes;
    next->children.resize(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i)
        next->nodeIndices.emplace(nodes[i].id, i);
    for (std::size_t i = 0; i < nodes.size(); ++i)
    {
        if (nodes[i].parent)
            next->children[next->nodeIndices.at(*nodes[i].parent)].push_back(i);
        else
            next->roots.push_back(i);
    }

    importedMaterialCount_ = next->scene.materials.size();
    importedTextureCount_ = next->textures.size();
    model_ = std::move(next);
    selectedNode.reset();
    orbit = {};
    error.clear();
    return true;
}

bool PreviewSession::SetMaterialTexture(std::size_t nodeIndex, std::size_t slot, MaterialMap map,
                                       const std::filesystem::path& path, std::string& error)
{
    if (!model_ || nodeIndex >= model_->scene.nodes.size())
    {
        error = "Select a mesh with a material slot.";
        return false;
    }
    auto& model = *model_;
    auto& node = model.scene.nodes[nodeIndex];
    if (slot >= node.materialSlots.size() || !node.materialSlots[slot])
    {
        error = "This slot has no material.";
        return false;
    }

    try
    {
        TextureImage image;
        const std::string_view status = DecodeImage(path, image);
        if (status != "ready")
        {
            error = "Could not load texture (" + std::string(status) + ").";
            return false;
        }
        const bool srgb = map == MaterialMap::BaseColor;
        auto uploaded = UploadTexture(image, srgb);
        if (!uploaded)
        {
            error = "DX11 texture upload failed.";
            return false;
        }

        auto& materialIndex = *node.materialSlots[slot];
        Material material = model.scene.materials[materialIndex];
        TextureReference* reference = nullptr;
        switch (map)
        {
        case MaterialMap::BaseColor: reference = &material.texture; break;
        case MaterialMap::Normal: reference = &material.normalMap; break;
        case MaterialMap::Metallic: reference = &material.metallic.texture; break;
        case MaterialMap::Roughness:
            reference = &material.roughness.texture;
            material.roughness.invertTexture = false;
            break;
        }

        const bool replacing = reference->image && *reference->image >= importedTextureCount_;
        const auto imageIndex = replacing ? *reference->image : model.textures.size();
        *reference = TextureReference{path.filename().u8string(), reference->uvSet, {}, path, imageIndex, "ready"};

        auto ranges = model.scene.ranges;
        bool changedUv = false;
        auto range = std::lower_bound(ranges.begin(), ranges.end(), nodeIndex,
            [](const DrawRange& candidate, std::size_t index) { return candidate.node < index; });
        for (; range != ranges.end() && range->node == nodeIndex; ++range)
        {
            if (range->materialSlot != slot)
                continue;
            const auto previous = *range;
            ResolveMaterialUv(node, material, *range);
            changedUv |= previous.materialUv != range->materialUv || previous.normalUv.index != range->normalUv.index ||
                previous.metallicUv.index != range->metallicUv.index || previous.roughnessUv.index != range->roughnessUv.index;
        }

        std::unique_ptr<Aurora::CGPUGeometryBuffer> geometry;
        if (changedUv)
        {
            geometry = UploadGeometry(model, ranges, vertexFactory_, error);
            if (!geometry)
                return false;
        }

        // Copy the FBX material on first edit, since other slots or instances can share it.
        if (!replacing)
        {
            model.textures.reserve(imageIndex + 1);
            model.dataTextures.reserve(imageIndex + 1);
        }
        if (materialIndex < importedMaterialCount_)
        {
            model.scene.materials.push_back(std::move(material));
            materialIndex = model.scene.materials.size() - 1;
        }
        else
            model.scene.materials[materialIndex] = std::move(material);

        if (!replacing)
        {
            model.textures.emplace_back();
            model.dataTextures.emplace_back();
        }
        (srgb ? model.textures : model.dataTextures)[imageIndex] = std::move(uploaded);
        model.scene.ranges = std::move(ranges);
        if (geometry)
            model.geometry = std::move(geometry);
        error.clear();
        return true;
    }
    catch (const std::exception& failure)
    {
        error = failure.what();
        return false;
    }
}

bool PreviewSession::SetCheckerUv(std::optional<std::size_t> node, std::size_t set, std::string& error)
{
    if (!model_)
        return true;
    if (set != 0 && (!node || *node >= model_->scene.nodes.size() || set >= model_->scene.nodes[*node].uvSets.size()))
    {
        error = "selected checker UV set is unavailable";
        return false;
    }
    if (set == 0)
        node.reset(); // Every instance already uses its first set by default.
    if (model_->checkerNode == node && model_->checkerSet == set)
        return true;

    const auto previousNode = model_->checkerNode;
    const auto previousSet = model_->checkerSet;
    model_->checkerNode = node;
    model_->checkerSet = set;
    std::unique_ptr<Aurora::CGPUGeometryBuffer> geometry;
    try
    {
        geometry = UploadGeometry(*model_, model_->scene.ranges, vertexFactory_, error);
    }
    catch (const std::exception& failure)
    {
        error = failure.what();
    }
    if (!geometry)
    {
        model_->checkerNode = previousNode;
        model_->checkerSet = previousSet;
        return false;
    }
    model_->geometry = std::move(geometry);
    error.clear();
    return true;
}

void PreviewSession::Clear()
{
    model_.reset();
    selectedNode.reset();
}

} // namespace FbxViewer
