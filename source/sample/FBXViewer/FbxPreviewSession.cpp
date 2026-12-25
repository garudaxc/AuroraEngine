#include "FbxPreviewSession.h"
#include "Math/MathFunction.h"
#include "Scene/TangentSpace.h"

#include "ufbx.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

namespace FbxViewer
{
namespace
{

static_assert(sizeof(PreviewVertex) == 18 * sizeof(float));
constexpr VertexColor MissingColor{0.5f, 0.5f, 0.5f, 1.0f};

Aurora::Matrix3f LinearPart(const Aurora::Matrix4f& matrix)
{
    return {matrix._11, matrix._12, matrix._13, matrix._21, matrix._22, matrix._23,
        matrix._31, matrix._32, matrix._33};
}

Aurora::Matrix3f NormalTransform(const Aurora::Matrix3f& linear)
{
    const Aurora::Vector3f x(linear.m), y(linear.m + 3), z(linear.m + 6);
    const auto cofactorX = y.Cross(z);
    const auto cofactorY = z.Cross(x);
    const auto cofactorZ = x.Cross(y);
    // Unit normals only need the cofactor matrix and the determinant's sign.
    const float sign = x.Dot(cofactorX) < 0.0f ? -1.0f : 1.0f;
    return {cofactorX.x * sign, cofactorX.y * sign, cofactorX.z * sign,
        cofactorY.x * sign, cofactorY.y * sign, cofactorY.z * sign,
        cofactorZ.x * sign, cofactorZ.y * sign, cofactorZ.z * sign};
}

Aurora::Vector3f TransformDirection(const Aurora::Vector3f& value, const Aurora::Matrix3f& transform)
{
    Aurora::Vector3f result;
    return Aurora::Vector3Transform(result, value, transform);
}

Direction UnitDirection(Aurora::Vector3f value)
{
    const float length = value.Length();
    if (std::isfinite(length) && length > 0.0f)
        return {value.x / length, value.y / length, value.z / length};
    return {};
}

bool BlendSkinMatrix(const PreviewModel& model, std::size_t nodeIndex, std::size_t point,
    Aurora::Matrix4f& output)
{
    if (model.pose.worldBones.empty() || nodeIndex >= model.scene.nodes.size() ||
        nodeIndex >= model.nodeBoneOffsets.size())
        return false;
    const auto& skin = model.scene.nodes[nodeIndex].skin;
    if (!skin || point >= skin->weights.size() || skin->weights[point].empty())
        return false;
    const auto boneOffset = model.nodeBoneOffsets[nodeIndex];
    output = Aurora::Matrix4f::ZERO;
    for (const auto& weight : skin->weights[point])
    {
        const auto& bone = model.pose.worldBones[boneOffset + weight.slot];
        for (std::size_t component = 0; component < 16; ++component)
            output.m[component] += bone.m[component] * weight.weight;
    }
    return true;
}

struct UploadedGeometry
{
    std::unique_ptr<Aurora::CGPUGeometryBuffer> staticGeometry;
    std::unique_ptr<Aurora::SkinnedGeometry> skinnedGeometry;
    std::vector<std::size_t> nodeBoneOffsets;
    std::vector<PreviewBoneBounds> boneBounds;
    Aurora::AABB staticDisplayBounds;

