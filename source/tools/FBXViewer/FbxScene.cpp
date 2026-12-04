#include "FbxScene.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "Resource/FileSystem.h"
#include "ufbx.h"
#include "stb/stb_image.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <string_view>
#include <unordered_map>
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

std::string String(ufbx_string value)
{
    return {value.data, value.length};
}

Aurora::Matrix4<double> NodeMatrix(const ufbx_matrix& transform)
{
    return {transform.m00, transform.m10, transform.m20, 0.0,
        transform.m01, transform.m11, transform.m21, 0.0,
        transform.m02, transform.m12, transform.m22, 0.0,
        transform.m03, transform.m13, transform.m23, 1.0};
}

bool HasTgaPixels(const std::vector<unsigned char>& bytes, std::size_t pixelCount)
{
    const auto stride = bytes[16] / 8;
    std::size_t offset = 18 + bytes[0];
    if (offset > bytes.size())
        return false;
    if (bytes[2] < 8)
        return pixelCount * stride <= bytes.size() - offset;

    // The bundled decoder assumes a complete TGA pixel stream, including RLE packets.
    while (pixelCount)
    {
        if (offset == bytes.size())
            return false;
        const auto packet = bytes[offset++];
        const std::size_t count = (packet & 127) + 1;
        const auto payload = (packet & 128 ? 1 : count) * stride;
        if (count > pixelCount || payload > bytes.size() - offset)
            return false;
        offset += payload;
        pixelCount -= count;
    }
    return true;
}

} // namespace

std::string LowerExtension(const std::filesystem::path& path)
{
    auto extension = path.extension().u8string();
    for (char& c : extension)
    {
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    }
    return extension;
}

