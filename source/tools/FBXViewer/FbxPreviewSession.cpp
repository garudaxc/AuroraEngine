#include "FbxPreviewSession.h"

#include <cmath>
#include <cstring>

namespace FbxViewer
{

PreviewSession::PreviewSession()
{
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_POSITION, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_NORMAL, 0});
    vertexFactory_.mStride = 6 * sizeof(float);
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
    std::array<double, 3> center{};
    std::array<double, 3> halfExtent{};
    for (std::size_t axis = 0; axis < center.size(); ++axis)
    {
        halfExtent[axis] = (scene.boundsMax[axis] - scene.boundsMin[axis]) * 0.5;
        center[axis] = (scene.boundsMin[axis] - scene.vertexOrigin[axis]) + halfExtent[axis];
    }
    const double radius = std::hypot(halfExtent[0], halfExtent[1], halfExtent[2]);
    if (radius <= 0.0)
    {
        error = "model bounds have no extent";
        return false;
    }

    using GeometryVertex = Aurora::Vertex;
    Aurora::CGeometry geometry(static_cast<unsigned>(scene.vertices.size()), static_cast<unsigned>(scene.indices.size() / 3));
    auto* positions = geometry.AddStream(GeometryVertex::USAGE_POSITION, GeometryVertex::TYPE_FLOAT3);
    auto* normals = geometry.AddStream(GeometryVertex::USAGE_NORMAL, GeometryVertex::TYPE_FLOAT3);
    for (std::size_t i = 0; i < scene.vertices.size(); ++i)
    {
        std::array<float, 3> position{};
        for (std::size_t axis = 0; axis < position.size(); ++axis)
            position[axis] = static_cast<float>((scene.vertices[i].position[axis] - center[axis]) / radius);
        std::memcpy(positions + i * sizeof(position), position.data(), sizeof(position));
        std::memcpy(normals + i * sizeof(position), scene.vertices[i].normal.data(), sizeof(position));
    }
    auto* indices = geometry.AddStream(GeometryVertex::USAGE_INDEX, GeometryVertex::TYPE_UINT);
    std::memcpy(indices, scene.indices.data(), scene.indices.size() * sizeof(scene.indices[0]));

    auto next = std::make_unique<PreviewModel>();
    next->geometry.reset(Aurora::GRenderDevice->CreateGeometryBuffer(&geometry, &vertexFactory_));
    if (!next->geometry)
    {
        error = "DX11 mesh upload failed";
        return false;
    }
    next->path = path;
    next->scene = std::move(scene);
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

void PreviewSession::Clear()
{
    model_.reset();
    selectedNode.reset();
}

} // namespace FbxViewer
