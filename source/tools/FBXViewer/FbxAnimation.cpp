#include "FbxAnimation.h"
#include "FbxScene.h"
#include "Math/MathFunction.h"
#include "ufbx.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace FbxViewer
{
namespace
{

namespace Anim = Aurora::Animation;
using FbxScenePtr = std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)>;

Aurora::Vector3f Vector(ufbx_vec3 value)
{
    return {static_cast<float>(value.x), static_cast<float>(value.y), static_cast<float>(value.z)};
}

Aurora::Quaternionf Rotation(ufbx_quat value)
{
    return {static_cast<float>(value.w), static_cast<float>(value.x),
        static_cast<float>(value.y), static_cast<float>(value.z)};
}

Aurora::Matrix4f Matrix(const ufbx_matrix& source)
{
    Aurora::Matrix4f result = Aurora::Matrix4f::IDENTITY;
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 3; ++column)
            result.m[row * 4 + column] = static_cast<float>(source.cols[row].v[column]);
    return result;
}

std::string JointPath(const ufbx_node& node)
{
    std::vector<std::string_view> segments;
    for (auto* current = &node; current && !current->is_root; current = current->parent)
        segments.emplace_back(current->name.data, current->name.length);

    std::string result;
    for (auto it = segments.rbegin(); it != segments.rend(); ++it)
    {
        result += std::to_string(it->size());
        result += ':';
        result.append(it->data(), it->size());
    }
    return result;
}

bool ClusterHasWeights(const ufbx_skin_cluster& cluster)
{
    return std::any_of(cluster.weights.begin(), cluster.weights.end(),
        [](double weight) { return std::isfinite(weight) && weight > 0.0; });
}

bool SupportsSkin(const ufbx_mesh& mesh)
{
    if (mesh.skin_deformers.count != 1)
        return false;

    const auto& skin = *mesh.skin_deformers[0];
    return skin.skinning_method == UFBX_SKINNING_METHOD_LINEAR ||
        (skin.skinning_method == UFBX_SKINNING_METHOD_BLENDED_DQ_LINEAR &&
            skin.vertices.count == mesh.num_vertices &&
            std::all_of(skin.vertices.begin(), skin.vertices.end(),
                [](const ufbx_skin_vertex& vertex) { return vertex.dq_weight == 0.0; }));
}

FbxScenePtr ReadAnimationScene(const std::filesystem::path& path, std::string& error)
{
    ufbx_load_opts options{};
    options.file_format = UFBX_FILE_FORMAT_FBX;
    options.ignore_geometry = true;
    options.ignore_embedded = true;
    SetFbxAnimationSpace(options);
    const auto filename = path.u8string();
    ufbx_error failure{};
    FbxScenePtr result(ufbx_load_file(filename.c_str(), &options, &failure), &ufbx_free_scene);
    if (!result)
    {
        char message[1024]{};
        ufbx_format_error(message, sizeof(message), &failure);
        error = message;
    }
    return result;
}

std::vector<int> MatchRig(const ufbx_scene& scene, const FbxAnimationRig& rig)
{
    std::unordered_map<std::string, std::size_t> required;
    for (std::size_t i = 0; i < rig.jointPaths.size(); ++i)
        required.emplace(rig.jointPaths[i], i);

    std::vector<bool> matched(required.size());
    std::vector<int> result(scene.nodes.count, -1);
    for (const auto* node : scene.nodes)
    {
        if (node->is_root)
            continue;
        const auto joint = required.find(JointPath(*node));
        if (joint == required.end())
            continue;
        if (matched[joint->second] || node->inherit_mode != UFBX_INHERIT_MODE_NORMAL)
            return {};
        matched[joint->second] = true;
        result[node->typed_id] = static_cast<int>(joint->second);
    }
    return std::find(matched.begin(), matched.end(), false) == matched.end()
        ? std::move(result) : std::vector<int>{};
}

bool AnimatesRig(const ufbx_anim_stack& stack, const std::vector<int>& joints)
{
    constexpr std::string_view properties[] = {
        UFBX_Lcl_Translation, UFBX_Lcl_Rotation, UFBX_Lcl_Scaling,
        UFBX_RotationPivot, UFBX_ScalingPivot, UFBX_RotationOffset, UFBX_ScalingOffset,
        UFBX_PreRotation, UFBX_PostRotation
    };
    for (const auto* layer : stack.layers)
        for (const auto& property : layer->anim_props)
        {
            const auto* node = ufbx_as_node(property.element);
            if (!node || joints[node->typed_id] < 0)
                continue;
            const std::string_view name(property.prop_name.data, property.prop_name.length);
            if (std::find(std::begin(properties), std::end(properties), name) != std::end(properties) &&
                property.anim_value && std::any_of(std::begin(property.anim_value->curves),
                    std::end(property.anim_value->curves),
                    [](const auto* curve) { return curve && curve->keyframes.count > 0; }))
                return true;
        }
    return false;
}

