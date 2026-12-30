#include "Scene/Procedural/ProceduralPreview.h"
#include "Scene/Procedural/ProceduralQuality.h"

#include "Core/Reflection.h"
#include "Render/MeshGen/GlbExporter.h"

#include <algorithm>
#include <cctype>
#include <fstream>

namespace Aurora
{
namespace
{
using namespace MeshGen;
using nlohmann::json;

Vector2f Project(const Vector3f& p, const std::string& axis)
{
    if (axis == "x") return {p.y, p.z};
    if (axis == "y") return {p.x, p.z};
    return {p.x, p.y};
}

// Orthographic inspection view, independent of the active camera and renderer.
// Sampling the rotated mesh reuses the exact topmost-face test used for placement.
AABB2D SetupView(MeshNodeValue& node, const std::string& axis)
{
    AABB2D bounds;
    if (node.type == "mesh")
    {
        const Vector3f right(0.8f, 0.6f, 0), up(-0.36f, 0.48f, 0.8f), eye(0.48f, -0.64f, 0.6f);
        for (auto& p : node.mesh.positions)
        {
            p = Vector3f(p.Dot(right), p.Dot(up), p.Dot(eye));
            bounds.Merge(Vector2f(p.x, p.y));
        }
    }
    else if (node.sdf3d)
    {
        const auto box = node.sdf3d->EstimateBounds();
        if (IsValidAabb3(box)) bounds = AABB2D(Project(box.vMin, axis), Project(box.vMax, axis));
    }
    else if (node.sdf2d)
        bounds = node.sdf2d->EstimateBounds();
    if (!bounds.IsValid()) return AABB2D({-5, -5}, {5, 5});
    auto size = bounds.Size();
    const float extent = (std::max)({size.x, size.y, 1e-4f}) * 0.56f;
    return AABB2D(bounds.Center() - Vector2f(extent, extent), bounds.Center() + Vector2f(extent, extent));
}

// Limit line width to a fraction of the projected face altitude. A binary test
// against the neighbour's triangle ID turns all subpixel triangles solid black.
float WireCoverage(const RawTriangleMesh& mesh, const MeshNodeSample& sample, float pixel)
{
    const auto& indices = mesh.triangles[sample.triangle].idx;
    float coverage = 0;
    for (int i = 0; i < 3; ++i)
    {
        const auto& a = mesh.positions[indices[i]];
        const auto edge = mesh.positions[indices[(i + 1) % 3]] - a;
        const auto opposite = mesh.positions[indices[(i + 2) % 3]] - a;
        const float altitudeArea = std::abs(edge.Cross(opposite).z);
        const float pixelArea = pixel * std::hypot(edge.x, edge.y);
        const float width = (std::min)(0.17f * altitudeArea, 0.85f * pixelArea);
        if (width > 0)
            coverage = (std::max)(coverage, 1.0f - std::abs(edge.Cross(sample.position - a).z) / width);
    }
    return coverage;
}

Vector3f PreviewColor(const std::string& mode, const MeshNodeSample& s, float t, bool sdf, float pixel)
{
    if (!s.hit) return {0.07f, 0.09f, 0.13f};
    if (mode == "normal") return s.normal * 0.5f + Vector3f::ONE * 0.5f;
    if (mode == "value") return Vector3f::ONE * t;
    if (mode == "uv")
    {
        const float u = s.uv.x - std::floor(s.uv.x), v = s.uv.y - std::floor(s.uv.y);
        return {u, v, std::fmod(std::floor(u * 8) + std::floor(v * 8), 2.0f) * 0.6f + 0.15f};
    }
    if (sdf)
    {
        const float distance = std::abs(s.value) / pixel;
        if (distance < 0.8f) return Vector3f::ONE;
        const auto tint = s.value < 0 ? Vector3f(0.15f, 0.75f, 0.88f) : Vector3f(0.95f, 0.47f, 0.23f);
        return tint * (0.28f + 0.5f * std::exp(-distance * 0.04f) + 0.13f * std::cos(distance * 0.45f));
    }
    const float diffuse = (std::max)(0.0f, s.normal.Dot(Vector3f(-0.48f, 0.64f, 0.6f)));
    const auto albedo = Vector3f(0.17f, 0.42f, 0.44f) + Vector3f(0.82f, 0.54f, 0.46f) * t;
    return albedo * (0.38f + 0.62f * diffuse);
}
} // namespace

AgentResponse PreviewMeshNode(MeshNodeValue& node, const json& p)
{
    auto invalid = [](std::string msg) { return AgentResponse::Fail("invalid_params", std::move(msg)); };
    const auto file = p.value("path", "");
    if (file.find('\0') != std::string::npos) return invalid("Invalid PNG path.");
    const auto path = std::filesystem::u8path(file);
    auto ext = path.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (ext != ".png") return invalid("Preview requires a .png path.");
    if (std::filesystem::exists(path) && !std::filesystem::is_regular_file(path))
        return invalid("Preview path must be a regular file.");
    std::string error;
    std::uint64_t resolution = 256;
    if (p.contains("resolution") && !ReflectionDetail::ParseUInt64(p.at("resolution"), resolution, 8, 512, error))
        return invalid("resolution must be an integer in 8..512.");
    const auto mode = p.value("mode", "shaded");
    const bool mesh = node.type == "mesh";
    MeshQuality quality;
    if (mode == "quality")
    {
        if (!ProceduralQuality::Analyze(node, p, quality, error)) return invalid(error);
        if (!quality.complete) return invalid("Intersection budget exceeded. Use mesh.diagnose for partial results.");
    }
    else if (p.contains("intersections") || p.contains("require_closed") || p.contains("min_angle_deg") || p.contains("max_edge"))
        return invalid("Geometry checks require mode=quality.");
    unsigned channel = MaskCount;
    for (unsigned j = 0; j < MaskCount; ++j)
        if (mode == MaskNames[j]) channel = j;
    if (channel < MaskCount && !(node.mesh.processing.channels & (1u << channel)))
        return invalid("Missing vertex mask: " + mode);
    if (mode != "normal" && mode != "value" && mode != "shaded" &&
        !(mesh && (mode == "wireframe" || mode == "uv" || mode == "quality" || channel < MaskCount)))
        return invalid("Expected shaded, normal, value or (mesh only) wireframe, uv, quality, axis, convex, concave, occlusion.");
    const auto axis = p.value("axis", "z");
    const float slice = p.value("slice", 0.0f);
    if ((axis != "x" && axis != "y" && axis != "z") || !std::isfinite(slice) ||
        (!node.sdf3d && (p.contains("axis") || p.contains("slice"))))
        return invalid("axis (x, y, z) and slice apply only to sdf3d.");
    const float base = p.value("base_z", 0.0f), scale = p.value("scale_z", 1.0f);
    if (!(std::abs(base) <= 1e4f && std::abs(scale) <= 1e4f) ||
        (!node.height2d && (p.contains("base_z") || p.contains("scale_z"))))
        return invalid("base_z and scale_z apply only to height2d, range +/-10000.");
    auto bounds = SetupView(node, axis);
    if (p.contains("bounds"))
    {
        const auto& b = p.at("bounds");
        if (!b.contains("min") || !b.contains("max") ||
            !ReflectionDetail::ParseVec2(b.at("min"), bounds.vMin, -1e7, 1e7, error) ||
            !ReflectionDetail::ParseVec2(b.at("max"), bounds.vMax, -1e7, 1e7, error))
            return invalid("Expected bounds with min and max XY pairs. " + error);
    }
    const auto size = bounds.Size();
    if (!(size.x > 0 && size.y > 0 && std::isfinite(size.x + size.y))) return invalid("Empty preview bounds.");
    const std::size_t n = static_cast<std::size_t>(resolution);
    const float pixel = (std::max)(size.x, size.y) / float(n);
    std::vector<Vector3f> points;
    points.reserve(n * n);
    for (std::size_t y = 0; y < n; ++y)
    for (std::size_t x = 0; x < n; ++x)
    {
        const float u = bounds.vMin.x + (float(x) + 0.5f) * size.x / float(n);
        const float v = bounds.vMax.y - (float(y) + 0.5f) * size.y / float(n);
        if (axis == "x") points.emplace_back(slice, u, v);
        else if (axis == "y") points.emplace_back(u, slice, v);
        else points.emplace_back(u, v, slice);
    }
    std::vector<MeshNodeSample> samples;
    if (!node.Sample(points, samples, error, pixel * 0.5f)) return invalid(error);
    float lo = 1e30f, hi = -1e30f;
    std::size_t hits = 0;
    for (auto& s : samples)
    {
        if (!s.hit) continue;
        if (node.height2d)
        {
            s.value = base + s.value * scale;
            s.normal.x *= scale;
            s.normal.y *= scale;
            s.normal.Normalize();
        }
        if (channel < MaskCount) s.value = s.masks[channel];
        lo = (std::min)(lo, s.value);
        hi = (std::max)(hi, s.value);
        ++hits;
    }
    if (!hits) return invalid("No surface in preview bounds.");
    std::vector<std::uint8_t> pixels;
    pixels.reserve(4 * n * n);
    constexpr unsigned boundary = 1u << unsigned(MeshIssue::Boundary);
    const unsigned errors = (boundary - 1) | (1u << unsigned(MeshIssue::InvalidUV)) |
                            (p.value("require_closed", false) ? boundary : 0u);
    const auto byte = [](float v) { return std::uint8_t(std::clamp(ClampFinite(v), 0.0f, 1.0f) * 255 + 0.5f); };
    for (std::size_t i = 0; i < samples.size(); ++i)
    {
        const auto& s = samples[i];
        const float t = hi > lo ? (s.value - lo) / (hi - lo) : 0.5f;
        auto color = PreviewColor(mode, s, t, node.sdf2d || node.sdf3d, pixel);
        if (channel < MaskCount && s.hit) color = Vector3f::ONE * s.value;
        if (mode == "quality" && s.hit)
        {
            const unsigned flags = quality.faceIssues[s.triangle];
            color = (flags & errors) ? Vector3f(1, .15f, .12f) :
                    (flags & ~boundary) ? Vector3f(1, .65f, .08f) :
                    (flags & boundary) ? Vector3f(.18f, .65f, 1) : Vector3f(.18f, .58f, .48f);
        }
        if ((mode == "wireframe" || mode == "quality") && s.hit)
            color *= 1.0f - 0.92f * WireCoverage(node.mesh, s, pixel);
        pixels.insert(pixels.end(), {byte(color.x), byte(color.y), byte(color.z), 255});
    }
    std::vector<std::uint8_t> png;
    if (!EncodeRgba8Png(int(n), int(n), pixels.data(), png, error))
        return AgentResponse::Fail("preview_failed", error);
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(png.data()), png.size());
    output.close();
    if (!output) return AgentResponse::Fail("io_error", "Could not write PNG: " + path.u8string());
    json result{{"path", std::filesystem::absolute(path).u8string()}, {"graph_node", node.id}, {"type", node.type},
        {"mode", mode}, {"width", n}, {"height", n}, {"min", lo}, {"max", hi}, {"hits", hits},
        {"bounds", {{"min", {bounds.vMin.x, bounds.vMin.y}}, {"max", {bounds.vMax.x, bounds.vMax.y}}}}};
    if (node.sdf3d) { result["axis"] = axis; result["slice"] = slice; }
    if (mesh) { result["vertices"] = node.mesh.positions.size(); result["triangles"] = node.mesh.triangles.size(); }
    return AgentResponse::Ok(std::move(result));
}
} // namespace Aurora
