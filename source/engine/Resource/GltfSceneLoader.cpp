#include "Core/stdheader.h"
#include "Resource/GltfSceneLoader.h"
#include "Math/MathFunction.h"
#include "Scene/TangentSpace.h"

#define TINYGLTF_NO_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include "tiny_gltf.h"
#include "stb/stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <unordered_set>

namespace Aurora
{
namespace
{

namespace Anim = Aurora::Animation;

// Right-handed Y-up (glTF) -> Right-handed Z-up (Aurora: +X right, -Y forward, +Z up)
// Equivalent to +90 deg rotation around +X: (x, y, z) -> (x, -z, y), det = +1.
Vector3f GltfToAuroraVec3(const Vector3f& v)
{
    return {v.x, -v.z, v.y};
}

Vector4f GltfToAuroraTangent(const Vector4f& t)
{
    return {t.x, -t.z, t.y, t.w};
}

Quaternionf GltfToAuroraQuat(const Quaternionf& q)
{
    Quaternionf out(q.w, q.x, -q.z, q.y);
    const float len = out.Length();
    if (len > 0.0f && std::isfinite(len))
        out /= len;
    else
        out = Quaternionf::IDENTITY;
    return out;
}

Matrix4f GltfToAuroraMatrix(const Matrix4f& m)
{
    // Basis change C = [[1,0,0,0],[0,0,1,0],[0,-1,0,0],[0,0,0,1]], v' = v * C
    // M' = C^T * M * C
    static const Matrix4f C(
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, -1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
    static const Matrix4f CT(
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, -1.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
    Matrix4f tmp, out;
    MatrixMultiply(tmp, CT, m);
    MatrixMultiply(out, tmp, C);
    return out;
}

bool DecodeGltfImageWithStb(tinygltf::Image* image, const int /*image_idx*/, std::string* err,
    std::string* /*warn*/, int req_width, int req_height, const unsigned char* bytes, int size, void* /*user_data*/)
{
    if (!image || !bytes || size <= 0)
    {
        if (err)
            *err = "Empty image bytes in glTF.";
        return false;
    }
    int w = 0, h = 0, comp = 0;
    stbi_uc* pixels = stbi_load_from_memory(bytes, size, &w, &h, &comp, 4);
    if (!pixels || w <= 0 || h <= 0)
    {
        if (pixels)
            stbi_image_free(pixels);
        if (err)
            *err = "stb_image failed to decode embedded glTF image.";
        return false;
    }
    if ((req_width > 0 && w != req_width) || (req_height > 0 && h != req_height))
    {
        stbi_image_free(pixels);
        if (err)
            *err = "Decoded image dimensions do not match glTF request.";
        return false;
    }
    image->width = w;
    image->height = h;
    image->component = 4;
    image->bits = 8;
    image->pixel_type = TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE;
    image->image.assign(pixels, pixels + static_cast<std::size_t>(w) * h * 4);
    stbi_image_free(pixels);
    return true;
}

bool LoadModelFromFile(const std::filesystem::path& path, tinygltf::Model& model, std::string& error)
{
    tinygltf::TinyGLTF loader;
    loader.SetImageLoader(DecodeGltfImageWithStb, nullptr);

    std::string ext = path.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    std::string warn;
    std::string loadErr;
    const std::string filepath = path.u8string();
    const bool ok = (ext == ".glb")
        ? loader.LoadBinaryFromFile(&model, &loadErr, &warn, filepath)
        : loader.LoadASCIIFromFile(&model, &loadErr, &warn, filepath);
    if (!ok)
    {
        error = loadErr.empty() ? "Failed to parse glTF file." : loadErr;
        return false;
    }
    return true;
}

const uint8_t* AccessorPtr(const tinygltf::Model& model, const tinygltf::Accessor& acc, std::size_t& outStride,
    std::size_t defaultStride)
{
    if (acc.bufferView < 0 || static_cast<std::size_t>(acc.bufferView) >= model.bufferViews.size())
        return nullptr;
    const auto& bv = model.bufferViews[acc.bufferView];
    if (bv.buffer < 0 || static_cast<std::size_t>(bv.buffer) >= model.buffers.size())
        return nullptr;
    const auto& buf = model.buffers[bv.buffer];
    outStride = bv.byteStride ? bv.byteStride : defaultStride;
    const std::size_t offset = bv.byteOffset + acc.byteOffset;
    if (offset >= buf.data.size())
        return nullptr;
    return buf.data.data() + offset;
}

bool ReadScalarIndices(const tinygltf::Model& model, int accessorIndex, std::vector<std::uint32_t>& out,
    std::string& error)
{
    if (accessorIndex < 0 || static_cast<std::size_t>(accessorIndex) >= model.accessors.size())
    {
        error = "Invalid index accessor.";
        return false;
    }
    const auto& acc = model.accessors[accessorIndex];
    if (acc.sparse.isSparse || acc.type != TINYGLTF_TYPE_SCALAR)
    {
        error = "Unsupported sparse or non-scalar indices.";
        return false;
    }
    const int compSize = tinygltf::GetComponentSizeInBytes(static_cast<std::uint32_t>(acc.componentType));
    if (compSize != 1 && compSize != 2 && compSize != 4)
    {
        error = "Unsupported index component type.";
        return false;
    }
    std::size_t stride = 0;
    const uint8_t* base = AccessorPtr(model, acc, stride, static_cast<std::size_t>(compSize));
    if (!base)
    {
        error = "Invalid index buffer view.";
        return false;
    }
    out.resize(acc.count);
    for (std::size_t i = 0; i < acc.count; ++i)
    {
        const uint8_t* p = base + i * stride;
        if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE)
            out[i] = *p;
        else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT)
        {
            uint16_t v = 0;
            std::memcpy(&v, p, sizeof(v));
            out[i] = v;
        }
        else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT)
        {
            uint32_t v = 0;
            std::memcpy(&v, p, sizeof(v));
            out[i] = v;
        }
        else
        {
            error = "Unsupported index component type.";
            return false;
        }
    }
    return true;
}

bool ReadFloatVec(const tinygltf::Model& model, const tinygltf::Accessor& acc, int expectedType,
    int components, std::vector<float>& out, std::string& error)
{
    if (acc.sparse.isSparse || acc.type != expectedType)
    {
        error = "Unsupported sparse or mismatched accessor type.";
        return false;
    }
    const int compSize = tinygltf::GetComponentSizeInBytes(static_cast<std::uint32_t>(acc.componentType));
    std::size_t stride = 0;
    const uint8_t* base = AccessorPtr(model, acc, stride, static_cast<std::size_t>(compSize * components));
    if (!base)
    {
        error = "Invalid accessor buffer view.";
        return false;
    }

    out.resize(acc.count * static_cast<std::size_t>(components));
    for (std::size_t i = 0; i < acc.count; ++i)
    {
        const uint8_t* p = base + i * stride;
        for (int c = 0; c < components; ++c)
        {
            float value = 0.0f;
            if (acc.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT)
            {
                std::memcpy(&value, p + c * 4, 4);
            }
            else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_DOUBLE)
            {
                double d = 0.0;
                std::memcpy(&d, p + c * 8, 8);
                value = static_cast<float>(d);
            }
            else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE)
            {
                value = acc.normalized ? (p[c] / 255.0f) : static_cast<float>(p[c]);
            }
            else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_BYTE)
            {
                const auto s = static_cast<int8_t>(p[c]);
                value = acc.normalized ? (std::max)(s / 127.0f, -1.0f) : static_cast<float>(s);
            }
            else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT)
            {
                uint16_t u = 0;
                std::memcpy(&u, p + c * 2, 2);
                value = acc.normalized ? (u / 65535.0f) : static_cast<float>(u);
            }
            else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_SHORT)
            {
                int16_t s = 0;
                std::memcpy(&s, p + c * 2, 2);
                value = acc.normalized ? (std::max)(s / 32767.0f, -1.0f) : static_cast<float>(s);
            }
            else
            {
                error = "Unsupported accessor component type.";
                return false;
            }
            out[i * static_cast<std::size_t>(components) + static_cast<std::size_t>(c)] = value;
        }
    }
    return true;
}