    explicit operator bool() const { return staticGeometry || skinnedGeometry; }
};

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

UploadedGeometry UploadGeometry(const PreviewModel& model, const std::vector<DrawRange>& ranges,
    Aurora::CVertexFactory& factory, std::string& error)
{
    const auto& scene = model.scene;
    if (scene.indices.empty() || scene.indices.size() > (std::numeric_limits<std::int32_t>::max)() / sizeof(PreviewVertex))
    {
        error = "model exceeds the supported GPU buffer size";
        return {};
    }

    const bool skinned = static_cast<bool>(scene.rig);
    UploadedGeometry uploaded;
    std::vector<Aurora::SkinVertexInput> skinVertices;
    std::vector<Aurora::SkinWeightInput> skinWeights;
    std::vector<Aurora::AABB> localBoneBounds;
    std::vector<bool> boneUsed;
    std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> pointWeightRanges;
    std::size_t totalBones = 0;
    if (skinned)
    {
        uploaded.nodeBoneOffsets.resize(scene.nodes.size(), 0);
        pointWeightRanges.resize(scene.nodes.size());
        for (std::size_t i = 0; i < scene.nodes.size(); ++i)
        {
            const auto& skin = scene.nodes[i].skin;
            if (!skin)
                continue;
            uploaded.nodeBoneOffsets[i] = totalBones;
            const auto boneOffset = totalBones;
            totalBones += skin->binding->Joints().size();
            auto& rangesForNode = pointWeightRanges[i];
            rangesForNode.resize(skin->weights.size(), {0u, 0u});
            for (std::size_t point = 0; point < skin->weights.size(); ++point)
            {
                const auto& weights = skin->weights[point];
                if (weights.empty())
                    continue;
                rangesForNode[point] = {
                    static_cast<std::uint32_t>(skinWeights.size()),
                    static_cast<std::uint32_t>(weights.size())};
                for (const auto& influence : weights)
                {
                    skinWeights.push_back({
                        static_cast<std::uint32_t>(boneOffset + influence.slot),
                        influence.weight});
                }
            }
        }
        localBoneBounds.resize(totalBones);
        boneUsed.resize(totalBones, false);
        skinVertices.reserve(scene.indices.size());
    }

    std::vector<PreviewVertex> vertices;
    vertices.reserve(scene.indices.size());
    std::map<std::size_t, std::vector<Aurora::Vector4f>> tangents;
    for (const auto& range : ranges)
    {
        const auto& node = scene.nodes[range.node];
        const auto* uv0 = range.materialUv ? &node.uvSets.front() : nullptr;
        const auto* checkerUv = model.CheckerUv(range.node);
        const std::vector<Aurora::Vector4f>* normalTangents = nullptr;
        if (uv0)
        {
            auto entry = tangents.try_emplace(range.node);
            if (entry.second)
                entry.first->second = BuildTangents(model, node, *uv0);
            normalTangents = &entry.first->second;
        }
        for (std::size_t i = range.firstIndex; i < range.firstIndex + range.indexCount; ++i)
        {
            const auto outputVertexIndex = vertices.size();
            PreviewVertex vertex{};
            vertex.geometry = scene.vertices[scene.indices[i]];
            vertex.color = MissingColor;
            vertex.geometry.position = model.DisplayPosition(vertex.geometry);
            const auto corner = i - node.firstIndex;
            if (uv0)
                vertex.uv0 = *uv0->corners[corner];
            if (checkerUv)
                vertex.checkerUv = checkerUv->corners[corner].value_or(Uv{});
            if (!node.vertexColors.empty())
                vertex.color = node.vertexColors[corner].value_or(MissingColor);
            if (normalTangents)
            {
                const auto& tangent = (*normalTangents)[corner];
                vertex.tangent = {tangent.x, tangent.y, tangent.z, tangent.w};
            }
            if (skinned)
            {
                bool cornerWeighted = false;
                if (node.skin && corner < node.skin->corners.size())
                {
                    const auto& skin = *node.skin;
                    const auto& skinCorner = skin.corners[corner];
                    const auto [weightOffset, weightCount] = pointWeightRanges[range.node][skinCorner.point];
                    if (weightCount > 0)
                    {
                        cornerWeighted = true;
                        Aurora::SkinVertexInput input{};
                        input.bindPosition = {skinCorner.position.x, skinCorner.position.y, skinCorner.position.z};
                        input.outputVertexIndex = static_cast<std::uint32_t>(outputVertexIndex);
                        input.bindNormal = {skinCorner.normal.x, skinCorner.normal.y, skinCorner.normal.z};
                        input.weightOffset = weightOffset;
                        input.weightCount = weightCount;
                        if (vertex.tangent[3] != 0.0f)
                        {
                            const Aurora::Vector3f bindNormal(vertex.geometry.normal.data());
                            const Aurora::Vector3f bindTangent(vertex.tangent.data());
                            const auto bindBitangent = bindNormal.Cross(bindTangent) * vertex.tangent[3];
                            const auto localTangent = TransformDirection(bindTangent, skin.worldToGeometry);
                            const auto localBitangent = TransformDirection(bindBitangent, skin.worldToGeometry);
                            input.bindTangent = {localTangent.x, localTangent.y, localTangent.z};
                            input.bindBitangent = {localBitangent.x, localBitangent.y, localBitangent.z};
                            input.flags = 1u;
                        }
                        skinVertices.push_back(input);

                        const auto boneOffset = uploaded.nodeBoneOffsets[range.node];
                        for (const auto& influence : skin.weights[skinCorner.point])
                        {
                            const auto boneIndex = boneOffset + influence.slot;
                            localBoneBounds[boneIndex].Merge(skinCorner.position);
                            boneUsed[boneIndex] = true;
                        }
                    }
                }
                if (!cornerWeighted)
                    uploaded.staticDisplayBounds.Merge(Aurora::Vector3f(vertex.geometry.position.data()));
            }
            vertices.push_back(vertex);
        }
    }

    if (skinned)
    {
        for (std::size_t bone = 0; bone < totalBones; ++bone)
        {
            if (boneUsed[bone])
                uploaded.boneBounds.push_back({bone, localBoneBounds[bone]});
        }
    }

    std::vector<std::uint32_t> indices(vertices.size());
    std::size_t vertexCount = vertices.size();
    if (skinned)
    {
        // Keep the corner order stable. Identical bind vertices can have different skin weights.
        std::iota(indices.begin(), indices.end(), 0u);
    }
    else
    {
        ufbx_vertex_stream stream{vertices.data(), vertices.size(), sizeof(PreviewVertex)};
        ufbx_error indexError{};
        vertexCount = ufbx_generate_indices(&stream, 1, indices.data(), indices.size(), nullptr, &indexError);
        if (!vertexCount)
        {
            char message[1024]{};
            ufbx_format_error(message, sizeof(message), &indexError);
            error = message;
            return {};
        }
    }

    using GeometryVertex = Aurora::Vertex;
    Aurora::CGeometry geometry(static_cast<unsigned>(vertexCount), static_cast<unsigned>(indices.size() / 3));
    auto* positions = geometry.AddStream(GeometryVertex::USAGE_POSITION, GeometryVertex::TYPE_FLOAT3);
    auto* normals = geometry.AddStream(GeometryVertex::USAGE_NORMAL, GeometryVertex::TYPE_FLOAT3);
    auto* uv0 = geometry.AddStream(GeometryVertex::USAGE_TEXCOORD, GeometryVertex::TYPE_FLOAT2);
    auto* checkerUvs = geometry.AddStream(GeometryVertex::USAGE_TEXCOORD, GeometryVertex::TYPE_FLOAT2);
    auto* colors = geometry.AddStream(GeometryVertex::USAGE_COLOR, GeometryVertex::TYPE_FLOAT4);
    auto* vertexTangents = geometry.AddStream(GeometryVertex::USAGE_TANGENT, GeometryVertex::TYPE_FLOAT4);
    for (std::size_t i = 0; i < vertexCount; ++i)
    {
        const auto& vertex = vertices[i];
        std::memcpy(positions + i * sizeof(vertex.geometry.position), vertex.geometry.position.data(), sizeof(vertex.geometry.position));
        std::memcpy(normals + i * sizeof(vertex.geometry.normal), vertex.geometry.normal.data(), sizeof(vertex.geometry.normal));
        std::memcpy(uv0 + i * sizeof(Uv), vertex.uv0.data(), sizeof(Uv));
        std::memcpy(checkerUvs + i * sizeof(Uv), vertex.checkerUv.data(), sizeof(Uv));
        std::memcpy(colors + i * sizeof(VertexColor), vertex.color.data(), sizeof(VertexColor));
        std::memcpy(vertexTangents + i * sizeof(VertexColor), vertex.tangent.data(), sizeof(VertexColor));
    }
    auto* indexData = geometry.AddStream(GeometryVertex::USAGE_INDEX, GeometryVertex::TYPE_UINT);
    std::memcpy(indexData, indices.data(), indices.size() * sizeof(indices[0]));

    if (skinned)
    {
        uploaded.skinnedGeometry = Aurora::SkinnedGeometry::Create(
            &geometry, &factory, skinVertices, skinWeights, totalBones, error);
        if (!uploaded.skinnedGeometry)
            return {};
    }
    else
    {
        uploaded.staticGeometry = Aurora::GRenderDevice->CreateGeometryBuffer(
            &geometry, &factory, Aurora::GeometryBufferDesc{true, false});
        if (!uploaded.staticGeometry)
        {
            error = "GPU mesh upload failed";
            return {};
        }
    }
    return uploaded;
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

void LimitImportedPixels(PreviewModel& model)
{
    constexpr std::size_t budget = 128u * 1024u * 1024u;
    std::size_t retained = 0;
    for (auto item = model.sourceImages.rbegin(); item != model.sourceImages.rend(); ++item)
    {
        if (!item->image)
            continue;
        const auto bytes = item->image->rgba.size();
        if (bytes > budget - retained)
            item->image.reset();
        else
            retained += bytes;
    }
}

void UpdateSkeletonPose(PreviewModel& model, const std::vector<Aurora::Matrix4f>& joints)
{
    if (model.skeleton.empty())
        return;
    using NodeTransform = Aurora::Matrix4<double>;
    const auto visit = [&](const auto& self, std::size_t index, const NodeTransform* animatedParent) -> void
    {
        const auto& node = model.scene.nodes[index];
        NodeTransform animated;
        const auto* current = &node.nodeToWorld;
        if (!joints.empty() && node.animationJoint >= 0)
        {
            const auto& joint = joints[node.animationJoint];
            std::copy_n(joint.m, 16, animated.m);
            current = &animated;
        }
        else if (animatedParent)
        {
            animated = node.nodeToParent;
            animated *= *animatedParent;
            current = &animated;
        }
        if (node.isBone)
        {
            auto& display = model.displayedBoneTransforms[index];
            for (std::size_t i = 0; i < 16; ++i)
                display.m[i] = static_cast<float>(current->m[i]);
            for (std::size_t axis = 0; axis < 3; ++axis)
                display.m[12 + axis] = static_cast<float>((current->m[12 + axis] -
                    model.scene.vertexOrigin[axis] - model.center[axis]) / model.radius);
        }
        for (const auto child : model.children[index])
            self(self, child, current == &animated ? current : nullptr);
    };
    for (const auto root : model.roots)
        visit(visit, root, nullptr);
}

void PrepareSkeleton(PreviewModel& model)
{
    const auto& nodes = model.scene.nodes;
    const auto visit = [&](const auto& self, std::size_t node, std::optional<std::size_t> parentBone) -> void
    {
        if (nodes[node].isBone)
        {
            model.skeleton.push_back({node, parentBone});
            parentBone = node;
        }
        for (const auto child : model.children[node])
            self(self, child, parentBone);
    };
    for (const auto root : model.roots)
        visit(visit, root, std::nullopt);
    if (!model.skeleton.empty())
    {
        model.displayedBoneTransforms.resize(nodes.size());
        UpdateSkeletonPose(model, {});
    }
}

} // namespace

std::array<float, 3> PreviewModel::DisplayPosition(const Vertex& vertex) const
{
    std::array<float, 3> position{};
    for (std::size_t axis = 0; axis < position.size(); ++axis)
        position[axis] = static_cast<float>((vertex.position[axis] - center[axis]) / radius);
    return position;
}

Vertex PreviewModel::DisplayCorner(std::size_t corner) const
{
    if (!pose.worldBones.empty())
    {
        for (std::size_t nodeIndex = 0; nodeIndex < scene.nodes.size(); ++nodeIndex)
        {
            const auto& node = scene.nodes[nodeIndex];
            const auto cornerCount = node.triangleCount * 3;
            if (cornerCount == 0 || corner < node.firstIndex || corner >= node.firstIndex + cornerCount)
                continue;
            const auto localCorner = corner - node.firstIndex;
            Aurora::Matrix4f skinMatrix;
            if (node.skin && localCorner < node.skin->corners.size() &&
                BlendSkinMatrix(*this, nodeIndex, node.skin->corners[localCorner].point, skinMatrix))
            {
                const auto& source = node.skin->corners[localCorner];
                const auto position = source.position * skinMatrix;
                Vertex result{};
                for (std::size_t axis = 0; axis < 3; ++axis)
                    result.position[axis] = static_cast<float>((static_cast<double>(position.Ptr()[axis]) -
                        scene.vertexOrigin[axis] - center[axis]) / radius);
                result.normal = UnitDirection(TransformDirection(source.normal, NormalTransform(LinearPart(skinMatrix))));
                return result;
            }
            break;
        }
    }
    auto vertex = scene.vertices[scene.indices[corner]];
    vertex.position = DisplayPosition(vertex);
    return vertex;
}

Direction PreviewModel::DisplayDirection(std::size_t node, std::size_t corner, const Direction& direction) const
{
    if (pose.worldBones.empty() || node >= scene.nodes.size() || !scene.nodes[node].skin)
        return direction;
    const auto& skin = *scene.nodes[node].skin;
    if (corner >= skin.corners.size())
        return direction;
    Aurora::Matrix4f skinMatrix;
    if (!BlendSkinMatrix(*this, node, skin.corners[corner].point, skinMatrix))
        return direction;
    Aurora::Matrix3f directionTransform;
    Aurora::MatrixMultiply(directionTransform, skin.worldToGeometry, LinearPart(skinMatrix));
    return UnitDirection(TransformDirection(Aurora::Vector3f(direction.data()), directionTransform));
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

Aurora::Texture* PreviewModel::DataTexture(const TextureReference& reference, const DrawRange& range) const
{
    return range.materialUv && reference.image ? dataTextures[*reference.image].get() : nullptr;
}

PreviewSession::PreviewSession(bool routeTextures) : routeTextures_(routeTextures)
{
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_POSITION, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_NORMAL, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT2, Aurora::Vertex::USAGE_TEXCOORD, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT2, Aurora::Vertex::USAGE_TEXCOORD, 1});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT4, Aurora::Vertex::USAGE_COLOR, 0});
    vertexFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT4, Aurora::Vertex::USAGE_TANGENT, 0});
    vertexFactory_.mStride = sizeof(PreviewVertex);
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
    for (std::size_t axis = 0; axis < size.size(); ++axis)
    {
        const double origin = next->scene.vertexOrigin[axis];
        next->displayBounds.vMin.Ptr()[axis] = float(((next->scene.boundsMin[axis] - origin) - next->center[axis]) / next->radius);
        next->displayBounds.vMax.Ptr()[axis] = float(((next->scene.boundsMax[axis] - origin) - next->center[axis]) / next->radius);
    }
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
    next->sourceImages.reserve(next->scene.images.size());
    for (auto& image : next->scene.images)
        next->sourceImages.push_back({std::make_shared<TextureImage>(std::move(image)), ++sourceRevision_});
    next->scene.images.clear();
    if (routeTextures_ && !UploadRoutes(cpuRouteCache_->Generate(MakeRouteRequest(*next)), next->routedDraws, error))
        return false;
    LimitImportedPixels(*next);
    auto uploaded = UploadGeometry(*next, next->scene.ranges, vertexFactory_, error);
    if (!uploaded)
        return false;
    next->staticGeometry = std::move(uploaded.staticGeometry);
    next->skinnedGeometry = std::move(uploaded.skinnedGeometry);
    next->nodeBoneOffsets = std::move(uploaded.nodeBoneOffsets);
    next->boneBounds = std::move(uploaded.boneBounds);
    next->staticDisplayBounds = uploaded.staticDisplayBounds;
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
    PrepareSkeleton(*next);

    importedMaterialCount_ = next->scene.materials.size();
    importedTextureCount_ = next->textures.size();
    model_ = std::move(next);
    routeRequest_ = ++routeRevision_;
    routeError_.clear();
    ResetAnimation();
    selectedNode.reset();
    orbit = {};
    modelRotation = Aurora::Quaternionf::IDENTITY;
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
            error = "GPU texture upload failed.";
            return false;
        }
        const auto sourceImage = std::make_shared<TextureImage>(std::move(image));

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
        *reference = TextureReference{path.filename().u8string(), {}, {}, path, imageIndex, "ready"};

        // Copy the FBX material on first edit, since other slots or instances can share it.
        if (!replacing)
        {
            model.textures.reserve(imageIndex + 1);
            model.dataTextures.reserve(imageIndex + 1);
            model.sourceImages.reserve(imageIndex + 1);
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
            model.sourceImages.emplace_back();
        }
        (srgb ? model.textures : model.dataTextures)[imageIndex] = std::move(uploaded);
        model.sourceImages[imageIndex] = {sourceImage, ++sourceRevision_};
        LimitImportedPixels(model);
        ++routeRevision_;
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
    UploadedGeometry uploadedGeometry;
    try
    {
        uploadedGeometry = UploadGeometry(*model_, model_->scene.ranges, vertexFactory_, error);
    }
    catch (const std::exception& failure)
    {
        error = failure.what();
    }
    if (!uploadedGeometry)
    {
        model_->checkerNode = previousNode;
        model_->checkerSet = previousSet;
        return false;
    }
    model_->staticGeometry = std::move(uploadedGeometry.staticGeometry);
    model_->skinnedGeometry = std::move(uploadedGeometry.skinnedGeometry);
    model_->nodeBoneOffsets = std::move(uploadedGeometry.nodeBoneOffsets);
    model_->boneBounds = std::move(uploadedGeometry.boneBounds);
    model_->staticDisplayBounds = uploadedGeometry.staticDisplayBounds;
    model_->skinnedRevision = 0;
    UpdateSkeletonPose(*model_, {});
    error.clear();
    return true;
}

