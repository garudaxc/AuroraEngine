#include "Core/stdheader.h"
#include "Resource/FbxAnimationLoader.h"
#include "ufbx.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_set>

namespace Aurora::Animation
{
namespace
{

using FbxScenePtr = std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)>;

Vector3f ToVec3(ufbx_vec3 v)
{
    return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
}

Quaternionf ToQuat(ufbx_quat q)
{
    return {static_cast<float>(q.w), static_cast<float>(q.x), static_cast<float>(q.y), static_cast<float>(q.z)};
}

template<class Value, class Source, class Convert, class Evaluate>
void ReadBakedTrack(std::vector<Key<Value>>& output, Source keys, double begin,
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

bool StackHasCurves(const ufbx_anim_stack& stack)
{
    for (const auto* layer : stack.layers)
    {
        for (const auto& prop : layer->anim_props)
        {
            if (!ufbx_as_node(prop.element) || !prop.anim_value)
                continue;
            for (const auto* curve : prop.anim_value->curves)
            {
                if (curve && curve->keyframes.count > 0)
                    return true;
            }
        }
    }
    return false;
}

} // namespace

bool LoadFbxAnimationClips(const std::filesystem::path& path, std::vector<NamedAnimationClip>& outClips,
    std::string& error)
{
    outClips.clear();
    error.clear();

    ufbx_load_opts options{};
    options.file_format = UFBX_FILE_FORMAT_FBX;
    options.ignore_geometry = true;
    options.ignore_embedded = true;
    options.target_axes = ufbx_axes_right_handed_z_up;
    options.target_unit_meters = 1.0;
    options.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
    options.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_HELPER_NODES;

    const std::string filename = path.u8string();
    ufbx_error failure{};
    FbxScenePtr scene(ufbx_load_file(filename.c_str(), &options, &failure), &ufbx_free_scene);
    if (!scene)
    {
        char msg[1024]{};
        ufbx_format_error(msg, sizeof(msg), &failure);
        error = msg;
        return false;
    }

    std::vector<const ufbx_node*> nodes;
    nodes.reserve(scene->nodes.count);
    for (const auto* node : scene->nodes)
    {
        if (!node->is_root && node->inherit_mode == UFBX_INHERIT_MODE_NORMAL)
            nodes.push_back(node);
    }
    if (nodes.empty())
    {
        error = "FBX file contains no valid nodes.";
        return false;
    }

    std::sort(nodes.begin(), nodes.end(), [](const ufbx_node* a, const ufbx_node* b) {
        if (a->node_depth != b->node_depth)
            return a->node_depth < b->node_depth;
        return a->typed_id < b->typed_id;
    });

    std::vector<int> jointByNode(scene->nodes.count, -1);
    std::vector<Joint> joints;
    joints.reserve(nodes.size());
    for (const auto* node : nodes)
    {
        const int parent = (node->parent && !node->parent->is_root) ? jointByNode[node->parent->typed_id] : -1;
        jointByNode[node->typed_id] = static_cast<int>(joints.size());
        const auto& local = node->local_transform;
        joints.push_back({
            parent,
            std::string(node->name.data, node->name.length),
            {ToVec3(local.translation), ToQuat(local.rotation), ToVec3(local.scale)}});
    }

    auto skeleton = Skeleton::Create(std::move(joints), error);
    if (!skeleton)
        return false;

    for (std::size_t s = 0; s < scene->anim_stacks.count; ++s)
    {
        const auto& stack = *scene->anim_stacks[s];
        const double duration = stack.time_end - stack.time_begin;
        if (!stack.anim || !std::isfinite(duration) || duration < 0.0 || !StackHasCurves(stack))
            continue;

        ufbx_bake_opts bakeOpts{};
        ufbx_error bakeErr{};
        const std::unique_ptr<ufbx_baked_anim, decltype(&ufbx_free_baked_anim)> baked(
            ufbx_bake_anim(scene.get(), stack.anim, &bakeOpts, &bakeErr), &ufbx_free_baked_anim);
        if (!baked)
        {
            char msg[1024]{};
            ufbx_format_error(msg, sizeof(msg), &bakeErr);
            error = msg;
            return false;
        }

        std::vector<JointTrack> tracks(skeleton->Joints().size());
        for (const auto& bakedNode : baked->nodes)
        {
            if (bakedNode.typed_id >= jointByNode.size())
                continue;
            const int joint = jointByNode[bakedNode.typed_id];
            if (joint < 0)
                continue;
            auto& track = tracks[joint];
            ReadBakedTrack(track.translations, bakedNode.translation_keys, stack.time_begin,
                duration, ToVec3, ufbx_evaluate_baked_vec3);
            ReadBakedTrack(track.rotations, bakedNode.rotation_keys, stack.time_begin,
                duration, ToQuat, ufbx_evaluate_baked_quat);
            ReadBakedTrack(track.scales, bakedNode.scale_keys, stack.time_begin,
                duration, ToVec3, ufbx_evaluate_baked_vec3);
        }

        auto clip = AnimationClip::Create(skeleton, duration, std::move(tracks), error);
        if (!clip)
            return false;

        std::string clipName(stack.name.data, stack.name.length);
        if (clipName.empty() || clipName == "mixamo.com" || clipName == "Take 001")
            clipName = path.stem().u8string();

        outClips.push_back({std::move(clipName), path.filename().u8string(), std::move(clip), skeleton->Joints().size()});
    }

    if (outClips.empty())
    {
        error = "FBX file contains no valid animation stacks.";
        return false;
    }
    return true;
}

bool LoadRetargetedFbxClips(const std::filesystem::path& path,
    const std::shared_ptr<const Skeleton>& targetSkeleton, const RetargetOptions& options,
    std::vector<NamedAnimationClip>& outClips, std::string& error)
{
    outClips.clear();
    if (!targetSkeleton)
    {
        error = "Target skeleton is null.";
        return false;
    }

    std::vector<NamedAnimationClip> rawClips;
    if (!LoadFbxAnimationClips(path, rawClips, error))
        return false;

    for (const auto& raw : rawClips)
    {
        const SkeletonMatchResult match = MatchSkeletons(*raw.clip->Target(), *targetSkeleton);
        if (match.matchedCount == 0)
            continue;
        std::string retargetErr;
        auto retargeted = RetargetAnimationClip(*raw.clip, targetSkeleton, options, retargetErr);
        if (!retargeted)
        {
            error = retargetErr;
            return false;
        }
        outClips.push_back({raw.name, raw.sourceFile, std::move(retargeted), match.matchedCount});
    }

    if (outClips.empty())
    {
        error = "No FBX animation stack matched the target skeleton.";
        return false;
    }
    return true;
}

} // namespace Aurora::Animation
