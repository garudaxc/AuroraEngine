#include "FbxPreviewSession.h"
#include "DX11/ShaderProgramDX11.h"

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
};

static_assert(sizeof(RenderVertex) == 14 * sizeof(float));
constexpr VertexColor MissingColor{0.5f, 0.5f, 0.5f, 1.0f};

std::unique_ptr<Aurora::CGPUGeometryBuffer> UploadGeometry(
    const PreviewModel& model, Aurora::CVertexFactory& factory, std::string& error)
{
    const auto& scene = model.scene;
    if (scene.indices.empty() || scene.indices.size() > (std::numeric_limits<std::int32_t>::max)() / sizeof(RenderVertex))
    {
        error = "model exceeds the supported DX11 buffer size";
        return {};
    }

    std::vector<RenderVertex> vertices;
    vertices.reserve(scene.indices.size());
    for (const auto& range : scene.ranges)
    {
        const auto& node = scene.nodes[range.node];
        const auto* materialUv = range.materialUv ? &node.uvSets[*range.materialUv] : nullptr;
        const auto* checkerUv = model.CheckerUv(range.node);
        for (std::size_t i = range.firstIndex; i < range.firstIndex + range.indexCount; ++i)
        {
            RenderVertex vertex{scene.vertices[scene.indices[i]], {}, {}, MissingColor};
            vertex.geometry.position = model.DisplayPosition(vertex.geometry);
            const auto corner = i - node.firstIndex;
            if (materialUv)
                vertex.materialUv = materialUv->corners[corner].value_or(Uv{});
            if (checkerUv)
                vertex.checkerUv = checkerUv->corners[corner].value_or(Uv{});
            if (!node.vertexColors.empty())
                vertex.color = node.vertexColors[corner].value_or(MissingColor);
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
    for (std::size_t i = 0; i < vertexCount; ++i)
    {
        const auto& vertex = vertices[i];
        std::memcpy(positions + i * sizeof(vertex.geometry.position), vertex.geometry.position.data(), sizeof(vertex.geometry.position));
        std::memcpy(normals + i * sizeof(vertex.geometry.normal), vertex.geometry.normal.data(), sizeof(vertex.geometry.normal));
        std::memcpy(materialUvs + i * sizeof(Uv), vertex.materialUv.data(), sizeof(Uv));
        std::memcpy(checkerUvs + i * sizeof(Uv), vertex.checkerUv.data(), sizeof(Uv));
        std::memcpy(colors + i * sizeof(VertexColor), vertex.color.data(), sizeof(VertexColor));
    }
    auto* indexData = geometry.AddStream(GeometryVertex::USAGE_INDEX, GeometryVertex::TYPE_UINT);
    std::memcpy(indexData, indices.data(), indices.size() * sizeof(indices[0]));

    std::unique_ptr<Aurora::CGPUGeometryBuffer> result(Aurora::CreateShaderGeometryDX11(&geometry, &factory));
    if (!result)
        error = "DX11 mesh upload failed";
    return result;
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

PreviewSession::PreviewSession()
{
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_POSITION, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_NORMAL, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT2, Aurora::Vertex::USAGE_TEXCOORD, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT2, Aurora::Vertex::USAGE_TEXCOORD, 1});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT4, Aurora::Vertex::USAGE_COLOR, 0});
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
    next->geometry = UploadGeometry(*next, vertexFactory_, error);
    if (!next->geometry)
        return false;
    next->textures.reserve(next->scene.images.size());
    for (const auto& image : next->scene.images)
    {
        Aurora::Texture::Desc desc{};
        desc.nWidth = image.width;
        desc.nHeight = image.height;
        desc.nDepth = desc.nMipLevels = 1;
        desc.nFormat = Aurora::Surface::FMT_R8G8B8A8_SRGB;
        const Aurora::Texture::InitialData pixels{image.rgba.data(), image.rgba.size(), desc.nWidth * 4};
        next->textures.push_back(Aurora::GRenderDevice->CreateTexture2D(desc, pixels));
    }
    for (auto& material : next->scene.materials)
    {
        auto& texture = material.texture;
        if (texture.image && !next->textures[*texture.image])
        {
            texture.image.reset();
            texture.status = "upload_failed";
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

    model_ = std::move(next);
    selectedNode.reset();
    orbit = {};
    error.clear();
    return true;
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
        geometry = UploadGeometry(*model_, vertexFactory_, error);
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