void PreviewSession::Clear()
{
    model_.reset();
    routeRequest_ = ++routeRevision_;
    selectedNode.reset();
    ResetAnimation();
}

bool PreviewSession::LoadRoutePreset(const std::filesystem::path& path, std::string& error)
{
    auto preset = LoadTextureRoutePreset(path, error);
    if (!preset)
        return false;
    std::error_code pathError;
    const auto absolute = std::filesystem::absolute(path, pathError).lexically_normal();
    if (pathError)
    {
        error = "Could not resolve the preset path: " + pathError.message();
        return false;
    }
    const auto found = std::find_if(routePresets_.begin(), routePresets_.end(),
        [&](const auto& entry) { return entry.first == absolute; });
    if (found == routePresets_.end())
    {
        routePresets_.emplace_back(absolute, std::move(preset));
        SelectRoutePreset(routePresets_.size());
    }
    else
    {
        const auto index = static_cast<std::size_t>(found - routePresets_.begin()) + 1;
        found->second = std::move(preset);
        for (auto& entry : routeOverrides_)
            entry.second.erase(index);
        if (routePreset_ == index)
            ++routeRevision_;
        else
            SelectRoutePreset(index);
    }
    return true;
}

void PreviewSession::SelectRoutePreset(std::size_t index)
{
    if (index > routePresets_.size() || index == routePreset_)
        return;
    routePreset_ = index;
    if (model_)
        ++routeRevision_;
}

