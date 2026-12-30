#include "Render/Common/CameraProjectionUtils.h"

#include "Math/MathFunction.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace Aurora
{
namespace
{

using json = nlohmann::json;
using Vec = Vector4<double>;
using Mat = Matrix4<double>;
using Distances = std::array<double, 6>;

Vec TransformPoint(const Vec& point, const Mat& matrix)
{
    Vec result;
    Vector4Transform(result, point, matrix);
    return result;
}

bool Finite(const Vec& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
}

double Length3(const Vec& v)
{
    return std::hypot(v.x, v.y, v.z);
}

// The engine's single precision MatrixInverse rejects small determinants, including
// valid orthographic views over large areas. Pivot in double precision once per query.
bool Prepare(const ProjectionView& view, Mat& forward, Mat& inverse)
{
    if (!Finite({view.x, view.y, view.width, view.height}) || view.width <= 0 || view.height <= 0)
        return false;
    if (view.eye && !Finite({view.eye->x, view.eye->y, view.eye->z, 1}))
        return false;
    double rows[4][8]{};
    for (int r = 0; r < 4; ++r)
    {
        rows[r][4 + r] = 1;
        for (int c = 0; c < 4; ++c)
        {
            const auto i = r * 4 + c;
            if (!std::isfinite(view.viewProj.m[i]))
                return false;
            rows[r][c] = forward.m[i] = view.viewProj.m[i];
        }
    }
    for (int c = 0; c < 4; ++c)
    {
        int pivot = c;
        for (int r = c + 1; r < 4; ++r)
            if (std::abs(rows[r][c]) > std::abs(rows[pivot][c]))
                pivot = r;
        if (pivot != c)
            std::swap(rows[c], rows[pivot]);
        const double divisor = rows[c][c];
        if (divisor == 0)
            return false;
        for (auto& component : rows[c])
            component /= divisor;
        for (int r = 0; r < 4; ++r)
        {
            if (r == c)
                continue;
            const double factor = rows[r][c];
            for (int k = 0; k < 8; ++k)
                rows[r][k] -= factor * rows[c][k];
        }
    }
    for (int i = 0; i < 16; ++i)
    {
        inverse.m[i] = rows[i / 4][4 + i % 4];
        if (!std::isfinite(inverse.m[i]))
            return false;
    }
    return true;
}

Distances ClipDistances(const Vec& p)
{
    return {p.w + p.x, p.w - p.x, p.w + p.y, p.w - p.y, p.z, p.w - p.z};
}

Vec ToScreen(const Vec& clip, const ProjectionView& view)
{
    return {view.x + (0.5 + 0.5 * clip.x / clip.w) * view.width,
            view.y + (0.5 - 0.5 * clip.y / clip.w) * view.height,
            clip.z / clip.w, 1};
}

// Clip each of a box's twelve edges by the six half-spaces of the other volume.
// Distances are homogeneous, so interpolation remains valid across the near plane.
template<class AddPoint>
void ClipEdges(const Vec (&points)[8], const Distances (&distances)[8], AddPoint add)
{
    for (unsigned i = 0; i < 8; ++i)
    {
        for (unsigned bit = 1; bit <= 4; bit <<= 1)
        {
            if (i & bit)
                continue;
            const unsigned j = i | bit;
            double first = 0, last = 1;
            for (unsigned k = 0; k < 6; ++k)
            {
                const double a = distances[i][k], b = distances[j][k];
                if (a < 0 && b < 0)
                {
                    first = 2;
                    break;
                }
                if (a < 0)
                    first = (std::max)(first, a / (a - b));
                else if (b < 0)
                    last = (std::min)(last, a / (a - b));
            }
            if (first <= last)
            {
                const auto delta = points[j] - points[i];
                add(points[i] + delta * first);
                add(points[i] + delta * last);
            }
        }
    }
}

json UnknownBounds(const char* reason)
{
    return {{"in_frustum", nullptr}, {"fully_inside", nullptr}, {"clipped", nullptr},
            {"bounds_px", nullptr}, {"center_px", nullptr}, {"reason", reason}};
}

json ScreenBounds(const ProjectionView& view, const Mat& forward, const Mat& inverse, const AABB& bounds)
{
    const auto& lo = bounds.vMin;
    const auto& hi = bounds.vMax;
    if (!Finite({lo.x, lo.y, lo.z, 1}) || !Finite({hi.x, hi.y, hi.z, 1}) ||
        lo.x > hi.x || lo.y > hi.y || lo.z > hi.z)
        return UnknownBounds("no_bounds");

    Vec corners[8];
    Distances distances[8];
    unsigned anyOutside = 0, allOutside = 0x3fu;
    for (unsigned i = 0; i < 8; ++i)
    {
        corners[i] = TransformPoint({i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z, 1}, forward);
        distances[i] = ClipDistances(corners[i]);
        unsigned outside = 0;
        for (unsigned p = 0; p < 6; ++p)
            if (distances[i][p] < 0)
                outside |= 1u << p;
        anyOutside |= outside;
        allOutside &= outside;
    }
    double left = static_cast<double>(view.x) + view.width, right = view.x;
    double top = static_cast<double>(view.y) + view.height, bottom = view.y;
    auto add = [&](const Vec& clip) {
        if (clip.w <= 0)
            return;
        const Vec screen = ToScreen(clip, view);
        left = (std::min)(left, screen.x);
        right = (std::max)(right, screen.x);
        top = (std::min)(top, screen.y);
        bottom = (std::max)(bottom, screen.y);
    };
    if (!anyOutside)
    {
        for (const Vec& corner : corners)
            add(corner);
    }
    else if (!allOutside)
    {
        ClipEdges(corners, distances, add);
        // Also include frustum edges clipped by the box. This handles e.g. a near
        // plane enclosed by a very wide wall, with all eight corners off screen.
        for (unsigned i = 0; i < 8; ++i)
        {
            corners[i] = {i & 1 ? 1.0 : -1.0, i & 2 ? 1.0 : -1.0, i & 4 ? 1.0 : 0.0, 1};
            const Vec p = TransformPoint(corners[i], inverse);
            distances[i] = {p.x - lo.x * p.w, hi.x * p.w - p.x,
                            p.y - lo.y * p.w, hi.y * p.w - p.y,
                            p.z - lo.z * p.w, hi.z * p.w - p.z};
        }
        ClipEdges(corners, distances, add);
    }
    if (left > right || top > bottom)
        return {{"in_frustum", false}, {"fully_inside", false}, {"clipped", true},
                {"bounds_px", nullptr}, {"center_px", nullptr}};
    left = (std::max)(left, static_cast<double>(view.x));
    right = (std::min)(right, static_cast<double>(view.x) + view.width);
    top = (std::max)(top, static_cast<double>(view.y));
    bottom = (std::min)(bottom, static_cast<double>(view.y) + view.height);
    return {{"in_frustum", true}, {"fully_inside", !anyOutside}, {"clipped", anyOutside != 0},
            {"bounds_px", {left, top, right, bottom}}, {"center_px", {(left + right) / 2, (top + bottom) / 2}}};
}

bool ReadNumber(const json& source, double& value)
{
    if (!source.is_number())
        return false;
    value = source.get<double>();
    return std::isfinite(value) && std::abs(value) <= (std::numeric_limits<float>::max)();
}

bool ReadVector(const json& source, std::size_t count, Vec& value)
{
    if (!source.is_array() || source.size() != count)
        return false;
    for (std::size_t i = 0; i < count; ++i)
        if (!ReadNumber(source[i], value[i]))
            return false;
    return true;
}

json ProjectPoint(const ProjectionView& view, const Mat& forward, const Vec& point)
{
    const Vec clip = TransformPoint(point, forward);
    if (clip.w <= 0)
        return {{"pixel", nullptr}, {"depth", nullptr}, {"behind_camera", true}, {"in_frustum", false}};
    const Vec screen = ToScreen(clip, view);
    json behind = false;
    if (forward._14 == 0 && forward._24 == 0 && forward._34 == 0 && screen.z < 0)
    {
        // Orthographic w is constant. Distinguish a point behind the camera from
        // one between the eye and the near plane only when the eye is known.
        if (view.eye)
            behind = clip.z < TransformPoint({view.eye->x, view.eye->y, view.eye->z, 1}, forward).z;
        else
            behind = nullptr;
    }
    const auto distances = ClipDistances(clip);
    const bool inside = std::all_of(distances.begin(), distances.end(), [](double d) { return d >= 0; });
    return {{"pixel", {screen.x, screen.y}}, {"depth", screen.z}, {"behind_camera", behind}, {"in_frustum", inside}};
}

json FromScreen(const ProjectionView& view, const Mat& inverse, const Vec& pixel,
                const std::optional<double>& depth, const std::optional<Vec>& plane)
{
    const double x = (pixel.x - view.x) * 2 / view.width - 1;
    const double y = 1 - (pixel.y - view.y) * 2 / view.height;
    Vec origin = TransformPoint({x, y, depth.value_or(0), 1}, inverse);
    if (!Finite(origin) || origin.w == 0)
        return {{"world", nullptr}, {"reason", "point_at_infinity"}};
    origin /= origin.w;
    if (!Finite(origin))
        return {{"world", nullptr}, {"reason", "point_at_infinity"}};
    if (depth)
        return {{"world", {origin.x, origin.y, origin.z}}};

    // Start on the near plane so both perspective and parallel rays use the same
    // convention. A second point at mid-depth avoids an infinite far plane.
    const Vec sample = TransformPoint({x, y, 0.5, 1}, inverse);
    Vec direction = sample - origin * sample.w;
    const double length = Length3(direction);
    if (!std::isfinite(length) || length == 0)
        return {{"world", nullptr}, {"reason", "invalid_ray"}};
    direction /= length;
    if (!plane)
        return {{"origin", {origin.x, origin.y, origin.z}}, {"direction", {direction.x, direction.y, direction.z}}};

    auto dot = [&](const Vec& p) { return plane->x * p.x + plane->y * p.y + plane->z * p.z; };
    const double denominator = dot(direction);
    if (std::abs(denominator) < 1e-12)
        return {{"world", nullptr}, {"reason", "parallel_to_plane"}};
    const double distance = -(dot(origin) + plane->w) / denominator;
    if (distance < 0)
        return {{"world", nullptr}, {"reason", "behind_ray"}};
    const Vec hit = origin + direction * distance;
    if (!Finite(hit))
        return {{"world", nullptr}, {"reason", "point_at_infinity"}};
    return {{"world", {hit.x, hit.y, hit.z}}};
}

} // namespace

json ProjectScreenBounds(const ProjectionView& view, const AABB& bounds)
{
    Mat forward, inverse;
    if (!Prepare(view, forward, inverse))
        return UnknownBounds("invalid_camera");
    return ScreenBounds(view, forward, inverse, bounds);
}

AgentResponse CameraProjectionQuery(std::string_view command, const ProjectionView& view,
    const json& params, AgentDetailLevel detail, const std::vector<ProjectionBounds>& bounds)
{
    Mat forward, inverse;
    if (!Prepare(view, forward, inverse))
        return AgentResponse::Fail("invalid_camera", "The viewport or view-projection matrix is invalid.");
    if (!params.is_object())
        return AgentResponse::Fail("invalid_params", "Expected an object for camera parameters.");
    json result{{"viewport", {view.x, view.y, view.width, view.height}}};
    if (detail == AgentDetailLevel::Full || command == "camera.frustum")
        result["view_projection"] = view.viewProj.m;
    if (command == "camera.frustum")
    {
        // Row vectors: each clip coordinate is a dot product with one column.
        auto column = [&](int i) { return Vec(forward.m[i], forward.m[i + 4], forward.m[i + 8], forward.m[i + 12]); };
        const auto x = column(0), y = column(1), z = column(2), w = column(3);
        const Vec planes[] = {w + x, w - x, w + y, w - y, z, w - z};
        const char* keys[] = {"left", "right", "bottom", "top", "near", "far"};
        for (unsigned i = 0; i < 6; ++i)
        {
            const double length = Length3(planes[i]);
            if (length == 0)
                return AgentResponse::Fail("invalid_camera", "Cannot normalize a degenerate frustum plane.");
            const auto p = planes[i] / length;
            result["planes"][keys[i]] = {p.x, p.y, p.z, p.w};
        }
        result["projection"] = w.x == 0 && w.y == 0 && w.z == 0 ? "orthographic" : "perspective";
        return AgentResponse::Ok(std::move(result), detail);
    }

    json items = json::array();
    if (command == "camera.screen_bounds")
    {
        for (const auto& entry : bounds)
        {
            auto item = ScreenBounds(view, forward, inverse, entry.bounds);
            item["id"] = entry.id;
            items.push_back(std::move(item));
        }
    }
    else
    {
        const bool project = command == "camera.project";
        if (!project && command != "camera.screen_ray" && command != "camera.unproject")
            return AgentResponse::Fail("invalid_params", "Unknown camera operation.");
        const char* key = project ? "points" : "pixels";
        if (!params.contains(key) || !params.at(key).is_array() || params.at(key).empty() || params.at(key).size() > 4096)
            return AgentResponse::Fail("invalid_params", std::string(key) + " must be an array of 1..4096 coordinates.");
        const auto& input = params.at(key);
        std::optional<Vec> plane;
        std::optional<double> depth;
        if (command == "camera.unproject")
        {
            if (params.contains("plane") + params.contains("depth") + params.contains("depths") != 1)
                return AgentResponse::Fail("invalid_params", "Supply exactly one of plane, depth or depths.");
            if (params.contains("plane"))
            {
                Vec p;
                if (!ReadVector(params.at("plane"), 4, p) || Length3(p) == 0)
                    return AgentResponse::Fail("invalid_params", "Expected plane [nx, ny, nz, d] with nonzero normal.");
                plane = p / Length3(p);
                if (!Finite(*plane))
                    return AgentResponse::Fail("invalid_params", "Cannot normalize plane coefficients.");
            }
            if (params.contains("depths") &&
                (!params.at("depths").is_array() || params.at("depths").size() != input.size()))
                return AgentResponse::Fail("invalid_params", "Expected one depth per pixel.");
        }
        for (std::size_t i = 0; i < input.size(); ++i)
        {
            Vec p(0, 0, 0, 1);
            if (!ReadVector(input[i], project ? 3u : 2u, p))
                return AgentResponse::Fail("invalid_params", std::string("Invalid coordinate in ") + key +
                    " at index " + std::to_string(i));
            if (command == "camera.unproject" && !plane)
            {
                double d;
                const auto& raw = params.contains("depth") ? params.at("depth") : params.at("depths")[i];
                if (!ReadNumber(raw, d) || d < 0 || d > 1)
                    return AgentResponse::Fail("invalid_params", "Depth must be a finite number in [0, 1].");
                depth = d;
            }
            if (project)
                items.push_back(ProjectPoint(view, forward, p));
            else
            {
                auto item = FromScreen(view, inverse, p, depth, plane);
                item["in_viewport"] = p.x >= view.x && p.y >= view.y &&
                    p.x < static_cast<double>(view.x) + view.width && p.y < static_cast<double>(view.y) + view.height;
                items.push_back(std::move(item));
            }
        }
    }
    result["count"] = items.size();
    result["items"] = std::move(items);
    const bool summary = detail == AgentDetailLevel::Summary;
    return AgentResponse::Ok(std::move(result), detail, summary,
        summary ? std::vector<std::string>{"view_projection"} : std::vector<std::string>{});
}

} // namespace Aurora
