#include "Core/stdheader.h"
#include "Animation/SkeletonRetarget.h"
#include "Math/MathFunction.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <unordered_map>

namespace Aurora::Animation
{
namespace
{

std::string ToAsciiLower(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (unsigned char ch : text)
        out.push_back(static_cast<char>(std::tolower(ch)));
    return out;
}

bool IsRootMotionName(std::string_view norm)
{
    return norm == "hips" || norm == "pelvis" || norm == "mixamorighips" || norm == "root";
}

Matrix3f ExtractOrthonormalRotation(const Matrix4f& m)
{
    Vector3f x(m._11, m._12, m._13);
    Vector3f y(m._21, m._22, m._23);
    if (x.LengthSQ() < 1e-12f)
        return Matrix3f::IDENTITY;
    x.Normalize();

    y -= x * x.Dot(y);
    if (y.LengthSQ() < 1e-12f)
    {
        const Vector3f fallback = std::abs(x.z) < 0.9f ? Vector3f::UNIT_Z : Vector3f::UNIT_X;
        y = fallback.Cross(x);
    }
    y.Normalize();

    Vector3f z = x.Cross(y);
    z.Normalize();

    return Matrix3f(
        x.x, x.y, x.z,
        y.x, y.y, y.z,
        z.x, z.y, z.z);
}

Matrix3f Transpose3x3(const Matrix3f& m)
{
    Matrix3f out = m;
    out.TransposeSelf();
    return out;
}

Quaternionf Matrix3ToQuaternion(const Matrix3f& m)
{
    Quaternionf q;
    const float trace = m._11 + m._22 + m._33;
    if (trace > 0.0f)
    {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q.x = (m._23 - m._32) / s;
        q.y = (m._31 - m._13) / s;
        q.z = (m._12 - m._21) / s;
        q.w = 0.25f * s;
    }
    else if (m._11 > m._22 && m._11 > m._33)
    {
        const float s = std::sqrt(1.0f + m._11 - m._22 - m._33) * 2.0f;
        q.x = 0.25f * s;
        q.y = (m._21 + m._12) / s;
        q.z = (m._13 + m._31) / s;
        q.w = (m._23 - m._32) / s;
    }
    else if (m._22 > m._33)
    {
        const float s = std::sqrt(1.0f + m._22 - m._11 - m._33) * 2.0f;
        q.x = (m._21 + m._12) / s;
        q.y = 0.25f * s;
        q.z = (m._32 + m._23) / s;
        q.w = (m._31 - m._13) / s;
    }
    else
    {
        const float s = std::sqrt(1.0f + m._33 - m._11 - m._22) * 2.0f;
        q.x = (m._13 + m._31) / s;
        q.y = (m._32 + m._23) / s;
        q.z = 0.25f * s;
        q.w = (m._12 - m._21) / s;
    }
    q.Normalize();
    return q;
}

bool InvertAffine4x4(const Matrix4f& in, Matrix4f& out)
{
    const double a00 = in._11, a01 = in._12, a02 = in._13;
    const double a10 = in._21, a11 = in._22, a12 = in._23;
    const double a20 = in._31, a21 = in._32, a22 = in._33;

    const double c00 = a11 * a22 - a12 * a21;
    const double c01 = a12 * a20 - a10 * a22;
    const double c02 = a10 * a21 - a11 * a20;
    const double det = a00 * c00 + a01 * c01 + a02 * c02;
    if (!std::isfinite(det) || std::abs(det) < 1e-18)
        return false;

    const double invDet = 1.0 / det;
    const double i00 = c00 * invDet;
    const double i01 = (a02 * a21 - a01 * a22) * invDet;
    const double i02 = (a01 * a12 - a02 * a11) * invDet;
    const double i10 = c01 * invDet;
    const double i11 = (a00 * a22 - a02 * a20) * invDet;
    const double i12 = (a02 * a10 - a00 * a12) * invDet;
    const double i20 = c02 * invDet;
    const double i21 = (a01 * a20 - a00 * a21) * invDet;
    const double i22 = (a00 * a11 - a01 * a10) * invDet;

    const double tx = in._41, ty = in._42, tz = in._43;
    const double ntx = -(tx * i00 + ty * i10 + tz * i20);
    const double nty = -(tx * i01 + ty * i11 + tz * i21);
    const double ntz = -(tx * i02 + ty * i12 + tz * i22);

    out.Set(
        static_cast<float>(i00), static_cast<float>(i01), static_cast<float>(i02), 0.0f,
        static_cast<float>(i10), static_cast<float>(i11), static_cast<float>(i12), 0.0f,
        static_cast<float>(i20), static_cast<float>(i21), static_cast<float>(i22), 0.0f,
        static_cast<float>(ntx), static_cast<float>(nty), static_cast<float>(ntz), 1.0f);
    return true;
}

Vector3f TransformRowVec(const Vector3f& v, const Matrix3f& m)
{
    return {
        v.x * m._11 + v.y * m._21 + v.z * m._31,
        v.x * m._12 + v.y * m._22 + v.z * m._32,
        v.x * m._13 + v.y * m._23 + v.z * m._33
    };
}

Matrix3f RotationFromTo(const Vector3f& fromDir, const Vector3f& toDir)
{
    Vector3f a = fromDir;
    Vector3f b = toDir;
    const float lenA = a.Length();
    const float lenB = b.Length();
    if (lenA < 1e-6f || lenB < 1e-6f)
        return Matrix3f::IDENTITY;
    a /= lenA;
    b /= lenB;

    const float dot = std::clamp(a.Dot(b), -1.0f, 1.0f);
    if (dot > 1.0f - 1e-6f)
        return Matrix3f::IDENTITY;

    Vector3f axis;
    float angle = Mathf::PI;
    if (dot < -1.0f + 1e-6f)
    {
        const Vector3f fallback = std::abs(a.z) < 0.9f ? Vector3f::UNIT_Z : Vector3f::UNIT_X;
        axis = a.Cross(fallback);
        axis.Normalize();
    }
    else
    {
        axis = a.Cross(b);
        const float axisLen = axis.Length();
        if (axisLen < 1e-6f)
            return Matrix3f::IDENTITY;
        axis /= axisLen;
        angle = std::acos(dot);
    }

    Quaternionf q(axis, angle);
    q.Normalize();
    Matrix3f out;
    MatrixFromQuaternion(out, q);
    return out;
}

bool BuildOrthonormalBasis(const Vector3f& primary, const Vector3f& secondary, Matrix3f& outBasis)
{
    Vector3f e1 = primary;
    const float len1 = e1.Length();
    if (len1 < 1e-6f)
        return false;
    e1 /= len1;

    Vector3f secNorm = secondary;
    const float lenSec = secNorm.Length();
    if (lenSec < 1e-6f)
        return false;
    secNorm /= lenSec;

    if (std::abs(e1.Dot(secNorm)) > 0.98f)
        return false;

    Vector3f e2 = secNorm - e1 * e1.Dot(secNorm);
    const float len2 = e2.Length();
    if (len2 < 1e-5f)
        return false;
    e2 /= len2;

    Vector3f e3 = e1.Cross(e2);
    const float len3 = e3.Length();
    if (len3 < 1e-5f)
        return false;
    e3 /= len3;

    outBasis = Matrix3f(
        e1.x, e1.y, e1.z,
        e2.x, e2.y, e2.z,
        e3.x, e3.y, e3.z);
    return true;
}

std::string StripSidePrefix(std::string_view norm)
{
    if (norm.rfind("left", 0) == 0)
        return std::string(norm.substr(4));
    if (norm.rfind("right", 0) == 0)
        return std::string(norm.substr(5));
    return {};
}

int AncestorMatchScore(const Skeleton& source, int srcIdx,
    const Skeleton& target, int dstIdx, const std::vector<int>& targetToSource)
{
    int score = 0;
    int dstParent = target.Joints()[dstIdx].parent;
    while (dstParent >= 0)
    {
        const int matchedSrcParent = targetToSource[dstParent];
        if (matchedSrcParent >= 0)
        {
            int cur = source.Joints()[srcIdx].parent;
            while (cur >= 0)
            {
                if (cur == matchedSrcParent)
                {
                    score += 10;
                    break;
                }
                cur = source.Joints()[cur].parent;
            }
            break;
        }
        dstParent = target.Joints()[dstParent].parent;
    }
    return score;
}

} // namespace

std::string NormalizeJointName(std::string_view name)
{
    const auto colon = name.rfind(':');
    if (colon != std::string_view::npos)
        name = name.substr(colon + 1);

    std::string lower = ToAsciiLower(name);
    constexpr std::string_view mixamoPrefix = "mixamorig";
    if (lower.rfind(mixamoPrefix, 0) == 0)
    {
        std::size_t pos = mixamoPrefix.size();
        while (pos < lower.size() && std::isdigit(static_cast<unsigned char>(lower[pos])))
            ++pos;
        if (pos < lower.size() && (lower[pos] == '_' || lower[pos] == '-'))
            ++pos;
        if (pos < lower.size())
            lower.erase(0, pos);
    }

    std::string cleaned;
    cleaned.reserve(lower.size());
    for (unsigned char ch : lower)
    {
        if (ch != '_' && ch != '-' && ch != ' ')
            cleaned.push_back(static_cast<char>(ch));
    }
    return cleaned;
}

SkeletonMatchResult MatchSkeletons(const Skeleton& source, const Skeleton& target)
{
    const auto& srcJoints = source.Joints();
    const auto& dstJoints = target.Joints();

    std::unordered_map<std::string, std::vector<int>> exactLookup;
    std::unordered_map<std::string, std::vector<int>> normLookup;
    for (std::size_t i = 0; i < srcJoints.size(); ++i)
    {
        exactLookup[srcJoints[i].name].push_back(static_cast<int>(i));
        const std::string norm = NormalizeJointName(srcJoints[i].name);
        if (!norm.empty())
            normLookup[norm].push_back(static_cast<int>(i));
    }

    SkeletonMatchResult result;
    result.targetToSource.assign(dstJoints.size(), -1);
    std::vector<bool> srcUsed(srcJoints.size(), false);

    auto pickBest = [&](const std::vector<int>& candidates, int dstIdx) -> int
    {
        int best = -1;
        int bestScore = -1;
        for (int candidate : candidates)
        {
            if (srcUsed[candidate])
                continue;
            const int score = AncestorMatchScore(source, candidate, target, dstIdx, result.targetToSource);
            if (score > bestScore)
            {
                bestScore = score;
                best = candidate;
            }
        }
        return best;
    };

    for (std::size_t i = 0; i < dstJoints.size(); ++i)
    {
        int chosen = -1;
        if (auto it = exactLookup.find(dstJoints[i].name); it != exactLookup.end())
            chosen = pickBest(it->second, static_cast<int>(i));
        if (chosen < 0)
        {
            const std::string norm = NormalizeJointName(dstJoints[i].name);
            if (auto it = normLookup.find(norm); it != normLookup.end())
                chosen = pickBest(it->second, static_cast<int>(i));
        }
        if (chosen >= 0)
        {
            result.targetToSource[i] = chosen;
            srcUsed[chosen] = true;
            ++result.matchedCount;
        }
    }

    // Identify root motion joint (prefer Hips / Pelvis)
    for (std::size_t i = 0; i < dstJoints.size(); ++i)
    {
        if (result.targetToSource[i] < 0)
            continue;
        const std::string norm = NormalizeJointName(dstJoints[i].name);
        if (norm == "hips" || norm == "pelvis")
        {
            result.targetRootMotionJoint = static_cast<int>(i);
            break;
        }
    }
    if (result.targetRootMotionJoint < 0)
    {
        for (std::size_t i = 0; i < dstJoints.size(); ++i)
        {
            if (result.targetToSource[i] >= 0)
            {
                result.targetRootMotionJoint = static_cast<int>(i);
                break;
            }
        }
    }
    return result;
}

std::shared_ptr<const AnimationClip> RetargetAnimationClip(const AnimationClip& sourceClip,
    const std::shared_ptr<const Skeleton>& targetSkeleton, const RetargetOptions& options,
    std::string& error)
{
    if (!sourceClip.Target() || !targetSkeleton)
    {
        error = "Retarget requires valid source clip and target skeleton.";
        return {};
    }

    const auto& srcSkeleton = *sourceClip.Target();
    const auto& dstSkeleton = *targetSkeleton;
    const SkeletonMatchResult match = MatchSkeletons(srcSkeleton, dstSkeleton);
    if (match.matchedCount == 0)
    {
        error = "No matching joints found between source animation and target skeleton.";
        return {};
    }

    // Compute rest-pose global transforms and orthonormalized bind rotations
    const std::size_t srcCount = srcSkeleton.Joints().size();
    const std::size_t dstCount = dstSkeleton.Joints().size();
    std::vector<LocalTransform> srcRestLocal(srcCount);
    for (std::size_t i = 0; i < srcCount; ++i)
        srcRestLocal[i] = srcSkeleton.Joints()[i].rest;
    std::vector<LocalTransform> dstRestLocal(dstCount);
    for (std::size_t i = 0; i < dstCount; ++i)
        dstRestLocal[i] = dstSkeleton.Joints()[i].rest;

    std::vector<Matrix4f> srcBindWorld;
    std::vector<Matrix4f> dstBindWorld;
    if (!LocalToSkeleton(srcSkeleton, srcRestLocal, srcBindWorld) ||
        !LocalToSkeleton(dstSkeleton, dstRestLocal, dstBindWorld))
    {
        error = "Failed to evaluate rest-pose skeleton transforms.";
        return {};
    }

    std::vector<Matrix3f> srcBindRot(srcCount, Matrix3f::IDENTITY);
    std::vector<Matrix3f> srcRestLocalRot(srcCount, Matrix3f::IDENTITY);
    std::vector<Vector3f> srcBindPos(srcCount, Vector3f::ZERO);
    for (std::size_t i = 0; i < srcCount; ++i)
    {
        srcBindRot[i] = ExtractOrthonormalRotation(srcBindWorld[i]);
        MatrixFromQuaternion(srcRestLocalRot[i], srcRestLocal[i].rotation);
        srcBindPos[i] = Vector3f(srcBindWorld[i]._41, srcBindWorld[i]._42, srcBindWorld[i]._43);
    }

    std::vector<Matrix3f> dstBindRot(dstCount, Matrix3f::IDENTITY);
    std::vector<Matrix3f> dstRestLocalRot(dstCount, Matrix3f::IDENTITY);
    std::vector<Vector3f> dstBindPos(dstCount, Vector3f::ZERO);
    for (std::size_t i = 0; i < dstCount; ++i)
    {
        dstBindRot[i] = ExtractOrthonormalRotation(dstBindWorld[i]);
        MatrixFromQuaternion(dstRestLocalRot[i], dstRestLocal[i].rotation);
        dstBindPos[i] = Vector3f(dstBindWorld[i]._41, dstBindWorld[i]._42, dstBindWorld[i]._43);
    }

    std::vector<Matrix3f> srcRefRot = srcBindRot;
    if (options.alignRestPose)
    {
        std::vector<int> sourceToTarget(srcCount, -1);
        for (std::size_t d = 0; d < dstCount; ++d)
        {
            const int s = match.targetToSource[d];
            if (s >= 0)
                sourceToTarget[s] = static_cast<int>(d);
        }

        std::vector<std::vector<int>> dstChildren(dstCount);
        for (std::size_t d = 0; d < dstCount; ++d)
        {
            const int p = dstSkeleton.Joints()[d].parent;
            if (p >= 0)
                dstChildren[p].push_back(static_cast<int>(d));
        }

        struct ChildPair
        {
            int dstChild;
            int srcChild;
            std::string normName;
            Vector3f srcLocalDir;
            Vector3f dstWorldDir;
            float dstLenSq;
        };

        for (std::size_t s = 0; s < srcCount; ++s)
        {
            const int srcParent = srcSkeleton.Joints()[s].parent;
            Matrix3f candRot = srcRestLocalRot[s];
            if (srcParent >= 0)
                MatrixMultiply(candRot, srcRestLocalRot[s], srcRefRot[srcParent]);

            const int d = sourceToTarget[s];
            if (d < 0)
            {
                srcRefRot[s] = candRot;
                continue;
            }

            std::vector<ChildPair> pairs;
            const Matrix3f srcBindInvRot = Transpose3x3(srcBindRot[s]);
            for (int c : dstChildren[d])
            {
                const int sc = match.targetToSource[c];
                if (sc < 0)
                    continue;
                const Vector3f srcDiff = srcBindPos[sc] - srcBindPos[s];
                const Vector3f dstDiff = dstBindPos[c] - dstBindPos[d];
                if (srcDiff.LengthSQ() <= 1e-8f || dstDiff.LengthSQ() <= 1e-8f)
                    continue;
                pairs.push_back({
                    c,
                    sc,
                    NormalizeJointName(dstSkeleton.Joints()[c].name),
                    TransformRowVec(srcDiff, srcBindInvRot),
                    dstDiff,
                    dstDiff.LengthSQ()
                });
            }

            if (pairs.empty())
            {
                srcRefRot[s] = candRot;
                continue;
            }

            if (pairs.size() == 1)
            {
                const Vector3f srcCandDir = TransformRowVec(pairs[0].srcLocalDir, candRot);
                const Matrix3f align = RotationFromTo(srcCandDir, pairs[0].dstWorldDir);
                MatrixMultiply(srcRefRot[s], candRot, align);
                continue;
            }

            // Pick primary child: prefer spine/neck/head/middle1, else longest segment
            int primaryIdx = -1;
            for (const char* kw : {"spine", "neck", "head", "middle1"})
            {
                for (std::size_t k = 0; k < pairs.size(); ++k)
                {
                    if (pairs[k].normName.find(kw) != std::string::npos)
                    {
                        primaryIdx = static_cast<int>(k);
                        break;
                    }
                }
                if (primaryIdx >= 0)
                    break;
            }
            if (primaryIdx < 0)
            {
                primaryIdx = 0;
                for (std::size_t k = 1; k < pairs.size(); ++k)
                {
                    if (pairs[k].dstLenSq > pairs[primaryIdx].dstLenSq)
                        primaryIdx = static_cast<int>(k);
                }
            }

            const Vector3f srcPri = TransformRowVec(pairs[primaryIdx].srcLocalDir, candRot);
            const Vector3f dstPri = pairs[primaryIdx].dstWorldDir;

            // Pick secondary axis: prefer left/right symmetric child pair
            bool hasSecondary = false;
            Vector3f srcSec = Vector3f::ZERO;
            Vector3f dstSec = Vector3f::ZERO;
            for (std::size_t a = 0; a < pairs.size() && !hasSecondary; ++a)
            {
                if (pairs[a].normName.rfind("left", 0) != 0)
                    continue;
                const std::string baseA = StripSidePrefix(pairs[a].normName);
                for (std::size_t b = 0; b < pairs.size(); ++b)
                {
                    if (pairs[b].normName.rfind("right", 0) != 0)
                        continue;
                    if (StripSidePrefix(pairs[b].normName) == baseA)
                    {
                        srcSec = TransformRowVec(pairs[a].srcLocalDir - pairs[b].srcLocalDir, candRot);
                        dstSec = dstBindPos[pairs[a].dstChild] - dstBindPos[pairs[b].dstChild];
                        hasSecondary = true;
                        break;
                    }
                }
            }
            if (!hasSecondary)
            {
                float bestAbsDot = 1.0f;
                for (std::size_t k = 0; k < pairs.size(); ++k)
                {
                    if (static_cast<int>(k) == primaryIdx)
                        continue;
                    Vector3f candSrc = TransformRowVec(pairs[k].srcLocalDir, candRot);
                    Vector3f candDst = pairs[k].dstWorldDir;
                    Vector3f nSrc = candSrc;
                    Vector3f nPri = srcPri;
                    nSrc.Normalize();
                    nPri.Normalize();
                    const float absDot = std::abs(nSrc.Dot(nPri));
                    if (absDot < bestAbsDot && absDot < 0.98f)
                    {
                        bestAbsDot = absDot;
                        srcSec = candSrc;
                        dstSec = candDst;
                        hasSecondary = true;
                    }
                }
            }

            Matrix3f srcBasis, dstBasis;
            if (hasSecondary &&
                BuildOrthonormalBasis(srcPri, srcSec, srcBasis) &&
                BuildOrthonormalBasis(dstPri, dstSec, dstBasis))
            {
                Matrix3f align;
                MatrixMultiply(align, Transpose3x3(srcBasis), dstBasis);
                MatrixMultiply(srcRefRot[s], candRot, align);
            }
            else
            {
                const Matrix3f align = RotationFromTo(srcPri, dstPri);
                MatrixMultiply(srcRefRot[s], candRot, align);
            }
        }
    }

    std::vector<Matrix3f> srcBindRotInv(srcCount, Matrix3f::IDENTITY);
    for (std::size_t i = 0; i < srcCount; ++i)
        srcBindRotInv[i] = Transpose3x3(srcRefRot[i]);

    // Collect sample timestamps
    const double duration = sourceClip.Duration();
    std::set<double> sampleTimes;
    sampleTimes.insert(0.0);
    if (duration > 0.0)
        sampleTimes.insert(duration);
    for (std::size_t dstIdx = 0; dstIdx < dstCount; ++dstIdx)
    {
        const int srcIdx = match.targetToSource[dstIdx];
        if (srcIdx < 0)
            continue;
        const auto& track = sourceClip.Tracks()[srcIdx];
        for (const auto& k : track.rotations)
            sampleTimes.insert(std::clamp(k.seconds, 0.0, duration));
        if (static_cast<int>(dstIdx) == match.targetRootMotionJoint)
        {
            for (const auto& k : track.translations)
                sampleTimes.insert(std::clamp(k.seconds, 0.0, duration));
        }
    }
    if (duration > 0.0 && options.sampleRateHz > 0.0)
    {
        const double step = 1.0 / options.sampleRateHz;
        const int maxUniformSamples = 1800;
        const int count = (std::min)(maxUniformSamples, static_cast<int>(std::ceil(duration / step)));
        for (int i = 1; i < count; ++i)
            sampleTimes.insert((std::min)(duration, i * step));
    }

    // Deduplicate near-identical timestamps
    std::vector<double> times;
    times.reserve(sampleTimes.size());
    for (double t : sampleTimes)
    {
        if (times.empty() || t - times.back() > 1e-6)
            times.push_back(t);
    }

    // Height ratio for root translation retargeting
    float rootScale = 1.0f;
    Vector3f srcRootBindPos = Vector3f::ZERO;
    Vector3f dstRootBindPos = Vector3f::ZERO;
    if (match.targetRootMotionJoint >= 0)
    {
        const int srcRoot = match.targetToSource[match.targetRootMotionJoint];
        srcRootBindPos = Vector3f(srcBindWorld[srcRoot]._41, srcBindWorld[srcRoot]._42, srcBindWorld[srcRoot]._43);
        dstRootBindPos = Vector3f(
            dstBindWorld[match.targetRootMotionJoint]._41,
            dstBindWorld[match.targetRootMotionJoint]._42,
            dstBindWorld[match.targetRootMotionJoint]._43);
        if (srcRootBindPos.z > 0.05f && dstRootBindPos.z > 0.05f)
            rootScale = dstRootBindPos.z / srcRootBindPos.z;
    }

    std::vector<JointTrack> dstTracks(dstCount);
    std::vector<LocalTransform> srcPose;
    std::vector<Matrix4f> srcWorld;
    std::vector<Matrix3f> dstAnimWorldRot(dstCount, Matrix3f::IDENTITY);
    std::vector<Matrix4f> dstAnimWorld(dstCount, Matrix4f::IDENTITY);
    std::vector<Quaternionf> prevRotations(dstCount, Quaternionf::IDENTITY);
    std::vector<bool> hasPrevRot(dstCount, false);

    for (double t : times)
    {
        if (!SamplePose(sourceClip, t, srcPose) || !LocalToSkeleton(srcSkeleton, srcPose, srcWorld))
        {
            error = "Failed to sample source animation pose during retargeting.";
            return {};
        }

        for (std::size_t i = 0; i < dstCount; ++i)
        {
            const int parent = dstSkeleton.Joints()[i].parent;
            const int srcIdx = match.targetToSource[i];

            Matrix3f targetWorldRot;
            if (srcIdx >= 0)
            {
                const Matrix3f srcAnimRot = ExtractOrthonormalRotation(srcWorld[srcIdx]);
                Matrix3f deltaWorld;
                MatrixMultiply(deltaWorld, srcBindRotInv[srcIdx], srcAnimRot);
                MatrixMultiply(targetWorldRot, dstBindRot[i], deltaWorld);
            }
            else if (parent >= 0)
            {
                MatrixMultiply(targetWorldRot, dstRestLocalRot[i], dstAnimWorldRot[parent]);
            }
            else
            {
                targetWorldRot = dstRestLocalRot[i];
            }
            dstAnimWorldRot[i] = targetWorldRot;

            Matrix3f targetLocalRot = targetWorldRot;
            if (parent >= 0)
                MatrixMultiply(targetLocalRot, targetWorldRot, Transpose3x3(dstAnimWorldRot[parent]));

            Quaternionf localQ = Matrix3ToQuaternion(targetLocalRot);
            if (hasPrevRot[i])
            {
                const float dot = localQ.w * prevRotations[i].w + localQ.x * prevRotations[i].x +
                    localQ.y * prevRotations[i].y + localQ.z * prevRotations[i].z;
                if (dot < 0.0f)
                    localQ = -localQ;
            }
            prevRotations[i] = localQ;
            hasPrevRot[i] = true;

            Vector3f localT = dstRestLocal[i].translation;
            if (static_cast<int>(i) == match.targetRootMotionJoint && srcIdx >= 0)
            {
                const Vector3f srcPos(srcWorld[srcIdx]._41, srcWorld[srcIdx]._42, srcWorld[srcIdx]._43);
                Vector3f delta = (srcPos - srcRootBindPos) * rootScale;
                if (options.stripRootHorizontalMotion)
                {
                    delta.x = 0.0f;
                    delta.y = 0.0f;
                }
                if (options.stripRootVerticalMotion)
                    delta.z = 0.0f;
                const Vector3f dstWorldPos = dstRootBindPos + delta;
                if (parent >= 0)
                {
                    Matrix4f invParent;
                    if (InvertAffine4x4(dstAnimWorld[parent], invParent))
                        localT = dstWorldPos * invParent;
                }
                else
                {
                    localT = dstWorldPos;
                }
            }

            // Build current target joint world matrix (in case root joint has children using InvertAffine4x4, or general hierarchy)
            Matrix4f scaleMat, rotTransMat, localMat;
            MatrixScale(scaleMat, dstRestLocal[i].scale);
            MatrixTransform(rotTransMat, localQ, localT);
            MatrixMultiply(localMat, scaleMat, rotTransMat);
            if (parent >= 0)
                MatrixMultiply(dstAnimWorld[i], localMat, dstAnimWorld[parent]);
            else
                dstAnimWorld[i] = localMat;

            if (srcIdx >= 0 || static_cast<int>(i) == match.targetRootMotionJoint)
                dstTracks[i].rotations.push_back({t, localQ});
            if (static_cast<int>(i) == match.targetRootMotionJoint)
                dstTracks[i].translations.push_back({t, localT});
        }
    }

    return AnimationClip::Create(targetSkeleton, duration, std::move(dstTracks), error);
}

} // namespace Aurora::Animation