const char* DecodeImage(const std::filesystem::path& path, TextureImage& image)
{
    const auto file = Aurora::FileSystem::OpenLocalFile(path);
    if (!file)
        return "unreadable";
    const auto size = file->Size();
    if (size > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
        return "too_large";
    if (!size)
        return "unsupported_format";
    const auto byteCount = static_cast<int>(size);
    std::vector<unsigned char> bytes(size);
    if (!file->Read(bytes.data(), byteCount))
        return "unreadable";

    constexpr unsigned char png[] = {137, 'P', 'N', 'G', 13, 10, 26, 10};
    const bool isPng = bytes.size() >= sizeof(png) && std::equal(std::begin(png), std::end(png), bytes.begin());
    const bool isJpeg = bytes.size() >= 2 && bytes[0] == 0xff && bytes[1] == 0xd8;
    // TGA has no required file signature.
    const bool isTga = !isPng && !isJpeg && LowerExtension(path) == ".tga";
    if (!isPng && !isJpeg && !isTga)
        return "unsupported_format";
    if (isTga)
    {
        if (bytes.size() < 18)
            return "decode_failed";
        const auto type = bytes[2];
        const auto depth = bytes[16];
        const bool trueColor = (type == 2 || type == 10) && (depth == 24 || depth == 32);
        const bool grayscale = (type == 3 || type == 11) && depth == 8;
        if (bytes[1] != 0 || (!trueColor && !grayscale) || (bytes[17] & 0xc0))
            return "unsupported_format";
    }

    int channels = 0;
    if (!stbi_info_from_memory(bytes.data(), byteCount, &image.width, &image.height, &channels))
        return "decode_failed";
    constexpr int maxTextureDimension = 16384;
    if (image.width > maxTextureDimension || image.height > maxTextureDimension)
        return "too_large";
    if (isTga && !HasTgaPixels(bytes, std::size_t(image.width) * image.height))
        return "decode_failed";
    const std::unique_ptr<unsigned char, decltype(&stbi_image_free)> pixels(
        stbi_load_from_memory(bytes.data(), byteCount, &image.width, &image.height, &channels, STBI_rgb_alpha),
        &stbi_image_free);
    if (!pixels)
        return "decode_failed";
    image.rgba.assign(pixels.get(), pixels.get() + std::size_t(image.width) * image.height * 4);
    // stb handles the vertical origin. Normalize right-to-left TGA rows as well.
    if (isTga && (bytes[17] & 0x10))
    {
        for (int y = 0; y < image.height; ++y)
        {
            auto* row = image.rgba.data() + std::size_t(y) * image.width * 4;
            for (int x = 0; x < image.width / 2; ++x)
                std::swap_ranges(row + x * 4, row + x * 4 + 4, row + (image.width - 1 - x) * 4);
        }
    }
    return "ready";
}

namespace
{

using ImageCache = std::map<std::filesystem::path, std::size_t>;

std::string AuthoredRelativePath(const ufbx_element& element)
{
    if (element.dom_node)
    {
        for (const auto* key : {"RelativeFilename", "RelativeFileName"})
        {
            const auto* field = ufbx_dom_find(element.dom_node, key);
            if (field && field->values.count && field->values[0].type == UFBX_DOM_VALUE_STRING &&
                field->values[0].value_str.length)
                return String(field->values[0].value_str);
        }
    }
    return {};
}

TextureReference LoadTexture(const ufbx_texture& texture, const std::filesystem::path& directory,
    Scene& scene, ImageCache& cache)
{
    TextureReference result;
    result.uvSet = String(texture.uv_set);
    if (texture.type != UFBX_TEXTURE_FILE)
    {
        result.status = "unsupported_texture";
        return result;
    }
    // ufbx can infer a relative name from DocumentUrl and the original absolute path.
    // Only the authored relative field should introduce subdirectories in our search.
    auto relative = AuthoredRelativePath(texture.element);
    auto filename = String(texture.absolute_filename);
    if (relative.empty() && texture.video)
        relative = AuthoredRelativePath(texture.video->element);
    if (filename.empty() && texture.video)
        filename = String(texture.video->absolute_filename);
    result.original = relative.empty() ? filename : relative;
    if (result.original.empty())
    {
        result.status = "no_external_path";
        return result;
    }

    // Accept both FBX separator styles, including Windows paths authored on another OS.
    auto referenceName = result.original;
    std::replace(referenceName.begin(), referenceName.end(), '\\', '/');
    const auto reference = std::filesystem::u8path(referenceName);
    std::vector<std::filesystem::path> candidates;
    const auto addCandidate = [&](const std::filesystem::path& path)
    {
        const auto normalized = path.lexically_normal();
        if (std::find(candidates.begin(), candidates.end(), normalized) == candidates.end())
            candidates.push_back(normalized);
    };
    if (!reference.has_root_path())
        addCandidate(directory / reference);
    const auto filenameOnly = reference.filename();
    if (!filenameOnly.empty())
    {
        addCandidate(directory / filenameOnly);
        addCandidate(directory / "textures" / filenameOnly);
        addCandidate(directory / "materials" / filenameOnly);
    }

    result.status = "missing";
    for (const auto& candidate : candidates)
    {
        result.attempted.push_back(candidate);
        std::error_code error;
        const auto status = std::filesystem::status(candidate, error);
        if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory ||
            (!error && !std::filesystem::exists(status)))
            continue;

        if (error || !std::filesystem::is_regular_file(status))
        {
            result.status = "unreadable";
            break;
        }
        result.resolved = candidate;
        const auto cached = cache.find(candidate);
        if (cached != cache.end())
        {
            result.image = cached->second;
            result.status = "ready";
            break;
        }

        TextureImage image;
        result.status = DecodeImage(candidate, image);
        if (!image.rgba.empty())
        {
            result.image = scene.images.size();
            scene.images.push_back(std::move(image));
            cache.emplace(candidate, *result.image);
        }
        break;
    }
    return result;
}

ScalarMap LoadScalarMap(const ufbx_material_map& map, const std::filesystem::path& directory,
    Scene& scene, ImageCache& cache)
{
    ScalarMap result;
    if (map.has_value && std::isfinite(map.value_real))
        result.factor = static_cast<float>(std::clamp<double>(map.value_real, 0.0, 1.0));
    if (map.texture && map.texture_enabled && !map.feature_disabled)
        result.texture = LoadTexture(*map.texture, directory, scene, cache);
    return result;
}

Material LoadMaterial(const ufbx_material& material, const std::filesystem::path& directory,
    Scene& scene, ImageCache& cache)
{
    Material result{};
    result.name = String(material.name);
    const auto& base = material.pbr.base_color;
    const auto& diffuse = material.fbx.diffuse_color;
    const auto& color = base.has_value ? base : diffuse;
    const auto& factor = material.pbr.base_factor.has_value ? material.pbr.base_factor : material.fbx.diffuse_factor;
    const auto* texture = base.texture && base.texture_enabled ? base.texture :
        diffuse.texture_enabled ? diffuse.texture : nullptr;
    for (std::size_t channel = 0; channel < result.color.size(); ++channel)
    {
        const double value = (color.has_value ? color.value_vec3.v[channel] : (texture ? 1.0 : 0.6)) *
            (factor.has_value ? factor.value_real : 1.0);
        result.color[channel] = std::isfinite(value) ? static_cast<float>(std::clamp(value, 0.0, 1.0)) : 0.6f;
    }
    if (texture)
        result.texture = LoadTexture(*texture, directory, scene, cache);
    const auto& normal = material.pbr.normal_map;
    const auto& legacyNormal = material.fbx.normal_map;
    const auto* normalTexture = normal.texture_enabled && !normal.feature_disabled ? normal.texture : nullptr;
    if (normalTexture == material.fbx.bump.texture && normalTexture != legacyNormal.texture)
        normalTexture = nullptr;
    if (!normalTexture && legacyNormal.texture_enabled)
        normalTexture = legacyNormal.texture;
    if (normalTexture)
        result.normalMap = LoadTexture(*normalTexture, directory, scene, cache);
    result.metallic = LoadScalarMap(material.pbr.metalness, directory, scene, cache);
    result.roughness = LoadScalarMap(material.pbr.roughness, directory, scene, cache);
    if (material.shader_type == UFBX_SHADER_GLTF_MATERIAL && result.metallic.texture.image &&
        result.metallic.texture.image == result.roughness.texture.image)
    {
        // The glTF metallic-roughness image stores roughness in G and metalness in B.
        result.metallic.texture.channel = 2;
        result.roughness.texture.channel = 1;
    }
    result.roughness.invertTexture = material.features.roughness_as_glossiness.enabled;
    return result;
}

std::optional<Uv> ReadUv(const ufbx_vertex_vec2& uv, std::size_t corner)
{
    if (!uv.exists || corner >= uv.indices.count || uv.indices[corner] >= uv.values.count)
        return {};
    const auto value = uv.values[uv.indices[corner]];
    if (!std::isfinite(value.x) || !std::isfinite(value.y) ||
        std::abs(value.x) > std::numeric_limits<float>::max() || std::abs(value.y) > std::numeric_limits<float>::max())
        return {};
    return Uv{static_cast<float>(value.x), static_cast<float>(value.y)};
}

void AppendDirection(CornerDirections& destination, const ufbx_vertex_vec3& source,
                     std::size_t corner, const ufbx_matrix& transform)
{
    if (!source.exists)
        return;
    Direction direction{};
    if (corner < source.indices.count && source.indices[corner] < source.values.count)
    {
        const auto value = ufbx_transform_direction(&transform, source.values[source.indices[corner]]);
        const double length = std::hypot(value.x, value.y, value.z);
        if (length > 0.0 && std::isfinite(length))
        {
            for (std::size_t axis = 0; axis < direction.size(); ++axis)
                direction[axis] = static_cast<float>(value.v[axis] / length);
            ++destination.validCount;
        }
    }
    destination.corners.push_back(direction);
}

std::optional<VertexColor> ReadColor(const ufbx_vertex_vec4& source, std::size_t corner)
{
    if (corner >= source.indices.count || source.indices[corner] >= source.values.count)
        return {};
    const auto value = source.values[source.indices[corner]];
    VertexColor color{};
    for (std::size_t channel = 0; channel < color.size(); ++channel)
    {
        if (!std::isfinite(value.v[channel]))
            return {};
        color[channel] = static_cast<float>(std::clamp(value.v[channel], 0.0, 1.0));
    }
    return color;
}

TextureUv ResolveTextureUv(const SceneNode& node, const DrawRange& range, const TextureReference& texture)
{
    if (std::string_view(texture.status) == "none")
        return {};
    if (node.uvSets.empty())
        return {{}, "no_uv_sets"};

    std::optional<std::size_t> uv;
    if (texture.uvSet.empty())
        uv = 0;
    else
    {
        for (std::size_t i = 0; i < node.uvSets.size(); ++i)
        {
            if (node.uvSets[i].name != texture.uvSet)
                continue;
            if (uv)
            {
                return {{}, "ambiguous_uv_set"};
            }
            uv = i;
        }
    }
    if (!uv)
        return {{}, "missing_uv_set"};
    const auto& corners = node.uvSets[*uv].corners;
    const auto first = corners.begin() + (range.firstIndex - node.firstIndex);
    if (std::any_of(first, first + range.indexCount, [](const auto& corner) { return !corner; }))
        return {{}, "invalid_uv_corners"};
    return {uv, nullptr};
}

} // namespace