const char* PreviewSession::RoutePresetName(std::size_t index) const
{
    return index ? routePresets_.at(index - 1).second->name.c_str() : "FBX import";
}

const TextureRoutePreset* PreviewSession::ActiveRoutePreset() const
{
    return routePreset_ ? routePresets_[routePreset_ - 1].second.get() : nullptr;
}

std::vector<ChannelScript::Value> PreviewSession::RouteValues(RouteSlot slot) const
{
    const auto* preset = ActiveRoutePreset();
    if (!preset || !model_)
        return {};
    if (const auto model = routeOverrides_.find(model_->path); model != routeOverrides_.end())
    {
        if (const auto overrides = model->second.find(routePreset_); overrides != model->second.end())
        {
            if (const auto values = overrides->second.find(slot); values != overrides->second.end())
                return values->second;
        }
    }
    std::vector<ChannelScript::Value> values;
    values.reserve(preset->parameters.size());
    for (const auto& parameter : preset->parameters)
        values.push_back(parameter.initial);
    return values;
}

void PreviewSession::SetRouteValues(RouteSlot slot, std::vector<ChannelScript::Value> values)
{
    const auto* preset = ActiveRoutePreset();
    if (!preset || !model_ || values.size() != preset->parameters.size())
        return;
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        const auto& parameter = preset->parameters[i];
        auto& value = values[i];
        if (value.type != parameter.initial.type)
            return;
        for (std::size_t j = 0; j < static_cast<std::size_t>(value.type); ++j)
        {
            if (!std::isfinite(value.components[j]))
                return;
            value.components[j] = std::clamp(value.components[j], parameter.min, parameter.max);
        }
    }
    const auto previous = RouteValues(slot);
    bool changed = false;
    bool onlyCutoffChanged = preset->masked && preset->cutoffParameter.has_value();
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        if (previous[i].components == values[i].components)
            continue;
        changed = true;
        onlyCutoffChanged &= preset->cutoffParameter == i;
    }
    if (!changed)
        return;
    const auto cutoff = preset->cutoffParameter;
    const bool cutoffInScript = cutoff && std::any_of(preset->program.Outputs().begin(), preset->program.Outputs().end(),
        [&](const auto& output) {
            return std::find(output.parameters.begin(), output.parameters.end(), *cutoff) != output.parameters.end();
        });
    auto& applied = routeOverrides_[model_->path][routePreset_][slot];
    applied = std::move(values);
    if (onlyCutoffChanged && !cutoffInScript && !RoutingInProgress() && routeError_.empty())
    {
        const auto value = std::clamp(applied[*cutoff].components[0], 0.0f, 1.0f);
        for (std::size_t i = 0; i < model_->scene.ranges.size(); ++i)
        {
            const auto& range = model_->scene.ranges[i];
            if (range.node == slot.first && range.materialSlot == slot.second)
                model_->routedDraws[i].cutoff = value;
        }
    }
    else
        ++routeRevision_;
}

