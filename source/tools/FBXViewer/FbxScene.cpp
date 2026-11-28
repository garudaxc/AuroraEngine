#include "FbxScene.h"

#include "ufbx.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <unordered_set>

namespace FbxViewer
{
namespace
{

std::string FormatError(const ufbx_error& error)
{
    char message[1024]{};
    ufbx_format_error(message, sizeof(message), &error);
    return message;
}

} // namespace

std::optional<Scene> LoadFbx(const std::filesystem::path& path, std::string& error)
{
    ufbx_load_opts options{};
    options.file_format = UFBX_FILE_FORMAT_FBX;
    options.generate_missing_normals = true;
    options.ignore_animation = true;
    options.ignore_embedded = true;
    options.target_axes = ufbx_axes_right_handed_z_up;
    options.target_unit_meters = 1.0;
    ufbx_error loadError{};
    // ufbx converts its UTF-8 filename to a wide path on Windows.
    const auto utf8Path = path.u8string();
    const std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> source(
        ufbx_load_file(utf8Path.c_str(), &options, &loadError), &ufbx_free_scene);
    if (!source)
    {
        error = FormatError(loadError);
        return std::nullopt;
    }

    Scene scene;
    const double inf = std::numeric_limits<double>::infinity();
    scene.boundsMin.fill(inf);
    scene.boundsMax.fill(-inf);

    std::unordered_set<const ufbx_mesh*> meshes;
    std::vector<std::uint32_t> triangles;
    for (const ufbx_node* node : source->nodes)
    {
        if (node->is_root)
            continue;

        const ufbx_mesh* mesh = node->mesh;
        SceneNode& record = scene.nodes.emplace_back();
        record.id = node->typed_id;
        if (node->parent && !node->parent->is_root)
            record.parent = node->parent->typed_id;
        record.name.assign(node->name.data, node->name.length);
        if (mesh)
        {
            record.meshId = mesh->typed_id;
            record.meshName.assign(mesh->name.data, mesh->name.length);
        }
        if (!mesh || mesh->num_triangles == 0)
            continue;

        const auto& transform = node->geometry_to_world;
        const bool mirrored = ufbx_matrix_determinant(&transform) < 0.0;
        const ufbx_matrix normalTransform = ufbx_matrix_for_normals(&transform);
        triangles.resize(mesh->max_face_triangles * 3);
        const auto start = scene.vertices.size();
        constexpr auto maxCorners = std::numeric_limits<std::int32_t>::max() / sizeof(Vertex);
        for (const ufbx_face face : mesh->faces)
        {
            if (face.num_indices < 3)
                continue;

            const auto triangleCount = ufbx_triangulate_face(triangles.data(), triangles.size(), mesh, face);
            const std::size_t cornerCount = static_cast<std::size_t>(triangleCount) * 3;
            if (cornerCount > maxCorners - scene.vertices.size())
            {
                error = "model exceeds the supported DX11 buffer size";
                return std::nullopt;
            }

            for (std::size_t i = 0; i < cornerCount; i += 3)
            {
                if (mirrored)
                    std::swap(triangles[i + 1], triangles[i + 2]);

                for (std::size_t j = i; j < i + 3; ++j)
                {
                    const auto corner = triangles[j];
                    const auto position = ufbx_transform_position(&transform, mesh->vertex_position[corner]);
                    const auto normal = ufbx_vec3_normalize(
                        ufbx_transform_direction(&normalTransform, mesh->vertex_normal[corner]));

                    Vertex vertex{};
                    for (std::size_t axis = 0; axis < 3; ++axis)
                    {
                        const double coordinate = position.v[axis];
                        if (scene.vertices.empty())
                            scene.vertexOrigin[axis] = coordinate;
                        const double relative = coordinate - scene.vertexOrigin[axis];
                        if (!std::isfinite(relative) || std::abs(relative) > std::numeric_limits<float>::max())
                        {
                            error = "model contains positions outside the preview's numeric range";
                            return std::nullopt;
                        }
                        scene.boundsMin[axis] = (std::min)(scene.boundsMin[axis], coordinate);
                        scene.boundsMax[axis] = (std::max)(scene.boundsMax[axis], coordinate);
                        vertex.position[axis] = static_cast<float>(relative);
                        vertex.normal[axis] = std::isfinite(normal.v[axis]) ? static_cast<float>(normal.v[axis]) : 0.0f;
                    }
                    scene.vertices.push_back(vertex);
                }
            }
        }

        record.triangleCount = (scene.vertices.size() - start) / 3;
        if (record.triangleCount != 0)
        {
            meshes.insert(mesh);
            ++scene.meshInstanceCount;
        }
    }

    if (scene.vertices.empty())
    {
        error = "FBX has no renderable triangle meshes";
        return std::nullopt;
    }
    scene.meshCount = meshes.size();

    for (const ufbx_warning& warning : source->metadata.warnings)
        scene.warnings.emplace_back(warning.description.data, warning.description.length);

    static_assert(sizeof(Vertex) == 6 * sizeof(float));
    ufbx_vertex_stream stream{scene.vertices.data(), scene.vertices.size(), sizeof(Vertex)};
    scene.indices.resize(scene.vertices.size());
    ufbx_error indexError{};
    const auto vertexCount = ufbx_generate_indices(&stream, 1, scene.indices.data(), scene.indices.size(), nullptr, &indexError);
    if (!vertexCount)
    {
        error = FormatError(indexError);
        return std::nullopt;
    }
    scene.vertices.resize(vertexCount);
    return scene;
}

} // namespace FbxViewer