bool ReadJoints4(const tinygltf::Model& model, const tinygltf::Accessor& acc, std::vector<std::array<uint32_t, 4>>& out,
    std::string& error)
{
    if (acc.sparse.isSparse || acc.type != TINYGLTF_TYPE_VEC4)
    {
        error = "JOINTS_0 must be non-sparse VEC4.";
        return false;
    }
    const int compSize = tinygltf::GetComponentSizeInBytes(static_cast<std::uint32_t>(acc.componentType));
    std::size_t stride = 0;
    const uint8_t* base = AccessorPtr(model, acc, stride, static_cast<std::size_t>(compSize * 4));
    if (!base)
    {
        error = "Invalid JOINTS_0 buffer view.";
        return false;
    }
    out.resize(acc.count);
    for (std::size_t i = 0; i < acc.count; ++i)
    {
        const uint8_t* p = base + i * stride;
        for (int c = 0; c < 4; ++c)
        {
            if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE)
                out[i][c] = p[c];
            else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT)
            {
                uint16_t v = 0;
                std::memcpy(&v, p + c * 2, 2);
                out[i][c] = v;
            }
            else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT)
            {
                uint32_t v = 0;
                std::memcpy(&v, p + c * 4, 4);
                out[i][c] = v;
            }
            else
            {
                error = "Unsupported JOINTS_0 component type.";
                return false;
            }
        }
    }
    return true;
}