void PreviewSession::ResetRouteValues(RouteSlot slot)
{
    if (!model_ || !routePreset_)
        return;
    if (routeOverrides_[model_->path][routePreset_].erase(slot))
        ++routeRevision_;
}

TextureRouteRequest PreviewSession::MakeRouteRequest(const PreviewModel& model) const
{
    TextureRouteRequest request;
    request.modelPath = model.path;
    if (routePreset_)
    {
        request.preset = routePresets_[routePreset_ - 1].second;
        if (const auto existing = routeOverrides_.find(model.path); existing != routeOverrides_.end())
            if (const auto overrides = existing->second.find(routePreset_); overrides != existing->second.end())
                request.overrides = overrides->second;
    }
    request.draws.reserve(model.scene.ranges.size());
    for (const auto& range : model.scene.ranges)
    {
        auto& draw = request.draws.emplace_back();
        if (range.materialSlot)
            draw.slot = RouteSlot{range.node, *range.materialSlot};
        draw.hasUv0 = range.materialUv.has_value();
        const auto* material = model.MaterialFor(range);
        if (!material)
            continue;
        draw.material = material->name;
        draw.baseColor = material->color;
        draw.metallic = material->metallic.factor;
        draw.roughness = material->roughness.factor;
        draw.metallicChannel = material->metallic.texture.channel;
        draw.roughnessChannel = material->roughness.texture.channel;
        draw.invertRoughness = material->roughness.invertTexture;
        const auto bind = [&](const TextureReference& reference) -> TextureRouteSource {
            if (!reference.image || *reference.image >= model.sourceImages.size())
                return {};
            const auto& image = model.sourceImages[*reference.image];
            return {image.image, "fbx:" + std::to_string(image.revision), reference.resolved};
        };
        draw.imported[RouteBase] = bind(material->texture);
        draw.imported[RouteNormal] = bind(material->normalMap);
        draw.imported[RouteMetallic] = bind(material->metallic.texture);
        draw.imported[RouteRoughness] = bind(material->roughness.texture);
    }
    return request;
}