void ResolveMaterialUv(const SceneNode& node, const Material& material, DrawRange& range)
{
    const auto base = ResolveTextureUv(node, range, material.texture);
    range.materialUv = base.index;
    range.uvIssue = base.issue;
    range.normalUv = ResolveTextureUv(node, range, material.normalMap);
    range.metallicUv = ResolveTextureUv(node, range, material.metallic.texture);
    range.roughnessUv = ResolveTextureUv(node, range, material.roughness.texture);
}

void UvSet::Append(std::optional<Uv> uv)
{
    corners.push_back(uv);
    if (!uv)
        return;
    if (validCount++ == 0)
        min = max = *uv;
    for (std::size_t axis = 0; axis < uv->size(); ++axis)
    {
        min[axis] = (std::min)(min[axis], (*uv)[axis]);
        max[axis] = (std::max)(max[axis], (*uv)[axis]);
    }
}

std::array<double, 3> BoundsSize(const std::array<double, 3>& min, const std::array<double, 3>& max)
{
    return {max[0] - min[0], max[1] - min[1], max[2] - min[2]};
}

std::optional<Scene> LoadFbx(const std::filesystem::path& path, std::string& error)
{
    ufbx_load_opts options{};
    options.file_format = UFBX_FILE_FORMAT_FBX;
    options.generate_missing_normals = true;
    options.use_blender_pbr_material = true;
    options.ignore_animation = true;
    options.ignore_embedded = true;
    options.retain_dom = true;
    options.index_error_handling = UFBX_INDEX_ERROR_HANDLING_NO_INDEX;
    SetFbxAnimationSpace(options);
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
    std::string skinError;
    const auto rig = ReadFbxModelRig(*source, skinError);
    if (!skinError.empty())
        scene.warnings.push_back(skinError);
    std::vector<bool> skinBones(source->nodes.count);
    for (const auto* mesh : source->meshes)
        for (const auto* skin : mesh->skin_deformers)
            for (const auto* cluster : skin->clusters)
                if (cluster->bone_node)
                    skinBones[cluster->bone_node->typed_id] = true;
    bool skinBindingFailed = false;
    const double inf = std::numeric_limits<double>::infinity();
    scene.boundsMin.fill(inf);
    scene.boundsMax.fill(-inf);

    const auto directory = std::filesystem::absolute(path).parent_path();
    std::unordered_map<const ufbx_material*, std::size_t> materialIndices;
    ImageCache imageCache;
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
        record.isBone = node->bone || skinBones[record.id];
        record.animationJoint = rig.animation ? rig.jointByNode[record.id] : -1;
        record.nodeToWorld = NodeMatrix(node->node_to_world);
        record.nodeToParent = NodeMatrix(node->node_to_parent);
        if (mesh)
        {
            record.meshId = mesh->typed_id;
            record.meshName.assign(mesh->name.data, mesh->name.length);
            record.sourceVertexCount = mesh->num_vertices;
            for (const auto& set : mesh->uv_sets)
                record.uvSets.emplace_back().name = String(set.name);
        }
        if (!mesh || mesh->num_triangles == 0)
            continue;

        skinError.clear();
        record.skin = ReadFbxMeshSkin(*node, rig, skinError);
        if (record.skin)
            scene.rig = rig.animation;
        else if (!skinError.empty())
        {
            skinBindingFailed = true;
            scene.warnings.push_back(record.name + ": " + skinError);
        }

        for (const auto* material : node->materials)
        {
            if (!material)
            {
                record.materialSlots.push_back(std::nullopt);
                continue;
            }
            const auto item = materialIndices.emplace(material, scene.materials.size());
            if (item.second)
                scene.materials.push_back(LoadMaterial(*material, directory, scene, imageCache));
            record.materialSlots.push_back(item.first->second);
        }
        record.boundsMin.fill(inf);
        record.boundsMax.fill(-inf);
        const auto& transform = node->geometry_to_world;
        const bool mirrored = ufbx_matrix_determinant(&transform) < 0.0;
        const ufbx_matrix normalTransform = ufbx_matrix_for_normals(&transform);
        triangles.resize(mesh->max_face_triangles * 3);
        const auto start = scene.vertices.size();
        record.firstIndex = start;
        const auto nodeIndex = scene.nodes.size() - 1;
        constexpr auto maxCorners = std::numeric_limits<std::int32_t>::max() / sizeof(Vertex);
        // Triangle indices remain contiguous for each instance and material slot.
        for (const auto partIndex : mesh->material_part_usage_order)
        {
            const auto& part = mesh->material_parts[partIndex];
            if (part.num_triangles == 0)
                continue;
            const auto first = scene.vertices.size();
            for (const auto faceIndex : part.face_indices)
            {
                const auto face = mesh->faces[faceIndex];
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
                            record.boundsMin[axis] = (std::min)(record.boundsMin[axis], coordinate);
                            record.boundsMax[axis] = (std::max)(record.boundsMax[axis], coordinate);
                            vertex.position[axis] = static_cast<float>(relative);
                            vertex.normal[axis] = std::isfinite(normal.v[axis]) ? static_cast<float>(normal.v[axis]) : 0.0f;
                        }
                        scene.vertices.push_back(vertex);
                        if (record.skin)
                        {
                            const auto& localPosition = mesh->vertex_position[corner];
                            const auto& localNormal = mesh->vertex_normal[corner];
                            record.skin->corners.push_back({
                                {static_cast<float>(localPosition.x), static_cast<float>(localPosition.y),
                                    static_cast<float>(localPosition.z)},
                                {static_cast<float>(localNormal.x), static_cast<float>(localNormal.y),
                                    static_cast<float>(localNormal.z)},
                                mesh->vertex_indices[corner]});
                        }
                        if (mesh->vertex_color.exists)
                        {
                            const auto color = ReadColor(mesh->vertex_color, corner);
                            record.vertexColors.push_back(color);
                            if (color)
                                ++record.validColorCount;
                        }
                        for (std::size_t set = 0; set < record.uvSets.size(); ++set)
                        {
                            auto& destination = record.uvSets[set];
                            const auto& sourceSet = mesh->uv_sets[set];
                            destination.Append(ReadUv(sourceSet.vertex_uv, corner));
                            AppendDirection(destination.tangents, sourceSet.vertex_tangent, corner, transform);
                            AppendDirection(destination.bitangents, sourceSet.vertex_bitangent, corner, transform);
                        }
                    }
                }
            }
            const auto count = scene.vertices.size() - first;
            if (count != 0)
            {
                DrawRange range{nodeIndex, first, count, {}, {}, nullptr};
                if (partIndex < record.materialSlots.size())
                    range.materialSlot = partIndex;
                scene.ranges.push_back(range);
            }
        }

        record.triangleCount = (scene.vertices.size() - start) / 3;
        if (record.triangleCount != 0)
        {
            if (meshes.insert(mesh).second)
            {
                scene.sourceVertexCount += record.sourceVertexCount;
                scene.uvSetCount += record.uvSets.size();
            }
            ++scene.meshInstanceCount;
        }
    }

    if (scene.vertices.empty())
    {
        error = "FBX has no renderable triangle meshes";
        return std::nullopt;
    }
    scene.meshCount = meshes.size();
    if (skinBindingFailed)
    {
        scene.rig.reset();
        for (auto& node : scene.nodes)
            node.skin.reset();
    }
    for (auto& range : scene.ranges)
    {
        const auto& node = scene.nodes[range.node];
        if (range.materialSlot && node.materialSlots[*range.materialSlot])
            ResolveMaterialUv(node, scene.materials[*node.materialSlots[*range.materialSlot]], range);
    }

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