void DecomposeMatrixTrs(const Matrix4f& m, Vector3f& translation, Quaternionf& rotation, Vector3f& scale)
{
    translation = Vector3f(m._41, m._42, m._43);
    Vector3f x(m._11, m._12, m._13);
    Vector3f y(m._21, m._22, m._23);
    Vector3f z(m._31, m._32, m._33);
    scale.x = x.Length();
    scale.y = y.Length();
    scale.z = z.Length();
    if (scale.x > 1e-8f) x /= scale.x; else x = Vector3f::UNIT_X;
    if (scale.y > 1e-8f) y /= scale.y; else y = Vector3f::UNIT_Y;
    if (scale.z > 1e-8f) z /= scale.z; else z = Vector3f::UNIT_Z;
    if (x.Cross(y).Dot(z) < 0.0f)
    {
        scale.x = -scale.x;
        x = -x;
    }
    Matrix4f rotMat(
        x.x, x.y, x.z, 0.0f,
        y.x, y.y, y.z, 0.0f,
        z.x, z.y, z.z, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
    QuaternionFromRotationMatrix(rotation, rotMat);
    rotation.Normalize();
}

Anim::LocalTransform ReadNodeLocalTransformAurora(const tinygltf::Node& node)
{
    Anim::LocalTransform local;
    if (node.matrix.size() == 16)
    {
        Matrix4f gltfMat;
        for (int i = 0; i < 16; ++i)
            gltfMat.m[i] = static_cast<float>(node.matrix[i]);
        const Matrix4f auroraMat = GltfToAuroraMatrix(gltfMat);
        DecomposeMatrixTrs(auroraMat, local.translation, local.rotation, local.scale);
        return local;
    }
    if (node.translation.size() == 3)
    {
        local.translation = GltfToAuroraVec3(Vector3f(
            static_cast<float>(node.translation[0]),
            static_cast<float>(node.translation[1]),
            static_cast<float>(node.translation[2])));
    }
    if (node.rotation.size() == 4)
    {
        local.rotation = GltfToAuroraQuat(Quaternionf(
            static_cast<float>(node.rotation[3]),
            static_cast<float>(node.rotation[0]),
            static_cast<float>(node.rotation[1]),
            static_cast<float>(node.rotation[2])));
    }
    if (node.scale.size() == 3)
    {
        // Transform non-negative scale axes: (sx, sy, sz) -> (sx, sz, sy)
        local.scale = Vector3f(
            static_cast<float>(node.scale[0]),
            static_cast<float>(node.scale[2]),
            static_cast<float>(node.scale[1]));
    }
    return local;
}

struct NodeHierarchy
{
    std::shared_ptr<const Anim::Skeleton> skeleton;
    std::vector<int> jointByNode;
    std::vector<int> nodeByJoint;
};

bool BuildSkeletonFromModel(const tinygltf::Model& model, NodeHierarchy& out, std::string& error)
{
    const std::size_t nodeCount = model.nodes.size();
    if (nodeCount == 0)
    {
        error = "glTF model has no nodes.";
        return false;
    }
    std::vector<int> parentByNode(nodeCount, -1);
    for (std::size_t i = 0; i < nodeCount; ++i)
    {
        for (int child : model.nodes[i].children)
        {
            if (child >= 0 && static_cast<std::size_t>(child) < nodeCount)
                parentByNode[child] = static_cast<int>(i);
        }
    }

    std::vector<int> order;
    order.reserve(nodeCount);
    std::vector<bool> visited(nodeCount, false);
    const auto visit = [&](const auto& self, int nodeIdx) -> void
    {
        if (nodeIdx < 0 || static_cast<std::size_t>(nodeIdx) >= nodeCount || visited[nodeIdx])
            return;
        if (parentByNode[nodeIdx] >= 0 && !visited[parentByNode[nodeIdx]])
            self(self, parentByNode[nodeIdx]);
        visited[nodeIdx] = true;
        order.push_back(nodeIdx);
    };
    for (std::size_t i = 0; i < nodeCount; ++i)
        visit(visit, static_cast<int>(i));

    out.jointByNode.assign(nodeCount, -1);
    out.nodeByJoint.resize(order.size(), -1);
    std::vector<Anim::Joint> joints;
    joints.reserve(order.size());

    for (int nodeIdx : order)
    {
        const int parentNode = parentByNode[nodeIdx];
        const int parentJoint = parentNode >= 0 ? out.jointByNode[parentNode] : -1;
        const int jointIdx = static_cast<int>(joints.size());
        out.jointByNode[nodeIdx] = jointIdx;
        out.nodeByJoint[jointIdx] = nodeIdx;

        const auto& node = model.nodes[nodeIdx];
        std::string name = node.name.empty() ? ("node_" + std::to_string(nodeIdx)) : node.name;
        joints.push_back({parentJoint, std::move(name), ReadNodeLocalTransformAurora(node)});
    }

    out.skeleton = Anim::Skeleton::Create(std::move(joints), error);
    return static_cast<bool>(out.skeleton);
}

bool LoadAnimationsFromModel(const tinygltf::Model& model, const NodeHierarchy& hierarchy,
    std::vector<Anim::NamedAnimationClip>& outClips, std::string& error)
{
    const std::size_t jointCount = hierarchy.skeleton->Joints().size();
    for (std::size_t a = 0; a < model.animations.size(); ++a)
    {
        const auto& anim = model.animations[a];
        double maxDuration = 0.0;
        std::vector<Anim::JointTrack> tracks(jointCount);

        for (const auto& channel : anim.channels)
        {
            if (channel.target_node < 0 ||
                static_cast<std::size_t>(channel.target_node) >= hierarchy.jointByNode.size())
                continue;
            const int joint = hierarchy.jointByNode[channel.target_node];
            if (joint < 0)
                continue;
            if (channel.sampler < 0 || static_cast<std::size_t>(channel.sampler) >= anim.samplers.size())
                continue;

            const auto& sampler = anim.samplers[channel.sampler];
            if (sampler.input < 0 || sampler.output < 0 ||
                static_cast<std::size_t>(sampler.input) >= model.accessors.size() ||
                static_cast<std::size_t>(sampler.output) >= model.accessors.size())
                continue;

            std::vector<float> times;
            if (!ReadFloatVec(model, model.accessors[sampler.input], TINYGLTF_TYPE_SCALAR, 1, times, error))
                return false;
            if (times.empty())
                continue;

            const bool isCubic = sampler.interpolation == "CUBICSPLINE";
            const int strideMultiplier = isCubic ? 3 : 1;
            const int valueOffset = isCubic ? 1 : 0;

            const auto& outAcc = model.accessors[sampler.output];
            if (channel.target_path == "translation" || channel.target_path == "scale")
            {
                std::vector<float> values;
                if (!ReadFloatVec(model, outAcc, TINYGLTF_TYPE_VEC3, 3, values, error))
                    return false;
                if (values.size() < times.size() * strideMultiplier * 3)
                    continue;
                auto& dst = (channel.target_path == "translation") ? tracks[joint].translations : tracks[joint].scales;
                dst.clear();
                double lastTime = -1.0;
                for (std::size_t k = 0; k < times.size(); ++k)
                {
                    const double t = (std::max)(0.0, static_cast<double>(times[k]));
                    if (t <= lastTime)
                        continue;
                    lastTime = t;
                    maxDuration = (std::max)(maxDuration, t);
                    const std::size_t idx = (k * strideMultiplier + valueOffset) * 3;
                    const Vector3f raw(values[idx], values[idx + 1], values[idx + 2]);
                    const Vector3f auroraVal = (channel.target_path == "translation")
                        ? GltfToAuroraVec3(raw)
                        : Vector3f(raw.x, raw.z, raw.y);
                    dst.push_back({t, auroraVal});
                }
            }
            else if (channel.target_path == "rotation")
            {
                std::vector<float> values;
                if (!ReadFloatVec(model, outAcc, TINYGLTF_TYPE_VEC4, 4, values, error))
                    return false;
                if (values.size() < times.size() * strideMultiplier * 4)
                    continue;
                auto& dst = tracks[joint].rotations;
                dst.clear();
                double lastTime = -1.0;
                for (std::size_t k = 0; k < times.size(); ++k)
                {
                    const double t = (std::max)(0.0, static_cast<double>(times[k]));
                    if (t <= lastTime)
                        continue;
                    lastTime = t;
                    maxDuration = (std::max)(maxDuration, t);
                    const std::size_t idx = (k * strideMultiplier + valueOffset) * 4;
                    const Quaternionf raw(values[idx + 3], values[idx], values[idx + 1], values[idx + 2]);
                    dst.push_back({t, GltfToAuroraQuat(raw)});
                }
            }
        }

        auto clip = Anim::AnimationClip::Create(hierarchy.skeleton, maxDuration, std::move(tracks), error);
        if (!clip)
            return false;

        std::string name = anim.name.empty() ? ("Anim_" + std::to_string(a)) : anim.name;
        outClips.push_back({std::move(name), {}, std::move(clip), jointCount});
    }
    return true;
}

} // namespace