bool PreviewSession::UploadRoutes(TextureRouteResult result, std::vector<PreviewRoutedDraw>& draws, std::string& error)
{
    if (!result.error.empty())
    {
        error = std::move(result.error);
        return false;
    }
    const auto device = Aurora::GRenderDevice->GetDeviceGeneration();
    if (routeDevice_ != device)
    {
        gpuRouteCache_.clear();
        gpuRouteBytes_ = 0;
        routeDevice_ = device;
    }
    auto halfToFloat = [](std::uint16_t h) -> float {
        const std::uint32_t sign = (static_cast<std::uint32_t>(h) & 0x8000u) << 16;
        const std::uint32_t exp = (static_cast<std::uint32_t>(h) >> 10) & 0x1Fu;
        const std::uint32_t mant = static_cast<std::uint32_t>(h) & 0x3FFu;
        std::uint32_t out = 0;
        if (exp == 0)
        {
            if (mant == 0) out = sign;
            else
            {
                float v = static_cast<float>(mant) / 1024.0f * std::pow(2.0f, -14.0f);
                return (sign != 0u) ? -v : v;
            }
        }
        else if (exp == 31)
            out = sign | 0x7F800000u | (mant << 13);
        else
            out = sign | ((exp - 15u + 127u) << 23) | (mant << 13);
        float f = 0.0f;
        std::memcpy(&f, &out, sizeof(f));
        return f;
    };
    auto floatToHalf = [](float value) -> std::uint16_t {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        const std::uint32_t sign = (bits >> 16) & 0x8000u;
        const int exp = static_cast<int>((bits >> 23) & 0xFFu) - 127 + 15;
        const std::uint32_t mant = bits & 0x7FFFFFu;
        if (exp <= 0) return static_cast<std::uint16_t>(sign);
        if (exp >= 31) return static_cast<std::uint16_t>(sign | 0x7C00u);
        return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exp) << 10) | (mant >> 13));
    };
    auto sampleScalarNearest = [&](const RoutedPixels* img, unsigned x, unsigned y, unsigned outW, unsigned outH) -> float {
        if (!img || img->pixels.empty() || !img->width || !img->height || !img->channels)
            return 1.0f;
        const unsigned sx = (std::min)(img->width - 1, (x * img->width) / (std::max)(1u, outW));
        const unsigned sy = (std::min)(img->height - 1, (y * img->height) / (std::max)(1u, outH));
        return halfToFloat(img->pixels[(static_cast<std::size_t>(sy) * img->width + sx) * img->channels]);
    };
    auto ptrKey = [](const void* p) -> std::string {
        return std::to_string(reinterpret_cast<std::uintptr_t>(p));
    };
    auto getOrUpload = [&](const std::string& key, const std::function<std::unique_ptr<Aurora::Texture>(std::size_t&)>& create,
        const char* label) -> std::shared_ptr<Aurora::Texture> {
        auto found = gpuRouteCache_.find(key);
        if (found == gpuRouteCache_.end())
        {
            std::size_t bytes = 0;
            auto uploaded = create(bytes);
            if (!uploaded)
            {
                error = std::string("Could not upload routed ") + label + " texture.";
                return {};
            }
            found = gpuRouteCache_.emplace(key, GpuRouteTexture{bytes, std::move(uploaded), 0}).first;
            gpuRouteBytes_ += bytes;
        }
        found->second.lastUse = ++gpuRouteAge_;
        return found->second.texture;
    };

    std::vector<PreviewRoutedDraw> next;
    next.reserve(result.draws.size());
    for (auto& draw : result.draws)
    {
        auto& routed = next.emplace_back();
        routed.cutoff = draw.cutoff;
        routed.diagnostic = std::move(draw.diagnostic);
        routed.sources = std::move(draw.sources);

        // BaseColor + Opacity merged into unified BaseTexture RGBA.
        const auto& baseImg = draw.images[RouteBase];
        const auto& opImg = draw.images[RouteOpacity];
        const bool opIsConstantOne = !opImg || (opImg->width == 1 && opImg->height == 1 &&
            !opImg->pixels.empty() && halfToFloat(opImg->pixels[0]) >= 0.999f);
        if (baseImg)
        {
            const std::string baseKey = opIsConstantOne
                ? ("b:" + ptrKey(baseImg.get()))
                : ("bo:" + ptrKey(baseImg.get()) + ":" + ptrKey(opImg.get()));
            routed.images[RouteBase] = getOrUpload(baseKey, [&](std::size_t& outBytes) -> std::unique_ptr<Aurora::Texture> {
                Aurora::Texture::Desc desc{};
                desc.nDepth = desc.nMipLevels = 1;
                desc.nFormat = Aurora::Surface::FMT_A16B16G16R16F;
                if (opIsConstantOne)
                {
                    desc.nWidth = baseImg->width;
                    desc.nHeight = baseImg->height;
                    outBytes = baseImg->pixels.size() * sizeof(std::uint16_t);
                    return Aurora::GRenderDevice->CreateTexture2D(desc,
                        {baseImg->pixels.data(), outBytes, static_cast<unsigned>(baseImg->width * 4u * sizeof(std::uint16_t))});
                }
                const unsigned outW = (std::max)(baseImg->width, opImg->width);
                const unsigned outH = (std::max)(baseImg->height, opImg->height);
                desc.nWidth = outW;
                desc.nHeight = outH;
                std::vector<std::uint16_t> merged(static_cast<std::size_t>(outW) * outH * 4u);
                for (unsigned y = 0; y < outH; ++y)
                {
                    for (unsigned x = 0; x < outW; ++x)
                    {
                        const unsigned sx = (std::min)(baseImg->width - 1, (x * baseImg->width) / outW);
                        const unsigned sy = (std::min)(baseImg->height - 1, (y * baseImg->height) / outH);
                        const std::size_t srcIdx = (static_cast<std::size_t>(sy) * baseImg->width + sx) * baseImg->channels;
                        const std::size_t dstIdx = (static_cast<std::size_t>(y) * outW + x) * 4u;
                        merged[dstIdx + 0] = baseImg->pixels[srcIdx + 0];
                        merged[dstIdx + 1] = baseImg->channels > 1 ? baseImg->pixels[srcIdx + 1] : baseImg->pixels[srcIdx + 0];
                        merged[dstIdx + 2] = baseImg->channels > 2 ? baseImg->pixels[srcIdx + 2] : baseImg->pixels[srcIdx + 0];
                        merged[dstIdx + 3] = floatToHalf(std::clamp(sampleScalarNearest(opImg.get(), x, y, outW, outH), 0.0f, 1.0f));
                    }
                }
                outBytes = merged.size() * sizeof(std::uint16_t);
                return Aurora::GRenderDevice->CreateTexture2D(desc,
                    {merged.data(), outBytes, static_cast<unsigned>(outW * 4u * sizeof(std::uint16_t))});
            }, "baseColor");
            if (!routed.images[RouteBase])
                return false;
        }

        // Normal encoded to UNORM [0,1] tangent space (matches DecodeTangentNormal).
        if (const auto& nrmImg = draw.images[RouteNormal])
        {
            routed.images[RouteNormal] = getOrUpload("n:" + ptrKey(nrmImg.get()),
                [&](std::size_t& outBytes) -> std::unique_ptr<Aurora::Texture> {
                std::vector<std::uint16_t> encoded(static_cast<std::size_t>(nrmImg->width) * nrmImg->height * 4u);
                for (std::size_t i = 0; i < static_cast<std::size_t>(nrmImg->width) * nrmImg->height; ++i)
                {
                    const std::size_t srcIdx = i * nrmImg->channels;
                    const float nx = halfToFloat(nrmImg->pixels[srcIdx + 0]);
                    const float ny = nrmImg->channels > 1 ? halfToFloat(nrmImg->pixels[srcIdx + 1]) : 0.0f;
                    const float nz = nrmImg->channels > 2 ? halfToFloat(nrmImg->pixels[srcIdx + 2]) : 1.0f;
                    encoded[i * 4 + 0] = floatToHalf(std::clamp(nx * 0.5f + 0.5f, 0.0f, 1.0f));
                    encoded[i * 4 + 1] = floatToHalf(std::clamp(ny * 0.5f + 0.5f, 0.0f, 1.0f));
                    encoded[i * 4 + 2] = floatToHalf(std::clamp(nz * 0.5f + 0.5f, 0.0f, 1.0f));
                    encoded[i * 4 + 3] = floatToHalf(1.0f);
                }
                Aurora::Texture::Desc desc{};
                desc.nWidth = nrmImg->width;
                desc.nHeight = nrmImg->height;
                desc.nDepth = desc.nMipLevels = 1;
                desc.nFormat = Aurora::Surface::FMT_A16B16G16R16F;
                outBytes = encoded.size() * sizeof(std::uint16_t);
                return Aurora::GRenderDevice->CreateTexture2D(desc,
                    {encoded.data(), outBytes, static_cast<unsigned>(nrmImg->width * 4u * sizeof(std::uint16_t))});
            }, "normal");
            if (!routed.images[RouteNormal])
                return false;
        }

        // Unified ORM (R=AO, G=Roughness, B=Metallic).
        {
            const auto& aoImg = draw.images[RouteAo];
            const auto& roughImg = draw.images[RouteRoughness];
            const auto& metImg = draw.images[RouteMetallic];
            const std::string ormKey = "orm:" + ptrKey(aoImg.get()) + ":" + ptrKey(roughImg.get()) + ":" + ptrKey(metImg.get());
            routed.orm = getOrUpload(ormKey, [&](std::size_t& outBytes) -> std::unique_ptr<Aurora::Texture> {
                unsigned outW = 1, outH = 1;
                for (const auto* src : {aoImg.get(), roughImg.get(), metImg.get()})
                {
                    if (src)
                    {
                        outW = (std::max)(outW, src->width);
                        outH = (std::max)(outH, src->height);
                    }
                }
                std::vector<std::uint8_t> orm(static_cast<std::size_t>(outW) * outH * 4u, 255);
                for (unsigned y = 0; y < outH; ++y)
                {
                    for (unsigned x = 0; x < outW; ++x)
                    {
                        const std::size_t dstIdx = (static_cast<std::size_t>(y) * outW + x) * 4u;
                        const float a = aoImg ? sampleScalarNearest(aoImg.get(), x, y, outW, outH) : 1.0f;
                        const float r = roughImg ? sampleScalarNearest(roughImg.get(), x, y, outW, outH) : 0.5f;
                        const float m = metImg ? sampleScalarNearest(metImg.get(), x, y, outW, outH) : 0.0f;
                        orm[dstIdx + 0] = static_cast<std::uint8_t>(std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f));
                        orm[dstIdx + 1] = static_cast<std::uint8_t>(std::lround(std::clamp(r, 0.0f, 1.0f) * 255.0f));
                        orm[dstIdx + 2] = static_cast<std::uint8_t>(std::lround(std::clamp(m, 0.0f, 1.0f) * 255.0f));
                        orm[dstIdx + 3] = 255;
                    }
                }
                Aurora::Texture::Desc desc{};
                desc.nWidth = outW;
                desc.nHeight = outH;
                desc.nDepth = desc.nMipLevels = 1;
                desc.nFormat = Aurora::Surface::FMT_R8G8B8A8;
                outBytes = orm.size();
                return Aurora::GRenderDevice->CreateTexture2D(desc, {orm.data(), outBytes, outW * 4u});
            }, "orm");
            if (!routed.orm)
                return false;
        }

        // Emissive
        if (const auto& emImg = draw.images[RouteEmissive])
        {
            routed.images[RouteEmissive] = getOrUpload("e:" + ptrKey(emImg.get()),
                [&](std::size_t& outBytes) -> std::unique_ptr<Aurora::Texture> {
                Aurora::Texture::Desc desc{};
                desc.nWidth = emImg->width;
                desc.nHeight = emImg->height;
                desc.nDepth = desc.nMipLevels = 1;
                desc.nFormat = Aurora::Surface::FMT_A16B16G16R16F;
                outBytes = emImg->pixels.size() * sizeof(std::uint16_t);
                return Aurora::GRenderDevice->CreateTexture2D(desc,
                    {emImg->pixels.data(), outBytes, static_cast<unsigned>(emImg->width * 4u * sizeof(std::uint16_t))});
            }, "emissive");
            if (!routed.images[RouteEmissive])
                return false;
        }
    }
    constexpr std::size_t budget = 128u * 1024u * 1024u;
    while (gpuRouteBytes_ > budget && !gpuRouteCache_.empty())
    {
        const auto victim = std::min_element(gpuRouteCache_.begin(), gpuRouteCache_.end(),
            [](const auto& a, const auto& b) { return a.second.lastUse < b.second.lastUse; });
        gpuRouteBytes_ -= victim->second.bytes;
        gpuRouteCache_.erase(victim);
    }
    draws = std::move(next);
    error.clear();
    return true;
}