template<class Value, class Source, class Convert, class Evaluate>
void ReadBakedTrack(std::vector<Anim::Key<Value>>& output, Source keys, double begin,
    double duration, Convert convert, Evaluate evaluate)
{
    if (!keys.count)
        return;
    output.push_back({0.0, convert(evaluate(keys, begin))});
    for (const auto& key : keys)
    {
        const double time = key.time - begin;
        if (time > output.back().seconds && time < duration)
            output.push_back({time, convert(key.value)});
    }
    if (duration > 0.0)
        output.push_back({duration, convert(evaluate(keys, begin + duration))});
}

} // namespace

void SetFbxAnimationSpace(ufbx_load_opts& options)
{
    options.target_axes = ufbx_axes_right_handed_z_up;
    options.target_unit_meters = 1.0;
    options.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
    options.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_HELPER_NODES;
}

FbxModelRig ReadFbxModelRig(const ufbx_scene& scene, std::string& error)
{
    std::unordered_set<const ufbx_node*> required;
    for (const auto* node : scene.nodes)
    {
        if (!node->mesh || !node->mesh->num_triangles || !node->mesh->skin_deformers.count)
            continue;
        if (!SupportsSkin(*node->mesh))
        {
            error = "Animation preview requires one skin deformer per mesh using Linear or Blend "
                "with zero dual-quaternion weights.";
            return {};
        }
        for (const auto* cluster : node->mesh->skin_deformers[0]->clusters)
            if (ClusterHasWeights(*cluster))
                for (auto* ancestor = cluster->bone_node; ancestor && !ancestor->is_root; ancestor = ancestor->parent)
                    required.insert(ancestor);
    }
    if (required.empty())
        return {};

    std::vector<const ufbx_node*> ordered(required.begin(), required.end());
    std::sort(ordered.begin(), ordered.end(), [](const ufbx_node* a, const ufbx_node* b) {
        if (a->node_depth != b->node_depth)
            return a->node_depth < b->node_depth;
        return a->typed_id < b->typed_id;
    });
    auto rig = std::make_shared<FbxAnimationRig>();
    std::vector<int> jointByNode(scene.nodes.count, -1);
    std::vector<Anim::Joint> joints;
    std::unordered_set<std::string> paths;
    for (const auto* node : ordered)
    {
        auto path = JointPath(*node);
        if (!paths.insert(path).second || node->inherit_mode != UFBX_INHERIT_MODE_NORMAL)
        {
            error = "The model has ambiguous joints or unsupported scale inheritance.";
            return {};
        }
        jointByNode[node->typed_id] = static_cast<int>(joints.size());
        const int parent = node->parent ? jointByNode[node->parent->typed_id] : -1;
        const auto& local = node->local_transform;
        joints.push_back({parent, {node->name.data, node->name.length},
            {Vector(local.translation), Rotation(local.rotation), Vector(local.scale)}});
        rig->jointPaths.push_back(std::move(path));
    }
    rig->skeleton = Anim::Skeleton::Create(std::move(joints), error);
    if (!rig->skeleton)
        return {};
    return {std::move(rig), std::move(jointByNode)};
}

std::optional<FbxSkinMesh> ReadFbxMeshSkin(const ufbx_node& node, const FbxModelRig& rig, std::string& error)
{
    const auto& mesh = *node.mesh;
    if (!rig.animation || !mesh.skin_deformers.count)
        return {};

    const auto& source = *mesh.skin_deformers[0];
    FbxSkinMesh result;
    std::vector<Anim::SkinJoint> slots;
    std::vector<int> slotByCluster(source.clusters.count, -1);
    for (std::size_t i = 0; i < source.clusters.count; ++i)
    {
        const auto& cluster = *source.clusters[i];
        if (!ClusterHasWeights(cluster))
            continue;
        if (!cluster.bone_node || rig.jointByNode[cluster.bone_node->typed_id] < 0)
        {
            error = "Skin cluster has no matching model joint.";
            return {};
        }
        slotByCluster[i] = static_cast<int>(slots.size());
        slots.push_back({static_cast<std::size_t>(rig.jointByNode[cluster.bone_node->typed_id]),
            Matrix(cluster.geometry_to_bone)});
    }
    if (slots.empty())
        return {};
    result.binding = Anim::SkinBinding::Create(rig.animation->skeleton, std::move(slots), error);
    if (!result.binding)
        return {};

    result.weights.resize(mesh.num_vertices);
    for (std::size_t i = 0; i < source.vertices.count && i < result.weights.size(); ++i)
    {
        const auto& vertex = source.vertices[i];
        auto& weights = result.weights[i];
        double sum = 0.0;
        for (std::size_t j = 0; j < vertex.num_weights; ++j)
        {
            const auto& influence = source.weights[vertex.weight_begin + j];
            if (slotByCluster[influence.cluster_index] >= 0 && std::isfinite(influence.weight) &&
                influence.weight > 0.0)
                sum += influence.weight;
        }
        if (!std::isfinite(sum) || sum <= 0.0)
            continue;
        for (std::size_t j = 0; j < vertex.num_weights; ++j)
        {
            const auto& influence = source.weights[vertex.weight_begin + j];
            const auto slot = slotByCluster[influence.cluster_index];
            if (slot >= 0 && std::isfinite(influence.weight) && influence.weight > 0.0)
                weights.push_back({static_cast<std::size_t>(slot), static_cast<float>(influence.weight / sum)});
        }
    }
    const auto inverse = ufbx_matrix_invert(&node.geometry_to_world);
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 3; ++column)
            result.worldToGeometry.m[row * 3 + column] = static_cast<float>(inverse.cols[row].v[column]);
    return result;
}