bool LoadGltfSkinnedScene(const std::filesystem::path& path, GltfSkinnedScene& outScene, std::string& error)
{
    outScene = {};
    error.clear();

    tinygltf::Model model;
    if (!LoadModelFromFile(path, model, error))
        return false;

    NodeHierarchy hierarchy;
    if (!BuildSkeletonFromModel(model, hierarchy, error))
        return false;
    outScene.skeleton = hierarchy.skeleton;

    // Images
    outScene.images.resize(model.images.size());
    for (std::size_t i = 0; i < model.images.size(); ++i)
    {
        const auto& src = model.images[i];
        if (src.width > 0 && src.height > 0 && src.component == 4 &&
            src.image.size() >= static_cast<std::size_t>(src.width) * src.height * 4)
        {
            outScene.images[i].width = src.width;
            outScene.images[i].height = src.height;
            outScene.images[i].rgba = src.image;
        }
    }

    auto resolveTextureImage = [&](int textureIndex) -> int
    {
        if (textureIndex < 0 || static_cast<std::size_t>(textureIndex) >= model.textures.size())
            return -1;
        const int source = model.textures[textureIndex].source;
        if (source < 0 || static_cast<std::size_t>(source) >= outScene.images.size())
            return -1;
        return outScene.images[source].rgba.empty() ? -1 : source;
    };

    // Materials
    outScene.materials.resize(model.materials.size());
    for (std::size_t i = 0; i < model.materials.size(); ++i)
    {
        const auto& src = model.materials[i];
        auto& dst = outScene.materials[i];
        dst.name = src.name;
        for (int c = 0; c < 4 && c < static_cast<int>(src.pbrMetallicRoughness.baseColorFactor.size()); ++c)
            dst.baseColorFactor[c] = static_cast<float>(src.pbrMetallicRoughness.baseColorFactor[c]);
        dst.metallicFactor = static_cast<float>(src.pbrMetallicRoughness.metallicFactor);
        dst.roughnessFactor = static_cast<float>(src.pbrMetallicRoughness.roughnessFactor);
        dst.baseColorImage = resolveTextureImage(src.pbrMetallicRoughness.baseColorTexture.index);
        dst.metallicRoughnessImage = resolveTextureImage(src.pbrMetallicRoughness.metallicRoughnessTexture.index);
        dst.normalImage = resolveTextureImage(src.normalTexture.index);
        dst.normalScale = static_cast<float>(src.normalTexture.scale);
        dst.occlusionImage = resolveTextureImage(src.occlusionTexture.index);
        dst.occlusionStrength = static_cast<float>(src.occlusionTexture.strength);
        for (int c = 0; c < 3 && c < static_cast<int>(src.emissiveFactor.size()); ++c)
            dst.emissiveFactor[c] = static_cast<float>(src.emissiveFactor[c]);
        dst.emissiveImage = resolveTextureImage(src.emissiveTexture.index);
        dst.doubleSided = src.doubleSided;
        if (src.alphaMode == "MASK")
        {
            dst.alphaMask = true;
            dst.alphaCutoff = static_cast<float>(src.alphaCutoff);
        }
    }

    // Build SkinBindings for each glTF skin
    std::vector<std::size_t> skinIndexToBinding(model.skins.size(), std::numeric_limits<std::size_t>::max());
    for (std::size_t s = 0; s < model.skins.size(); ++s)
    {
        const auto& skin = model.skins[s];
        if (skin.joints.empty())
            continue;

        std::vector<float> ibmFloats;
        if (skin.inverseBindMatrices >= 0 &&
            static_cast<std::size_t>(skin.inverseBindMatrices) < model.accessors.size())
        {
            if (!ReadFloatVec(model, model.accessors[skin.inverseBindMatrices], TINYGLTF_TYPE_MAT4, 16, ibmFloats, error))
                return false;
        }

        std::vector<Anim::SkinJoint> skinJoints;
        skinJoints.reserve(skin.joints.size());
        for (std::size_t j = 0; j < skin.joints.size(); ++j)
        {
            const int nodeIdx = skin.joints[j];
            if (nodeIdx < 0 || static_cast<std::size_t>(nodeIdx) >= hierarchy.jointByNode.size())
            {
                error = "Skin joint node index out of range.";
                return false;
            }
            const int jointIdx = hierarchy.jointByNode[nodeIdx];
            Matrix4f ibmAurora = Matrix4f::IDENTITY;
            if ((j + 1) * 16 <= ibmFloats.size())
            {
                Matrix4f ibmGltf;
                std::memcpy(ibmGltf.m, &ibmFloats[j * 16], 16 * sizeof(float));
                ibmAurora = GltfToAuroraMatrix(ibmGltf);
            }
            skinJoints.push_back({static_cast<std::size_t>(jointIdx), ibmAurora});
        }

        auto binding = Anim::SkinBinding::Create(outScene.skeleton, std::move(skinJoints), error);
        if (!binding)
            return false;
        skinIndexToBinding[s] = outScene.skinBindings.size();
        outScene.bindingBoneOffsets.push_back(outScene.totalSkinBones);
        outScene.totalSkinBones += binding->Joints().size();
        outScene.skinBindings.push_back(std::move(binding));
    }

    // Collect mesh nodes (if scenes exist traverse active/first scene, else all mesh nodes)
    std::vector<int> meshNodes;
    std::vector<bool> nodeVisited(model.nodes.size(), false);
    const auto collectNode = [&](const auto& self, int nodeIdx) -> void
    {
        if (nodeIdx < 0 || static_cast<std::size_t>(nodeIdx) >= model.nodes.size() || nodeVisited[nodeIdx])
            return;
        nodeVisited[nodeIdx] = true;
        if (model.nodes[nodeIdx].mesh >= 0)
            meshNodes.push_back(nodeIdx);
        for (int child : model.nodes[nodeIdx].children)
            self(self, child);
    };
    if (!model.scenes.empty())
    {
        const int sceneIdx = (model.defaultScene >= 0 && static_cast<std::size_t>(model.defaultScene) < model.scenes.size())
            ? model.defaultScene : 0;
        for (int rootNode : model.scenes[sceneIdx].nodes)
            collectNode(collectNode, rootNode);
    }
    else
    {
        for (std::size_t i = 0; i < model.nodes.size(); ++i)
            collectNode(collectNode, static_cast<int>(i));
    }

    // Build geometry & skinning inputs
    for (int nodeIdx : meshNodes)
    {
        const auto& node = model.nodes[nodeIdx];
        if (node.mesh < 0 || static_cast<std::size_t>(node.mesh) >= model.meshes.size())
            continue;
        const auto& mesh = model.meshes[node.mesh];

        std::size_t bindingIdx = 0;
        bool hasSkin = false;
        if (node.skin >= 0 && static_cast<std::size_t>(node.skin) < skinIndexToBinding.size() &&
            skinIndexToBinding[node.skin] != std::numeric_limits<std::size_t>::max())
        {
            bindingIdx = skinIndexToBinding[node.skin];
            hasSkin = true;
        }
        else
        {
            // Rigid mesh attached to node joint -> single-bone skin binding
            const int jointIdx = hierarchy.jointByNode[nodeIdx];
            std::vector<Anim::SkinJoint> rigidJoints{{static_cast<std::size_t>(jointIdx), Matrix4f::IDENTITY}};
            auto binding = Anim::SkinBinding::Create(outScene.skeleton, std::move(rigidJoints), error);
            if (!binding)
                return false;
            bindingIdx = outScene.skinBindings.size();
            outScene.bindingBoneOffsets.push_back(outScene.totalSkinBones);
            outScene.totalSkinBones += 1;
            outScene.skinBindings.push_back(std::move(binding));
        }
        const std::size_t boneOffset = outScene.bindingBoneOffsets[bindingIdx];
        const std::size_t bindingJointCount = outScene.skinBindings[bindingIdx]->Joints().size();

        for (const auto& prim : mesh.primitives)
        {
            if (prim.mode != TINYGLTF_MODE_TRIANGLES && prim.mode != -1)
                continue;
            const auto posIt = prim.attributes.find("POSITION");
            if (posIt == prim.attributes.end())
                continue;
            const auto& posAcc = model.accessors[posIt->second];
            if (posAcc.count == 0)
                continue;

            std::vector<float> posF;
            if (!ReadFloatVec(model, posAcc, TINYGLTF_TYPE_VEC3, 3, posF, error))
                return false;

            const std::size_t vertCount = posAcc.count;
            std::vector<float> nrmF(vertCount * 3, 0.0f);
            bool hasNormals = false;
            if (auto nIt = prim.attributes.find("NORMAL"); nIt != prim.attributes.end())
            {
                if (!ReadFloatVec(model, model.accessors[nIt->second], TINYGLTF_TYPE_VEC3, 3, nrmF, error))
                    return false;
                hasNormals = true;
            }
            else
            {
                for (std::size_t v = 0; v < vertCount; ++v)
                    nrmF[v * 3 + 1] = 1.0f;
            }

            std::vector<float> uvF(vertCount * 2, 0.0f);
            if (auto uvIt = prim.attributes.find("TEXCOORD_0"); uvIt != prim.attributes.end())
            {
                if (!ReadFloatVec(model, model.accessors[uvIt->second], TINYGLTF_TYPE_VEC2, 2, uvF, error))
                    return false;
            }

            std::vector<float> tanF;
            bool hasTangents = false;
            if (auto tanIt = prim.attributes.find("TANGENT"); tanIt != prim.attributes.end())
            {
                if (!ReadFloatVec(model, model.accessors[tanIt->second], TINYGLTF_TYPE_VEC4, 4, tanF, error))
                    return false;
                hasTangents = true;
            }

            std::vector<std::array<uint32_t, 4>> jointsData;
            std::vector<float> weightsData;
            bool primSkinned = false;
            if (hasSkin)
            {
                const auto jIt = prim.attributes.find("JOINTS_0");
                const auto wIt = prim.attributes.find("WEIGHTS_0");
                if (jIt != prim.attributes.end() && wIt != prim.attributes.end())
                {
                    if (!ReadJoints4(model, model.accessors[jIt->second], jointsData, error) ||
                        !ReadFloatVec(model, model.accessors[wIt->second], TINYGLTF_TYPE_VEC4, 4, weightsData, error))
                        return false;
                    primSkinned = true;
                }
            }

            std::vector<uint32_t> primIndices;
            if (prim.indices >= 0)
            {
                if (!ReadScalarIndices(model, prim.indices, primIndices, error))
                    return false;
            }
            else
            {
                primIndices.resize(vertCount);
                std::iota(primIndices.begin(), primIndices.end(), 0u);
            }
            if (primIndices.size() < 3 || (primIndices.size() % 3) != 0)
                continue;

            // Convert vertex attributes to Aurora Z-up
            std::vector<Vector3f> posA(vertCount);
            std::vector<Vector3f> nrmA(vertCount);
            std::vector<Vector2f> uvA(vertCount);
            std::vector<Vector4f> tanA(vertCount, Vector4f::ZERO);
            for (std::size_t v = 0; v < vertCount; ++v)
            {
                posA[v] = GltfToAuroraVec3(Vector3f(posF[v * 3], posF[v * 3 + 1], posF[v * 3 + 2]));
                nrmA[v] = GltfToAuroraVec3(Vector3f(nrmF[v * 3], nrmF[v * 3 + 1], nrmF[v * 3 + 2]));
                nrmA[v].Normalize();
                // Counteract TextureUv(uv) V-flip in routed-opacity.hlsli so glTF top-left images sample right-side up
                uvA[v] = Vector2f(uvF[v * 2], 1.0f - uvF[v * 2 + 1]);
                if (hasTangents)
                    tanA[v] = GltfToAuroraTangent(Vector4f(tanF[v * 4], tanF[v * 4 + 1], tanF[v * 4 + 2], tanF[v * 4 + 3]));
            }

            if (!hasNormals)
            {
                std::vector<Vector3f> accum(vertCount, Vector3f::ZERO);
                for (std::size_t t = 0; t + 2 < primIndices.size(); t += 3)
                {
                    const uint32_t i0 = primIndices[t], i1 = primIndices[t + 1], i2 = primIndices[t + 2];
                    if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) continue;
                    const Vector3f fn = (posA[i1] - posA[i0]).Cross(posA[i2] - posA[i0]);
                    accum[i0] += fn;
                    accum[i1] += fn;
                    accum[i2] += fn;
                }
                for (std::size_t v = 0; v < vertCount; ++v)
                {
                    if (accum[v].LengthSQ() > 1e-12f)
                    {
                        accum[v].Normalize();
                        nrmA[v] = accum[v];
                    }
                    else
                        nrmA[v] = Vector3f::UNIT_Z;
                }
            }

            if (!hasTangents)
            {
                std::vector<TangentCorner> corners;
                corners.reserve(primIndices.size());
                for (uint32_t idx : primIndices)
                {
                    if (idx < vertCount)
                        corners.push_back({posA[idx], nrmA[idx], Vector2f(uvF[idx * 2], uvF[idx * 2 + 1])});
                    else
                        corners.push_back({});
                }
                const auto cornerTangents = ComputeCornerTangents(corners);
                for (std::size_t c = 0; c < primIndices.size(); ++c)
                {
                    const uint32_t idx = primIndices[c];
                    if (idx < vertCount && tanA[idx].w == 0.0f && cornerTangents[c].w != 0.0f)
                        tanA[idx] = cornerTangents[c];
                }
            }

            const std::uint32_t baseVertex = static_cast<std::uint32_t>(outScene.vertices.size());
            const std::uint32_t firstIndex = static_cast<std::uint32_t>(outScene.indices.size());

            for (std::size_t v = 0; v < vertCount; ++v)
            {
                GltfVertexData vert{};
                vert.position = {posA[v].x, posA[v].y, posA[v].z};
                vert.normal = {nrmA[v].x, nrmA[v].y, nrmA[v].z};
                vert.tangent = {tanA[v].x, tanA[v].y, tanA[v].z, tanA[v].w};
                vert.uv0 = {uvA[v].x, uvA[v].y};
                outScene.vertices.push_back(vert);

                SkinVertexInput skinIn{};
                skinIn.bindPosition = vert.position;
                skinIn.outputVertexIndex = baseVertex + static_cast<std::uint32_t>(v);
                skinIn.bindNormal = vert.normal;
                skinIn.weightOffset = static_cast<std::uint32_t>(outScene.skinWeights.size());

                if (tanA[v].w != 0.0f)
                {
                    const Vector3f t3(tanA[v].x, tanA[v].y, tanA[v].z);
                    const Vector3f b3 = nrmA[v].Cross(t3) * tanA[v].w;
                    skinIn.bindTangent = {t3.x, t3.y, t3.z};
                    skinIn.bindBitangent = {b3.x, b3.y, b3.z};
                    skinIn.flags = 1u;
                }

                if (primSkinned)
                {
                    double weightSum = 0.0;
                    std::array<std::pair<uint32_t, float>, 4> influences{};
                    std::size_t count = 0;
                    for (int k = 0; k < 4; ++k)
                    {
                        const uint32_t jLocal = jointsData[v][k];
                        const float w = weightsData[v * 4 + k];
                        if (jLocal < bindingJointCount && std::isfinite(w) && w > 0.0f)
                        {
                            influences[count++] = {static_cast<uint32_t>(boneOffset + jLocal), w};
                            weightSum += w;
                        }
                    }
                    if (count > 0 && weightSum > 0.0)
                    {
                        skinIn.weightCount = static_cast<std::uint32_t>(count);
                        for (std::size_t k = 0; k < count; ++k)
                            outScene.skinWeights.push_back({influences[k].first, static_cast<float>(influences[k].second / weightSum)});
                    }
                    else
                    {
                        skinIn.weightCount = 1u;
                        outScene.skinWeights.push_back({static_cast<uint32_t>(boneOffset), 1.0f});
                    }
                }
                else
                {
                    skinIn.weightCount = 1u;
                    outScene.skinWeights.push_back({static_cast<uint32_t>(boneOffset), 1.0f});
                }

                outScene.skinVertices.push_back(skinIn);
            }

            for (uint32_t idx : primIndices)
                outScene.indices.push_back(baseVertex + idx);

            GltfSubMeshData sub{};
            sub.firstIndex = firstIndex;
            sub.indexCount = static_cast<std::uint32_t>(primIndices.size());
            sub.materialIndex = prim.material;
            sub.skinBindingIndex = bindingIdx;
            sub.boneOffset = boneOffset;
            outScene.subMeshes.push_back(sub);
        }
    }

    if (outScene.vertices.empty() || outScene.indices.empty())
    {
        error = "glTF contains no renderable triangle geometry.";
        return false;
    }

    // Load embedded animations
    if (!LoadAnimationsFromModel(model, hierarchy, outScene.animations, error))
        return false;

    // Evaluate rest-pose skinned bounds on CPU so groundOffsetZ & characterHeight are exact
    std::vector<Anim::LocalTransform> restLocal(outScene.skeleton->Joints().size());
    for (std::size_t i = 0; i < restLocal.size(); ++i)
        restLocal[i] = outScene.skeleton->Joints()[i].rest;
    std::vector<Matrix4f> jointWorld;
    std::vector<Matrix4f> bonePalette(outScene.totalSkinBones, Matrix4f::IDENTITY);
    if (Anim::LocalToSkeleton(*outScene.skeleton, restLocal, jointWorld))
    {
        for (std::size_t b = 0; b < outScene.skinBindings.size(); ++b)
        {
            std::vector<Matrix4f> seg;
            if (Anim::BuildSkinMatrices(*outScene.skinBindings[b], *outScene.skeleton, jointWorld, seg))
            {
                std::copy(seg.begin(), seg.end(), bonePalette.begin() + outScene.bindingBoneOffsets[b]);
            }
        }
    }

    AABB restBounds;
    for (const auto& sv : outScene.skinVertices)
    {
        Matrix4f blended = Matrix4f::ZERO;
        for (std::uint32_t w = 0; w < sv.weightCount; ++w)
        {
            const auto& inf = outScene.skinWeights[sv.weightOffset + w];
            const auto& m = bonePalette[inf.boneIndex];
            for (int c = 0; c < 16; ++c)
                blended.m[c] += m.m[c] * inf.weight;
        }
        const Vector3f p(sv.bindPosition[0], sv.bindPosition[1], sv.bindPosition[2]);
        restBounds.Merge(p * blended);
    }
    outScene.restBounds = restBounds;
    outScene.groundOffsetZ = -restBounds.vMin.z;
    outScene.characterHeight = (std::max)(0.1f, restBounds.vMax.z - restBounds.vMin.z);
    return true;
}