bool PreviewSession::ApplyRouteResult(TextureRouteResult result, std::string& error)
{
    const bool deviceChanged = routeDevice_ != Aurora::GRenderDevice->GetDeviceGeneration();
    std::vector<PreviewRoutedDraw> next;
    if (!UploadRoutes(std::move(result), next, error))
        return false;
    auto& model = *model_;
    if (deviceChanged)
    {
        auto uploaded = UploadGeometry(model, model.scene.ranges, vertexFactory_, error);
        if (!uploaded)
            return false;
        model.staticGeometry = std::move(uploaded.staticGeometry);
        model.skinnedGeometry = std::move(uploaded.skinnedGeometry);
        model.nodeBoneOffsets = std::move(uploaded.nodeBoneOffsets);
        model.boneBounds = std::move(uploaded.boneBounds);
        model.staticDisplayBounds = uploaded.staticDisplayBounds;
        model.skinnedRevision = 0;
        UpdateSkeletonPose(model, model.pose.joints);
    }
    model.routedDraws = std::move(next);
    return true;
}

void PreviewSession::UpdateTextureRoutes()
{
    if (!routeTextures_)
        return;
    try
    {
        if (routeJob_.valid() && routeJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            auto result = routeJob_.get();
            if (model_ && routeJobRevision_ == routeRevision_)
                ApplyRouteResult(std::move(result), routeError_);
        }
        if (!model_ || routeJob_.valid())
            return;
        if (routeRequest_ == routeRevision_ && routeDevice_ != Aurora::GRenderDevice->GetDeviceGeneration())
            ++routeRevision_;
        if (routeRequest_ == routeRevision_)
            return;
        routeRequest_ = routeJobRevision_ = routeRevision_;
        auto input = MakeRouteRequest(*model_);
        routeError_.clear();
        routeJob_ = std::async(std::launch::async, [cache = cpuRouteCache_, input = std::move(input)] {
            return cache->Generate(input);
        });
    }
    catch (const std::exception& failure)
    {
        routeError_ = failure.what();
    }
}

void PreviewSession::AlignView(PreviewAxis axis)
{
    orbit.Align(axis);
    modelRotation = Aurora::Quaternionf::IDENTITY;
}

void PreviewSession::ResetAnimation()
{
    if (scanCancelled_)
        *scanCancelled_ = true;
    ++modelVersion_;
    ++selectionVersion_;
    scanRequested_ = model_ && model_->scene.rig;
    bakeRequested_ = false;
    playing_ = false;
    catalog_ = {};
    selectedAnimation_.reset();
    animationError_.clear();
    player_ = {};
    palette_.clear();
}

void PreviewSession::MarkSkinned()
{
    if (model_)
    {
        UpdateSkeletonPose(*model_, model_->pose.joints);
        model_->skinnedRevision = model_->poseRevision;
    }
}