FbxClipCatalog ScanFbxClips(const std::filesystem::path& model, const FbxAnimationRig& rig,
    const std::atomic_bool& cancelled)
{
    FbxClipCatalog result;
    std::error_code error;
    const auto directory = std::filesystem::absolute(model, error).parent_path();
    if (error)
    {
        result.error = "Could not resolve the model directory: " + error.message();
        return result;
    }
    std::vector<std::filesystem::path> files;
    for (const auto& root : {directory, directory / "animations"})
    {
        if (cancelled)
            return {};
        const auto first = files.size();
        std::filesystem::directory_iterator it(root, error), end;
        if (root != directory && error == std::errc::no_such_file_or_directory)
            continue;
        for (; !error && it != end; it.increment(error))
        {
            if (cancelled)
                return {};
            std::error_code status;
            if (LowerExtension(it->path()) == ".fbx" && it->is_regular_file(status))
                files.push_back(it->path());
        }
        std::sort(files.begin() + first, files.end());
        if (error)
        {
            if (!result.error.empty())
                result.error += '\n';
            result.error += "Could not scan " + root.u8string() + ": " + error.message();
        }
    }
    for (const auto& file : files)
    {
        if (cancelled)
            return {};
        std::string ignored;
        const auto source = ReadAnimationScene(file, ignored);
        if (!source)
            continue;
        const auto joints = MatchRig(*source, rig);
        if (joints.empty())
            continue;
        for (std::size_t i = 0; i < source->anim_stacks.count; ++i)
        {
            const auto& stack = *source->anim_stacks[i];
            const double duration = stack.time_end - stack.time_begin;
            if (stack.anim && std::isfinite(duration) && duration >= 0.0 && AnimatesRig(stack, joints))
                result.clips.push_back({file, {stack.name.data, stack.name.length}, i, duration});
        }
    }
    return result;
}

std::shared_ptr<const Anim::AnimationClip> LoadFbxClip(const FbxClipInfo& info,
    const FbxAnimationRig& rig, std::string& error)
{
    const auto source = ReadAnimationScene(info.file, error);
    if (!source)
        return {};
    const auto joints = MatchRig(*source, rig);
    if (joints.empty() || info.stack >= source->anim_stacks.count)
    {
        error = "The animation file changed or does not match the model skeleton.";
        return {};
    }
    const auto& stack = *source->anim_stacks[info.stack];
    const double duration = stack.time_end - stack.time_begin;
    if (!stack.anim || std::string_view(stack.name.data, stack.name.length) != info.name ||
        !std::isfinite(duration) || duration < 0.0 || !AnimatesRig(stack, joints))
    {
        error = "The selected animation stack is no longer available.";
        return {};
    }
    ufbx_bake_opts options{};
    ufbx_error failure{};
    const std::unique_ptr<ufbx_baked_anim, decltype(&ufbx_free_baked_anim)> baked(
        ufbx_bake_anim(source.get(), stack.anim, &options, &failure), &ufbx_free_baked_anim);
    if (!baked)
    {
        char message[1024]{};
        ufbx_format_error(message, sizeof(message), &failure);
        error = message;
        return {};
    }
    std::vector<Anim::JointTrack> tracks(rig.jointPaths.size());
    for (const auto& node : baked->nodes)
    {
        const auto joint = joints[node.typed_id];
        if (joint < 0)
            continue;
        auto& track = tracks[joint];
        ReadBakedTrack(track.translations, node.translation_keys, stack.time_begin,
            duration, Vector, ufbx_evaluate_baked_vec3);
        ReadBakedTrack(track.rotations, node.rotation_keys, stack.time_begin,
            duration, Rotation, ufbx_evaluate_baked_quat);
        ReadBakedTrack(track.scales, node.scale_keys, stack.time_begin,
            duration, Vector, ufbx_evaluate_baked_vec3);
    }
    return Anim::AnimationClip::Create(rig.skeleton, duration, std::move(tracks), error);
}

} // namespace FbxViewer