bool LoadRetargetedGltfClips(const std::filesystem::path& path,
    const std::shared_ptr<const Anim::Skeleton>& targetSkeleton,
    const Anim::RetargetOptions& options,
    std::vector<Anim::NamedAnimationClip>& outClips, std::string& error)
{
    outClips.clear();
    if (!targetSkeleton)
    {
        error = "Target skeleton is null.";
        return false;
    }

    tinygltf::Model model;
    if (!LoadModelFromFile(path, model, error))
        return false;
    NodeHierarchy hierarchy;
    if (!BuildSkeletonFromModel(model, hierarchy, error))
        return false;

    std::vector<Anim::NamedAnimationClip> rawClips;
    if (!LoadAnimationsFromModel(model, hierarchy, rawClips, error))
        return false;

    for (const auto& raw : rawClips)
    {
        const Anim::SkeletonMatchResult match = Anim::MatchSkeletons(*raw.clip->Target(), *targetSkeleton);
        if (match.matchedCount == 0)
            continue;
        std::string retargetErr;
        auto retargeted = Anim::RetargetAnimationClip(*raw.clip, targetSkeleton, options, retargetErr);
        if (!retargeted)
        {
            error = retargetErr;
            return false;
        }
        outClips.push_back({raw.name, path.filename().u8string(), std::move(retargeted), match.matchedCount});
    }

    if (outClips.empty())
    {
        error = "No glTF animation matched the target skeleton.";
        return false;
    }
    return true;
}

} // namespace Aurora