Aurora::Animation::PlaybackMode PreviewSession::PlaybackMode() const
{
    return loop_ ? Aurora::Animation::PlaybackMode::Loop : Aurora::Animation::PlaybackMode::Once;
}

void PreviewSession::SelectAnimation(std::size_t index)
{
    if (index >= catalog_.clips.size() || (selectedAnimation_ == index && (AnimationReady() || LoadingAnimation())))
        return;
    selectedAnimation_ = index;
    ++selectionVersion_;
    bakeRequested_ = true;
    animationError_.clear();
}

bool PreviewSession::ApplyPose(const Aurora::Animation::AnimationPlayer& player)
{
    using namespace Aurora;
    auto& model = *model_;
    if (!model.skinnedGeometry)
    {
        animationError_ = "The active model has no GPU skinning geometry.";
        return false;
    }
    std::vector<Matrix4f> worldBones;
    std::vector<Matrix4f> gpuBones;
    worldBones.reserve(model.skinnedGeometry->BoneCount());
    gpuBones.reserve(model.skinnedGeometry->BoneCount());
    for (std::size_t i = 0; i < model.scene.nodes.size(); ++i)
    {
        const auto& skin = model.scene.nodes[i].skin;
        if (!skin)
            continue;
        if (!Animation::BuildSkinMatrices(*skin->binding, *model.scene.rig->skeleton,
            player.JointMatrices(), palette_))
        {
            animationError_ = "Animation does not match the current skin binding.";
            return false;
        }
        for (const auto& matrix : palette_)
        {
            worldBones.push_back(matrix);
            Matrix4f shifted = matrix;
            shifted._41 = static_cast<float>(static_cast<double>(shifted._41) -
                model.scene.vertexOrigin[0] - model.center[0]);
            shifted._42 = static_cast<float>(static_cast<double>(shifted._42) -
                model.scene.vertexOrigin[1] - model.center[1]);
            shifted._43 = static_cast<float>(static_cast<double>(shifted._43) -
                model.scene.vertexOrigin[2] - model.center[2]);
            gpuBones.push_back(shifted);
        }
    }
    if (gpuBones.size() != model.skinnedGeometry->BoneCount())
    {
        animationError_ = "Skin bone matrix count does not match the uploaded geometry.";
        return false;
    }
    model.pose = {std::move(worldBones), std::move(gpuBones), player.JointMatrices()};
    model.displayBounds = model.staticDisplayBounds;
    const float invRadius = static_cast<float>(1.0 / model.radius);
    for (const auto& entry : model.boneBounds)
    {
        const auto transformed = TransformPreviewBounds(entry.local, model.pose.gpuBones[entry.boneIndex]);
        model.displayBounds.Merge(transformed.vMin * invRadius);
        model.displayBounds.Merge(transformed.vMax * invRadius);
    }
    ++model.poseRevision;
    return true;
}

void PreviewSession::PollAnimationJobs()
{
    using namespace std::chrono_literals;
    if (scan_.valid() && scan_.wait_for(0s) == std::future_status::ready)
    {
        try
        {
            auto result = scan_.get();
            if (scanModel_ == modelVersion_)
                catalog_ = std::move(result);
        }
        catch (const std::exception& failure)
        {
            if (scanModel_ == modelVersion_)
                catalog_.error = failure.what();
        }
    }
    if (scanRequested_ && !scan_.valid())
    {
        scanRequested_ = false;
        scanModel_ = modelVersion_;
        try
        {
            scanCancelled_ = std::make_shared<std::atomic_bool>(false);
            scan_ = std::async(std::launch::async,
                [path = model_->path, rig = model_->scene.rig, cancelled = scanCancelled_] {
                    return ScanFbxClips(path, *rig, *cancelled);
                });
        }
        catch (const std::exception& failure)
        {
            catalog_.error = failure.what();
        }
    }
    if (bake_.valid() && bake_.wait_for(0s) == std::future_status::ready)
    {
        try
        {
            auto result = bake_.get();
            if (bakeSelection_ == selectionVersion_)
            {
                animationError_ = std::move(result.error);
                Aurora::Animation::AnimationPlayer next;
                if (next.Play(std::move(result.clip), PlaybackMode()) && ApplyPose(next))
                {
                    player_ = std::move(next);
                    readySelection_ = selectionVersion_;
                    playing_ = playing_ && AnimationDuration() > 0.0;
                }
                else
                    playing_ = false;
            }
        }
        catch (const std::exception& failure)
        {
            if (bakeSelection_ == selectionVersion_)
            {
                animationError_ = failure.what();
                playing_ = false;
            }
        }
    }
    if (bakeRequested_ && !bake_.valid())
    {
        bakeRequested_ = false;
        bakeSelection_ = selectionVersion_;
        try
        {
            bake_ = std::async(std::launch::async,
                [info = catalog_.clips[*selectedAnimation_], rig = model_->scene.rig] {
                    BakedClip result;
                    result.clip = LoadFbxClip(info, *rig, result.error);
                    return result;
                });
        }
        catch (const std::exception& failure)
        {
            animationError_ = failure.what();
            playing_ = false;
        }
    }
}

void PreviewSession::UpdateAnimation(double seconds)
{
    PollAnimationJobs();
    if (playing_ && AnimationReady() && seconds > 0.0 && player_.Update(seconds))
        playing_ = ApplyPose(player_) && !player_.Finished();
}

void PreviewSession::SeekAnimation(double seconds)
{
    if (AnimationReady() && player_.Seek(seconds) && !ApplyPose(player_))
        playing_ = false;
}

void PreviewSession::TogglePlayback()
{
    if (LoadingAnimation())
    {
        playing_ = !playing_;
        return;
    }
    if (!AnimationReady())
        return;
    if (!playing_ && player_.Finished())
        RestartAnimation();
    else
        playing_ = !playing_ && player_.Clip()->Duration() > 0.0;
}

void PreviewSession::RestartAnimation()
{
    if (!AnimationReady())
        return;
    player_.Play(player_.Clip(), PlaybackMode());
    playing_ = ApplyPose(player_) && player_.Clip()->Duration() > 0.0;
}

void PreviewSession::SetAnimationLoop(bool loop)
{
    loop_ = loop;
    player_.SetMode(PlaybackMode());
}

} // namespace FbxViewer
