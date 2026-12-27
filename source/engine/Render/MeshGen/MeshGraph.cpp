#include "Render/MeshGen/MeshGraph.h"
#include "Render/MeshGen/DualContouring.h"
#include "Render/MeshGen/Heightfield2D.h"
#include "Render/MeshGen/MeshOps.h"
#include "Render/MeshGen/MeshTopology.h"
#include "Render/MeshGen/MeshRefine.h"
#include "Render/MeshGen/MeshOptimize.h"
#include "Render/MeshGen/ProfileMesh.h"
#include "Render/MeshGen/Sdf2D.h"
#include "Render/MeshGen/Sdf3D.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

namespace Aurora::MeshGen
{
namespace
{

using nlohmann::json;

enum class PortType : std::uint8_t
{
    Sdf2D = 0,
    Height2D,
    Sdf3D,
    Mesh,
};

const char* PortTypeName(PortType t)
{
    switch (t)
    {
    case PortType::Sdf2D: return "sdf2d";
    case PortType::Height2D: return "height2d";
    case PortType::Sdf3D: return "sdf3d";
    case PortType::Mesh: return "mesh";
    }
    return "unknown";
}

struct OpMeta
{
    const char* name;
    PortType outType;
    const char* paramsHint;
};

constexpr OpMeta kOpRegistry[] = {
    // 2D SDF (21)
    {"circle_2d", PortType::Sdf2D, "radius"},
    {"box_2d", PortType::Sdf2D, "size[2], round?"},
    {"ellipse_2d", PortType::Sdf2D, "radii[2]"},
    {"ring_2d", PortType::Sdf2D, "outer_radius, inner_radius"},
    {"regular_polygon_2d", PortType::Sdf2D, "radius, sides"},
    {"star_2d", PortType::Sdf2D, "outer_radius, inner_radius, points"},
    {"capsule_2d", PortType::Sdf2D, "a[2], b[2], radius"},
    {"arc_2d", PortType::Sdf2D, "radius, aperture_deg, thickness, angle_offset_deg?"},
    {"polygon_2d", PortType::Sdf2D, "points[[x,y],...]"},
    {"union_2d", PortType::Sdf2D, "a+b | inputs[]"},
    {"subtract_2d", PortType::Sdf2D, "a, b"},
    {"intersect_2d", PortType::Sdf2D, "a+b | inputs[]"},
    {"smooth_union_2d", PortType::Sdf2D, "a+b | inputs[], k"},
    {"smooth_subtract_2d", PortType::Sdf2D, "a, b, k"},
    {"smooth_intersect_2d", PortType::Sdf2D, "a+b | inputs[], k"},
    {"transform_2d", PortType::Sdf2D, "source, translate[2]?, rotate_deg?, scale[2]|num?"},
    {"mirror_2d", PortType::Sdf2D, "source, axis('x'|'y'), offset?"},
    {"repeat_2d", PortType::Sdf2D, "source, spacing[2], count_min[2]?, count_max[2]?"},
    {"polar_repeat_2d", PortType::Sdf2D, "source, count, offset_deg?"},
    {"round_2d", PortType::Sdf2D, "source, radius"},
    {"onion_2d", PortType::Sdf2D, "source, thickness"},
    // Height2D (12)
    {"noise_height", PortType::Height2D, "frequency?, seed?"},
    {"fbm_height", PortType::Height2D, "frequency?, octaves?, lacunarity?, gain?, seed?"},
    {"ridged_height", PortType::Height2D, "frequency?, octaves?, lacunarity?, gain?, seed?"},
    {"voronoi_height", PortType::Height2D, "frequency?, jitter?, edges?, seed?"},
    {"ramp_height", PortType::Height2D, "direction[2]?, start?, end?, low?, high?"},
    {"radial_height", PortType::Height2D, "center[2]?, radius?, peak?, falloff?"},
    {"sdf2d_height", PortType::Height2D, "profile(sdf2d), height?, bevel?, invert?"},
    {"warp_height", PortType::Height2D, "source, field_x, field_y?, strength?"},
    {"terrace_height", PortType::Height2D, "source, steps?, smoothness?"},
    {"clamp_height", PortType::Height2D, "source, min, max"},
    {"remap_height", PortType::Height2D, "source, in_min?, in_max?, out_min?, out_max?, exponent?"},
    {"blend_height", PortType::Height2D, "a, b, mode('add'|'multiply'|'max'|'min'|'mix')?, weight?"},
    // 3D SDF (31)
    {"sphere", PortType::Sdf3D, "radius"},
    {"box", PortType::Sdf3D, "size[3], round?"},
    {"cylinder", PortType::Sdf3D, "radius, height, round?"},
    {"cone", PortType::Sdf3D, "radius, height"},
    {"capped_cone", PortType::Sdf3D, "radius_bottom, radius_top, height"},
    {"torus", PortType::Sdf3D, "major_radius, minor_radius"},
    {"capsule", PortType::Sdf3D, "a[3], b[3], radius"},
    {"ellipsoid", PortType::Sdf3D, "radii[3]"},
    {"plane", PortType::Sdf3D, "normal[3]?, offset?"},
    {"extrude_2d", PortType::Sdf3D, "profile(sdf2d), height, bevel?"},
    {"lathe_2d", PortType::Sdf3D, "profile(sdf2d), offset?, sweep_deg?"},
    {"sweep_2d", PortType::Sdf3D,
     "profile(sdf2d), points[[x,y,z],...], closed?, subdivisions?, scale_start?, scale_end?, twist_deg?, cap_ends?"},
    {"loft_2d", PortType::Sdf3D, "profiles[sdf2d...], heights[num...]"},
    {"heightfield_3d", PortType::Sdf3D, "height(height2d), size_xy[2], base_z?, scale_z?, thickness?, step_scale?"},
    {"union", PortType::Sdf3D, "a+b | inputs[]"},
    {"subtract", PortType::Sdf3D, "a, b"},
    {"intersect", PortType::Sdf3D, "a+b | inputs[]"},
    {"smooth_union", PortType::Sdf3D, "a+b | inputs[], k"},
    {"smooth_subtract", PortType::Sdf3D, "a, b, k"},
    {"smooth_intersect", PortType::Sdf3D, "a+b | inputs[], k"},
    {"transform", PortType::Sdf3D, "source, translate[3]?, rotate_euler_deg[3]?, scale[3]|num?"},
    {"round", PortType::Sdf3D, "source, radius"},
    {"shell", PortType::Sdf3D, "source, thickness"},
    {"mirror", PortType::Sdf3D, "source, axis('x'|'y'|'z'), offset?"},
    {"repeat", PortType::Sdf3D, "source, spacing[3], count_min[3]?, count_max[3]?"},
    {"polar_repeat", PortType::Sdf3D, "source, count, axis('x'|'y'|'z')?, offset_deg?"},
    {"bend", PortType::Sdf3D, "source, angle_deg, axis?, bend_axis?"},
    {"twist", PortType::Sdf3D, "source, rate_deg, axis?"},
    {"taper", PortType::Sdf3D, "source, scale_bottom, scale_top, z_min, z_max"},
    {"displace", PortType::Sdf3D,
     "source, noise_type('fbm'|'ridged'|'voronoi'|'gyroid')?, frequency?, amplitude?, octaves?, seed?, step_scale?"},
    {"material", PortType::Sdf3D, "source, slot"},
    {"mesh_refine", PortType::Mesh, "source, selection?, max_edge?, iterations?, angle_deg?, mask?, threshold?, bounds_min?, bounds_max?"},
    {"mesh_bevel", PortType::Mesh, "source, width, angle_deg?, selection?, segments?, clamp_width?, bevel_slot?"},
    {"mesh_curvature_mask", PortType::Mesh, "source, angle_deg?"},
    {"mesh_occlusion_mask", PortType::Mesh, "source, radius, samples?"},
    {"mesh_retriangulate", PortType::Mesh, "source, min_angle_deg?, max_displacement?, crease_deg?, iterations?"},
    {"mesh_simplify", PortType::Mesh, "source, ratio, target_error?, min_angle_deg?, max_edge?"},
    {"mesh_bend", PortType::Mesh, "source, angle_deg, axis?, range?"},
    {"mesh_twist", PortType::Mesh, "source, angle_deg, axis?, range?"},
    {"mesh_taper", PortType::Mesh, "source, end_scale, axis?, range?"},
    {"mesh_noise_displace", PortType::Mesh, "source, amplitude, frequency?, seed?, axis?, range?"},
    {"mesh_vertex_mask", PortType::Mesh, "source, axis?, range?"},
    // Explicit boundary meshes
    {"mesh_beveled_box", PortType::Mesh, "size[3], bevel?, bevel_segments?, slot?, uv_world_scale?"},
    {"mesh_beveled_cylinder", PortType::Mesh,
     "radius, height, segments?, bevel?, bevel_segments?, slot?, uv_world_scale?"},
    {"mesh_profile_extrude", PortType::Mesh, "section[[x,y]...], height, caps?, slot?, uv_world_scale?"},
    {"mesh_sweep", PortType::Mesh, "section[[x,y]...], path[[x,y,z]...], closed?, caps?, slot?, uv_world_scale?"},
    {"mesh_loft", PortType::Mesh, "sections[[[x,y]...]...], heights[num...], caps?, slot?, uv_world_scale?"},
    {"mesh_corrugate", PortType::Mesh, "size[width,depth,height], periods?, slot?, uv_world_scale?"},
    // Mesh
    {"sdf_to_mesh", PortType::Mesh,
     "source(sdf3d), bounds{min,max}?, resolution[3]|int?, sharpness?, uv_world_scale?, use_block_culling?"},
    {"contour_extrude", PortType::Mesh,
     "profile(sdf2d), height, bevel?, bevel_segments?, resolution?, simplify_angle_deg?, slot?, uv_world_scale?"},
    {"contour_lathe", PortType::Mesh,
     "profile(sdf2d), offset?, sweep_deg?, segments?, resolution?, simplify_angle_deg?, slot?, uv_world_scale?"},
    {"heightfield_to_mesh", PortType::Mesh,
     "height(height2d), size_xy[2], resolution_xy[2]|int?, base_z?, scale_z?, solid_bottom?, bottom_z?, slot?, "
     "uv_world_scale?"},
    {"mesh_merge", PortType::Mesh, "inputs[mesh...]"},
    {"mesh_transform", PortType::Mesh,
     "source, translate[3]?, rotate_euler_deg[3]?, scale[3]|num?, pivot('none'|'center'|'bottom'|'top')?"},
    {"mesh_array", PortType::Mesh, "source, mode('linear'|'radial'|'grid'), count|columns/rows, ..."},
    {"mesh_scatter", PortType::Mesh,
     "target(mesh), instance(mesh), count, seed?, align_normal?, max_slope_deg?, min_distance?, yaw_range_deg[2]?, "
     "scale_range[2]?, offset_along_normal?"},
    {"mesh_smooth", PortType::Mesh, "source, iterations?, lambda?, mu?"},
    {"uv_map", PortType::Mesh,
     "source, mode('triplanar_box'|'planar'|'cylindrical'|'spherical'|'uv_transform'), axis?, world_scale?, scale[2]?, "
     "offset[2]?, rotate_deg?"},
    {"assign_material", PortType::Mesh, "source, slot, from_slot?"},
    {"compute_normals", PortType::Mesh, "source, crease_angle_deg?"},
};

const OpMeta* FindOpMeta(const std::string& op)
{
    for (const auto& m : kOpRegistry)
        if (op == m.name)
            return &m;
    return nullptr;
}

bool SubstituteParamsRecursive(const json& in, const json& params, json& out, int depth, std::string& error)
{
    if (depth > 32)
    {
        error = "Parameter substitution exceeded max nesting depth.";
        return false;
    }
    if (in.is_object())
    {
        if (in.size() == 1 && in.contains("$param"))
        {
            if (!in["$param"].is_string())
            {
                error = "$param value must be a string parameter name.";
                return false;
            }
            const std::string key = in["$param"].get<std::string>();
            if (!params.contains(key))
            {
                error = "Unknown parameter '$param': " + key;
                return false;
            }
            out = params[key];
            return true;
        }
        out = json::object();
        for (auto it = in.begin(); it != in.end(); ++it)
        {
            json child;
            if (!SubstituteParamsRecursive(it.value(), params, child, depth + 1, error))
                return false;
            out[it.key()] = std::move(child);
        }
        return true;
    }
    if (in.is_array())
    {
        out = json::array();
        for (const auto& elem : in)
        {
            json child;
            if (!SubstituteParamsRecursive(elem, params, child, depth + 1, error))
                return false;
            out.push_back(std::move(child));
        }
        return true;
    }
    out = in;
    return true;
}

struct FieldReader
{
    const std::string& nodeId;
    const json& obj;
    // Only set while validating the examples for full discovery. Keep defaults
    // and limits on the same path as the actual operator decoder.
    json* fields = nullptr;
    std::set<std::string> consumed{"op"};

    void DescribeVector(const char* key, bool required, const json& fallback)
    {
        auto& field = (*fields)[key];
        field = {{"type", "array"}, {"required", required}, {"items", {{"type", "number"}}},
            {"minItems", fallback.size()}, {"maxItems", fallback.size()}};
        if (!required) field["default"] = fallback;
    }

    void DescribeScale(const char* key, int size, bool allowNegative)
    {
        auto& field = (*fields)[key];
        field = {{"type", {"number", "array"}}, {"required", false}, {"default", 1.0},
            {"minItems", size}, {"maxItems", size}, {"items", {{"type", "number"}}}};
        const char* constraint = allowNegative ? "exclusive_abs_minimum" : "exclusiveMinimum";
        field[constraint] = field["items"][constraint] = 1e-4;
    }

    bool RequireNum(const char* key, float& out, float lo, float hi, std::string& err)
    {
        consumed.insert(key);
        if (fields) (*fields)[key] = {{"type", "number"}, {"required", true}, {"minimum", lo}, {"maximum", hi}};
        if (!obj.contains(key) || !obj[key].is_number())
        {
            err = nodeId + ": missing or non-numeric field '" + key + "'.";
            return false;
        }
        const double v = obj[key].get<double>();
        if (!std::isfinite(v) || v < lo || v > hi)
        {
            err = nodeId + ": field '" + key + "' out of range.";
            return false;
        }
        out = static_cast<float>(v);
        return true;
    }

    bool OptNum(const char* key, float fallback, float lo, float hi, float& out, std::string& err)
    {
        consumed.insert(key);
        if (fields) (*fields)[key] = {{"type", "number"}, {"required", false},
            {"default", fallback}, {"minimum", lo}, {"maximum", hi}};
        if (!obj.contains(key))
        {
            out = fallback;
            return true;
        }
        if (!obj[key].is_number())
        {
            err = nodeId + ": field '" + key + "' must be a number.";
            return false;
        }
        const double v = obj[key].get<double>();
        if (!std::isfinite(v) || v < lo || v > hi)
        {
            err = nodeId + ": field '" + key + "' out of range.";
            return false;
        }
        out = static_cast<float>(v);
        return true;
    }

    bool OptInt(const char* key, int fallback, int lo, int hi, int& out, std::string& err)
    {
        consumed.insert(key);
        if (fields) (*fields)[key] = {{"type", "integer"}, {"required", false},
            {"default", fallback}, {"minimum", lo}, {"maximum", hi}};
        if (!obj.contains(key))
        {
            out = fallback;
            return true;
        }
        if (!obj[key].is_number_integer())
        {
            err = nodeId + ": field '" + key + "' must be an integer.";
            return false;
        }
        const std::int64_t v = obj[key].get<std::int64_t>();
        if (v < lo || v > hi)
        {
            err = nodeId + ": field '" + key + "' out of integer range.";
            return false;
        }
        out = static_cast<int>(v);
        return true;
    }

    bool OptU64(const char* key, std::uint64_t fallback, std::uint64_t& out, std::string& err)
    {
        consumed.insert(key);
        if (fields) (*fields)[key] = {{"type", "integer"}, {"required", false}, {"default", fallback},
            {"minimum", 0}, {"maximum", (std::numeric_limits<std::int64_t>::max)()}};
        if (!obj.contains(key))
        {
            out = fallback;
            return true;
        }
        if (!obj[key].is_number_integer() || obj[key].get<std::int64_t>() < 0)
        {
            err = nodeId + ": field '" + key + "' must be a nonnegative integer.";
            return false;
        }
        out = obj[key].get<std::uint64_t>();
        return true;
    }

    bool OptBool(const char* key, bool fallback, bool& out, std::string& err)
    {
        consumed.insert(key);
        if (fields) (*fields)[key] = {{"type", "boolean"}, {"required", false}, {"default", fallback}};
        if (!obj.contains(key))
        {
            out = fallback;
            return true;
        }
        if (!obj[key].is_boolean())
        {
            err = nodeId + ": field '" + key + "' must be a boolean.";
            return false;
        }
        out = obj[key].get<bool>();
        return true;
    }

    bool OptStr(const char* key, const std::string& fallback, std::string& out, std::string& err)
    {
        consumed.insert(key);
        if (fields) (*fields)[key] = {{"type", "string"}, {"required", false}, {"default", fallback}};
        if (!obj.contains(key))
        {
            out = fallback;
            return true;
        }
        if (!obj[key].is_string())
        {
            err = nodeId + ": field '" + key + "' must be a string.";
            return false;
        }
        out = obj[key].get<std::string>();
        return true;
    }

    bool ReqStr(const char* key, std::string& out, std::string& err)
    {
        consumed.insert(key);
        if (fields) (*fields)[key] = {{"type", "string"}, {"required", true}};
        if (!obj.contains(key) || !obj[key].is_string())
        {
            err = nodeId + ": missing or non-string field '" + key + "'.";
            return false;
        }
        out = obj[key].get<std::string>();
        return true;
    }

    bool ReadVec2(const char* key, bool required, const Vector2f& fallback, Vector2f& out, std::string& err)
    {
        consumed.insert(key);
        if (fields) DescribeVector(key, required, {fallback.x, fallback.y});
        if (!obj.contains(key))
        {
            if (required) { err = nodeId + ": missing vec2 field '" + key + "'."; return false; }
            out = fallback;
            return true;
        }
        const json& v = obj[key];
        if (!v.is_array() || v.size() != 2 || !v[0].is_number() || !v[1].is_number())
        {
            err = nodeId + ": field '" + key + "' must be [x, y].";
            return false;
        }
        out = Vector2f(v[0].get<float>(), v[1].get<float>());
        return std::isfinite(out.x) && std::isfinite(out.y);
    }

    bool ReadVec3(const char* key, bool required, const Vector3f& fallback, Vector3f& out, std::string& err)
    {
        consumed.insert(key);
        if (fields) DescribeVector(key, required, {fallback.x, fallback.y, fallback.z});
        if (!obj.contains(key))
        {
            if (required) { err = nodeId + ": missing vec3 field '" + key + "'."; return false; }
            out = fallback;
            return true;
        }
        const json& v = obj[key];
        if (!v.is_array() || v.size() != 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number())
        {
            err = nodeId + ": field '" + key + "' must be [x, y, z].";
            return false;
        }
        out = Vector3f(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
        return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
    }

    bool ReadScaleVec2(const char* key, Vector2f& out, std::string& err)
    {
        consumed.insert(key);
        if (fields) DescribeScale(key, 2, false);
        if (!obj.contains(key)) { out = Vector2f(1.0f, 1.0f); return true; }
        const json& v = obj[key];
        if (v.is_number())
        {
            const float s = v.get<float>();
            out = Vector2f(s, s);
            return std::isfinite(s) && s > 1e-4f;
        }
        if (v.is_array() && v.size() == 2 && v[0].is_number() && v[1].is_number())
        {
            out = Vector2f(v[0].get<float>(), v[1].get<float>());
            return std::isfinite(out.x) && std::isfinite(out.y) && out.x > 1e-4f && out.y > 1e-4f;
        }
        err = nodeId + ": field '" + key + "' must be a positive number or [sx, sy].";
        return false;
    }

    bool ReadScaleVec3(const char* key, Vector3f& out, bool allowNegative, std::string& err)
    {
        consumed.insert(key);
        if (fields) DescribeScale(key, 3, allowNegative);
        if (!obj.contains(key)) { out = Vector3f::ONE; return true; }
        const json& v = obj[key];
        auto ok = [&](float s) {
            return std::isfinite(s) && (allowNegative ? (std::fabs(s) > 1e-4f) : (s > 1e-4f));
        };
        if (v.is_number())
        {
            const float s = v.get<float>();
            if (!ok(s)) { err = nodeId + ": invalid scale in '" + key + "'."; return false; }
            out = Vector3f(s, s, s);
            return true;
        }
        if (v.is_array() && v.size() == 3 && v[0].is_number() && v[1].is_number() && v[2].is_number())
        {
            out = Vector3f(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
            if (!ok(out.x) || !ok(out.y) || !ok(out.z)) { err = nodeId + ": invalid scale in '" + key + "'."; return false; }
            return true;
        }
        err = nodeId + ": field '" + key + "' must be a number or [sx, sy, sz].";
        return false;
    }

    bool ReadAxis(const char* key, int fallback, int& out, std::string& err)
    {
        consumed.insert(key);
        if (fields) (*fields)[key] = {{"type", "string"}, {"required", false},
            {"default", std::string(1, "xyz"[fallback])}, {"enum", {"x", "y", "z"}}};
        if (!obj.contains(key)) { out = fallback; return true; }
        if (!obj[key].is_string()) { err = nodeId + ": axis must be 'x', 'y', or 'z'."; return false; }
        const std::string s = obj[key].get<std::string>();
        if (s == "x" || s == "X") { out = 0; return true; }
        if (s == "y" || s == "Y") { out = 1; return true; }
        if (s == "z" || s == "Z") { out = 2; return true; }
        err = nodeId + ": invalid axis '" + s + "'.";
        return false;
    }

    bool CheckNoUnknown(std::string& err) const
    {
        for (auto it = obj.begin(); it != obj.end(); ++it)
        {
            if (!consumed.count(it.key()))
            {
                err = nodeId + ": unknown field '" + it.key() + "' for op '" + obj.value("op", std::string{}) + "'.";
                return false;
            }
        }
        return true;
    }
};

SdfBoolOp ParseBoolOpName(const std::string& op)
{
    if (op == "union" || op == "union_2d") return SdfBoolOp::Union;
    if (op == "subtract" || op == "subtract_2d") return SdfBoolOp::Subtract;
    if (op == "intersect" || op == "intersect_2d") return SdfBoolOp::Intersect;
    if (op == "smooth_union" || op == "smooth_union_2d") return SdfBoolOp::SmoothUnion;
    if (op == "smooth_subtract" || op == "smooth_subtract_2d") return SdfBoolOp::SmoothSubtract;
    return SdfBoolOp::SmoothIntersect;
}

bool IsBoolOp(const std::string& op)
{
    return op == "union" || op == "subtract" || op == "intersect" ||
        op == "smooth_union" || op == "smooth_subtract" || op == "smooth_intersect" ||
        op == "union_2d" || op == "subtract_2d" || op == "intersect_2d" ||
        op == "smooth_union_2d" || op == "smooth_subtract_2d" || op == "smooth_intersect_2d";
}

// One mapping for dependency traversal and the machine-readable schema. In
// particular, capsule.a/b and the numeric height of an extrusion are values.
const char* ReferenceType(const std::string& op, std::string_view key, PortType output)
{
    if (key == "source") return op == "sdf_to_mesh" ? "sdf3d" : PortTypeName(output);
    if (key == "profile" || key == "profiles") return "sdf2d";
    if (key == "height" && (op == "heightfield_3d" || op == "heightfield_to_mesh")) return "height2d";
    if (key == "field_x" || key == "field_y") return "height2d";
    if (key == "target" || key == "instance") return "mesh";
    if ((key == "a" || key == "b") && (IsBoolOp(op) || op == "blend_height")) return PortTypeName(output);
    if (key == "inputs") return PortTypeName(output);
    return nullptr;
}

bool CollectNodeRefs(const std::string& nodeId, const json& obj, PortType output,
    std::vector<std::string>& outRefs, std::string& error)
{
    outRefs.clear();
    const std::string op = obj.value("op", std::string{});
    for (const char* k : {"source", "a", "b", "profile", "height", "field_x", "field_y", "target", "instance"})
    {
        if (!obj.contains(k) || !ReferenceType(op, k, output))
            continue;
        if (!obj[k].is_string())
        {
            error = nodeId + ": reference field '" + k + "' must be a string node id.";
            return false;
        }
        outRefs.push_back(obj[k].get<std::string>());
    }
    for (const char* arrKey : {"inputs", "profiles"})
    {
        if (obj.contains(arrKey))
        {
            if (!obj[arrKey].is_array())
            {
                error = nodeId + ": reference list '" + arrKey + "' must be an array of node ids.";
                return false;
            }
            for (const auto& item : obj[arrKey])
            {
                if (!item.is_string())
                {
                    error = nodeId + ": reference list '" + arrKey + "' elements must be strings.";
                    return false;
                }
                outRefs.push_back(item.get<std::string>());
            }
        }
    }
    return true;
}

bool DecodeRefine(FieldReader& fr, RefineOptions& opts, std::string& error)
{
    using Selection = RefineOptions::Selection;
    std::string selection, mask;
    if (!fr.OptStr("selection", "all", selection, error) ||
        !fr.OptNum("max_edge", 0, 0, 1e6f, opts.maxEdge, error) ||
        !fr.OptInt("iterations", 1, 1, 6, opts.iterations, error))
        return false;
    if (selection == "crease")
        opts.selection = Selection::Crease;
    else if (selection == "boundary")
        opts.selection = Selection::Boundary;
    else if (selection == "bounds")
        opts.selection = Selection::Bounds;
    else if (selection == "mask")
        opts.selection = Selection::Mask;
    else if (selection != "all")
    {
        error = fr.nodeId + ": unknown refinement selection";
        return false;
    }
    if (selection == "crease" || fr.fields)
        if (!fr.OptNum("angle_deg", 30, .01f, 180, opts.angleDeg, error))
            return false;
    if (selection == "mask" || fr.fields)
    {
        if (!fr.OptStr("mask", "axis", mask, error) ||
            !fr.OptNum("threshold", .5f, 0, 1, opts.threshold, error))
            return false;
        const auto found = std::find(std::begin(MaskNames), std::end(MaskNames), mask);
        opts.channel = static_cast<unsigned>(found - std::begin(MaskNames));
        if (opts.channel == MaskCount)
        {
            error = fr.nodeId + ": unknown refinement mask";
            return false;
        }
    }
    if (selection == "bounds" || fr.fields)
    {
        if (!fr.ReadVec3("bounds_min", selection == "bounds", Vector3f::ZERO, opts.lower, error) ||
            !fr.ReadVec3("bounds_max", selection == "bounds", Vector3f::ONE, opts.upper, error))
            return false;
        for (int i = 0; i < 3; ++i)
            if (opts.lower[i] > opts.upper[i])
            {
                error = fr.nodeId + ": inverted refinement bounds";
                return false;
            }
    }
    return fr.CheckNoUnknown(error);
}

bool DecodeProfile(FieldReader& fr, const std::string& op, ProfileMeshParams& p, std::string& error)
{
    using Shape = ProfileShape;
    if (!fr.OptStr("slot", "default", p.slot, error) ||
        !fr.OptNum("uv_world_scale", 1, 1e-3f, 1e4f, p.uvWorldScale, error))
        return false;
    if (op == "mesh_beveled_box" || op == "mesh_beveled_cylinder")
    {
        if (!fr.OptNum("bevel", 0, 0, 1e4f, p.bevel, error) ||
            !fr.OptInt("bevel_segments", 2, 1, 16, p.bevelSegments, error))
            return false;
        if (op == "mesh_beveled_box")
            return fr.ReadVec3("size", true, Vector3f::ONE, p.size, error);
        p.shape = Shape::Cylinder;
        return fr.RequireNum("radius", p.radius, 1e-4f, 1e4f, error) &&
               fr.RequireNum("height", p.height, 1e-4f, 1e4f, error) &&
               fr.OptInt("segments", 24, 3, 256, p.segments, error);
    }
    if (op == "mesh_corrugate")
    {
        p.shape = Shape::CorrugatedSheet;
        return fr.ReadVec3("size", true, Vector3f::ONE, p.size, error) &&
               fr.OptInt("periods", 8, 1, 1024, p.segments, error);
    }

    auto array = [&](const char* key, size_t low, size_t high)
    {
        fr.consumed.insert(key);
        if (fr.fields)
            (*fr.fields)[key] = {{"type", "array"}, {"required", true}, {"minItems", low}, {"maxItems", high}};
        if (fr.obj.contains(key) && fr.obj[key].is_array() && fr.obj[key].size() >= low && fr.obj[key].size() <= high)
            return true;
        error = fr.nodeId + ": missing or invalid array " + key;
        return false;
    };
    auto number = [](const json& x) { return x.is_number() && std::fabs(x.get<double>()) <= 1e4; };
    auto decodeSection = [&](const json& section)
    {
        if (!section.is_array() || section.size() < 3 || section.size() > 256)
            return false;
        p.sections.emplace_back();
        for (const auto& q : section)
        {
            if (!q.is_array() || q.size() != 2 || !number(q[0]) || !number(q[1]))
                return false;
            p.sections.back().emplace_back(q[0].get<float>(), q[1].get<float>());
        }
        return true;
    };
    if (!fr.OptBool("caps", true, p.caps, error))
        return false;
    if (op == "mesh_loft")
    {
        p.shape = Shape::Loft;
        if (!array("sections", 2, 256) || !array("heights", 2, 256))
            return false;
        for (const auto& s : fr.obj["sections"])
            if (!decodeSection(s))
            {
                error = fr.nodeId + ": malformed loft section.";
                return false;
            }
        for (const auto& h : fr.obj["heights"])
        {
            if (!number(h))
            {
                error = fr.nodeId + ": invalid loft height.";
                return false;
            }
            p.heights.push_back(h.get<float>());
        }
        return true;
    }
    if (!array("section", 3, 256) || !decodeSection(fr.obj["section"]))
    {
        error = fr.nodeId + ": expected 3..256 section points [x,y].";
        return false;
    }
    if (op == "mesh_profile_extrude")
    {
        p.shape = Shape::Extrude;
        return fr.RequireNum("height", p.height, 1e-4f, 1e4f, error);
    }
    p.shape = Shape::Sweep;
    if (!fr.OptBool("closed", false, p.closed, error) || !array("path", 2, 4096))
        return false;
    for (const auto& q : fr.obj["path"])
    {
        if (!q.is_array() || q.size() != 3 || !number(q[0]) || !number(q[1]) || !number(q[2]))
        {
            error = fr.nodeId + ": malformed sweep point [x,y,z].";
            return false;
        }
        p.path.emplace_back(q[0].get<float>(), q[1].get<float>(), q[2].get<float>());
    }
    return true;
}

struct CompiledDag
{
    json nodes;
    std::string output;
    std::vector<std::string> order;
    std::unordered_map<std::string, PortType> types;
};

bool CompileDag(const json& resolved, const MeshEvalBudget& budget, CompiledDag& out, std::string& error,
    bool requireMesh = true)
{
    if (!resolved.is_object() || !resolved.contains("nodes") || !resolved["nodes"].is_object() ||
        !resolved.contains("output") || !resolved["output"].is_string())
    {
        error = "MeshGraph requires object 'nodes' and string 'output'.";
        return false;
    }
    out.nodes = resolved["nodes"];
    out.output = resolved["output"].get<std::string>();
    if (out.nodes.empty() || out.nodes.size() > budget.maxNodes)
    {
        error = "MeshGraph node count must be in [1, maxNodes].";
        return false;
    }
    if (!out.nodes.contains(out.output))
    {
        error = "MeshGraph output node not found: " + out.output;
        return false;
    }

    // Determine port types for all nodes.
    for (auto it = out.nodes.begin(); it != out.nodes.end(); ++it)
    {
        if (!it.value().is_object() || !it.value().contains("op") || !it.value()["op"].is_string())
        {
            error = it.key() + ": node must be an object with string 'op'.";
            return false;
        }
        const std::string op = it.value()["op"].get<std::string>();
        const OpMeta* meta = FindOpMeta(op);
        if (!meta)
        {
            error = it.key() + ": unknown MeshGraph op '" + op + "'.";
            return false;
        }
        out.types.emplace(it.key(), meta->outType);
    }

    if (requireMesh && out.types.at(out.output) != PortType::Mesh)
    {
        error = "MeshGraph output node '" + out.output + "' must have type 'mesh', got '" +
            PortTypeName(out.types.at(out.output)) + "'.";
        return false;
    }

    std::set<std::string> visiting;
    std::set<std::string> done;
    auto visit = [&](auto&& self, const std::string& id) -> bool {
        if (done.count(id))
            return true;
        if (!out.nodes.contains(id))
        {
            error = "Unknown node reference: " + id;
            return false;
        }
        if (!visiting.insert(id).second)
        {
            error = "Cycle detected at MeshGraph node: " + id;
            return false;
        }
        std::vector<std::string> refs;
        if (!CollectNodeRefs(id, out.nodes[id], out.types.at(id), refs, error))
            return false;
        for (const auto& r : refs)
        {
            if (!self(self, r))
                return false;
        }
        visiting.erase(id);
        done.insert(id);
        out.order.push_back(id);
        return true;
    };

    if (!visit(visit, out.output))
        return false;

    // Also validate unreachable nodes for typos / cycles without scheduling them.
    const std::size_t activeCount = out.order.size();
    for (auto it = out.nodes.begin(); it != out.nodes.end(); ++it)
    {
        if (!visit(visit, it.key()))
            return false;
    }
    out.order.resize(activeCount);
    return true;
}

bool ExecuteDag(const CompiledDag& dag, const MeshEvalBudget& budget, MeshNodeValue* result, std::string& error,
    json* outputFields = nullptr)
{
    const bool dryValidateOnly = result == nullptr;
    std::unordered_map<std::string, Sdf2DPtr> v2d;
    std::unordered_map<std::string, Height2DPtr> vH2d;
    std::unordered_map<std::string, Sdf3DPtr> v3d;
    std::unordered_map<std::string, RawTriangleMesh> vMesh;
    MaterialSlotTable slotTable;
    float finalCreaseDeg = 45.0f;

    auto reqType = [&](const std::string& nodeId, const std::string& refId, PortType expected) -> bool {
        const auto it = dag.types.find(refId);
        if (it == dag.types.end())
        {
            error = nodeId + ": missing input node '" + refId + "'.";
            return false;
        }
        if (it->second != expected)
        {
            error = nodeId + ": input '" + refId + "' has type '" + PortTypeName(it->second) +
                "', expected '" + PortTypeName(expected) + "'.";
            return false;
        }
        return true;
    };

    auto get2D = [&](const std::string& nodeId, const std::string& refId, Sdf2DPtr& out) -> bool {
        if (!reqType(nodeId, refId, PortType::Sdf2D)) return false;
        out = v2d.at(refId);
        return out != nullptr;
    };
    auto getH2D = [&](const std::string& nodeId, const std::string& refId, Height2DPtr& out) -> bool {
        if (!reqType(nodeId, refId, PortType::Height2D)) return false;
        out = vH2d.at(refId);
        return out != nullptr;
    };
    auto get3D = [&](const std::string& nodeId, const std::string& refId, Sdf3DPtr& out) -> bool {
        if (!reqType(nodeId, refId, PortType::Sdf3D)) return false;
        out = v3d.at(refId);
        return out != nullptr;
    };
    auto getMesh = [&](const std::string& nodeId, const std::string& refId, const RawTriangleMesh*& out) -> bool {
        if (!reqType(nodeId, refId, PortType::Mesh)) return false;
        out = &vMesh.at(refId);
        return true;
    };

    for (const auto& id : dag.order)
    {
        const json& obj = dag.nodes[id];
        const std::string op = obj["op"].get<std::string>();
        FieldReader fr{id, obj, outputFields && id == dag.output ? outputFields : nullptr};

        // ---- 2D SDF ----
        if (op == "circle_2d")
        {
            float r = 0.5f;
            if (!fr.RequireNum("radius", r, 1e-4f, 1e4f, error) || !fr.CheckNoUnknown(error)) return false;
            v2d[id] = MakeCircle2D(r);
        }
        else if (op == "box_2d")
        {
            Vector2f sz; float rnd = 0.0f;
            if (!fr.ReadVec2("size", true, Vector2f::UNIT_X, sz, error) ||
                !fr.OptNum("round", 0.0f, 0.0f, 1e3f, rnd, error) || !fr.CheckNoUnknown(error)) return false;
            v2d[id] = MakeBox2D(sz, rnd);
        }
        else if (op == "ellipse_2d")
        {
            Vector2f r;
            if (!fr.ReadVec2("radii", true, Vector2f(0.5f, 0.5f), r, error) || !fr.CheckNoUnknown(error)) return false;
            v2d[id] = MakeEllipse2D(r);
        }
        else if (op == "ring_2d")
        {
            float o = 0.5f, i = 0.3f;
            if (!fr.RequireNum("outer_radius", o, 1e-4f, 1e4f, error) ||
                !fr.RequireNum("inner_radius", i, 0.0f, 1e4f, error) || !fr.CheckNoUnknown(error)) return false;
            v2d[id] = MakeRing2D(o, i);
        }
        else if (op == "regular_polygon_2d")
        {
            float r = 0.5f; int sides = 6;
            if (!fr.RequireNum("radius", r, 1e-4f, 1e4f, error) ||
                !fr.OptInt("sides", 6, 3, 64, sides, error) || !fr.CheckNoUnknown(error)) return false;
            v2d[id] = MakeRegularPolygon2D(r, sides);
        }
        else if (op == "star_2d")
        {
            float o = 0.5f, i = 0.25f; int pts = 5;
            if (!fr.RequireNum("outer_radius", o, 1e-4f, 1e4f, error) ||
                !fr.RequireNum("inner_radius", i, 1e-4f, 1e4f, error) ||
                !fr.OptInt("points", 5, 3, 64, pts, error) || !fr.CheckNoUnknown(error)) return false;
            v2d[id] = MakeStar2D(o, i, pts);
        }
        else if (op == "capsule_2d")
        {
            Vector2f a, b; float r = 0.1f;
            if (!fr.ReadVec2("a", true, Vector2f::ZERO, a, error) ||
                !fr.ReadVec2("b", true, Vector2f::ZERO, b, error) ||
                !fr.RequireNum("radius", r, 1e-4f, 1e4f, error) || !fr.CheckNoUnknown(error)) return false;
            v2d[id] = MakeCapsule2D(a, b, r);
        }
        else if (op == "arc_2d")
        {
            float r = 0.5f, ap = 180.0f, th = 0.1f, off = 0.0f;
            if (!fr.RequireNum("radius", r, 1e-4f, 1e4f, error) ||
                !fr.RequireNum("aperture_deg", ap, 1.0f, 360.0f, error) ||
                !fr.RequireNum("thickness", th, 1e-4f, 1e4f, error) ||
                !fr.OptNum("angle_offset_deg", 0.0f, -360.0f, 360.0f, off, error) ||
                !fr.CheckNoUnknown(error)) return false;
            v2d[id] = MakeArc2D(r, ap, th, off);
        }
        else if (op == "polygon_2d")
        {
            fr.consumed.insert("points");
            if (!obj.contains("points") || !obj["points"].is_array() || obj["points"].size() < 3)
            {
                error = id + ": polygon_2d requires 'points' with at least 3 [x, y] items.";
                return false;
            }
            std::vector<Vector2f> pts;
            for (const auto& pv : obj["points"])
            {
                if (!pv.is_array() || pv.size() != 2 || !pv[0].is_number() || !pv[1].is_number())
                {
                    error = id + ": polygon_2d point must be [x, y].";
                    return false;
                }
                pts.push_back(Vector2f(pv[0].get<float>(), pv[1].get<float>()));
            }
            if (!fr.CheckNoUnknown(error)) return false;
            v2d[id] = MakePolygon2D(std::move(pts));
        }
        else if (IsBoolOp(op) && dag.types.at(id) == PortType::Sdf2D)
        {
            const SdfBoolOp bop = ParseBoolOpName(op);
            float k = 0.0f;
            const bool isSmooth = (bop == SdfBoolOp::SmoothUnion || bop == SdfBoolOp::SmoothSubtract || bop == SdfBoolOp::SmoothIntersect);
            if (isSmooth && !fr.OptNum("k", 0.05f, 0.0f, 1e3f, k, error)) return false;

            std::vector<Sdf2DPtr> args;
            if (obj.contains("inputs"))
            {
                fr.consumed.insert("inputs");
                if (obj["inputs"].size() < 2)
                {
                    error = id + ": boolean 'inputs' needs at least 2 nodes.";
                    return false;
                }
                for (const auto& r : obj["inputs"])
                {
                    Sdf2DPtr p;
                    if (!get2D(id, r.get<std::string>(), p)) return false;
                    args.push_back(std::move(p));
                }
            }
            else
            {
                std::string ra, rb;
                if (!fr.ReqStr("a", ra, error) || !fr.ReqStr("b", rb, error)) return false;
                Sdf2DPtr pa, pb;
                if (!get2D(id, ra, pa) || !get2D(id, rb, pb)) return false;
                args = {std::move(pa), std::move(pb)};
            }
            if (!fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr acc = args[0];
            for (std::size_t i = 1; i < args.size(); ++i)
                acc = MakeBool2D(bop, acc, args[i], k);
            v2d[id] = std::move(acc);
        }
        else if (op == "transform_2d")
        {
            std::string src; Vector2f t, s; float rot = 0.0f;
            if (!fr.ReqStr("source", src, error) ||
                !fr.ReadVec2("translate", false, Vector2f::ZERO, t, error) ||
                !fr.OptNum("rotate_deg", 0.0f, -3600.0f, 3600.0f, rot, error) ||
                !fr.ReadScaleVec2("scale", s, error) || !fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, src, p)) return false;
            v2d[id] = MakeTransform2D(std::move(p), t, rot, s);
        }
        else if (op == "mirror_2d")
        {
            std::string src; int axis = 0; float off = 0.0f;
            if (!fr.ReqStr("source", src, error) || !fr.ReadAxis("axis", 0, axis, error) ||
                !fr.OptNum("offset", 0.0f, -1e4f, 1e4f, off, error) || !fr.CheckNoUnknown(error)) return false;
            if (axis == 2) { error = id + ": mirror_2d axis must be 'x' or 'y'."; return false; }
            Sdf2DPtr p;
            if (!get2D(id, src, p)) return false;
            v2d[id] = MakeMirror2D(std::move(p), axis, off);
        }
        else if (op == "repeat_2d")
        {
            std::string src; Vector2f sp, cmin, cmax;
            if (!fr.ReqStr("source", src, error) ||
                !fr.ReadVec2("spacing", true, Vector2f(1.0f, 1.0f), sp, error) ||
                !fr.ReadVec2("count_min", false, Vector2f(-1.0f, -1.0f), cmin, error) ||
                !fr.ReadVec2("count_max", false, Vector2f(1.0f, 1.0f), cmax, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, src, p)) return false;
            v2d[id] = MakeRepeat2D(std::move(p), sp, cmin, cmax);
        }
        else if (op == "polar_repeat_2d")
        {
            std::string src; int count = 6; float off = 0.0f;
            if (!fr.ReqStr("source", src, error) || !fr.OptInt("count", 6, 2, 128, count, error) ||
                !fr.OptNum("offset_deg", 0.0f, -360.0f, 360.0f, off, error) || !fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, src, p)) return false;
            v2d[id] = MakePolarRepeat2D(std::move(p), count, off);
        }
        else if (op == "round_2d")
        {
            std::string src; float r = 0.05f;
            if (!fr.ReqStr("source", src, error) || !fr.RequireNum("radius", r, 0.0f, 1e3f, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, src, p)) return false;
            v2d[id] = MakeRound2D(std::move(p), r);
        }
        else if (op == "onion_2d")
        {
            std::string src; float t = 0.1f;
            if (!fr.ReqStr("source", src, error) || !fr.RequireNum("thickness", t, 1e-4f, 1e3f, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, src, p)) return false;
            v2d[id] = MakeOnion2D(std::move(p), t);
        }
        // ---- Height2D ----
        else if (op == "noise_height")
        {
            float freq = 1.0f; std::uint64_t seed = 0;
            if (!fr.OptNum("frequency", 1.0f, 1e-4f, 1e4f, freq, error) || !fr.OptU64("seed", 0, seed, error) ||
                !fr.CheckNoUnknown(error)) return false;
            vH2d[id] = MakeNoiseHeight(freq, seed);
        }
        else if (op == "fbm_height" || op == "ridged_height")
        {
            float freq = 0.5f, lac = 2.0f, gain = 0.5f; int oct = 5; std::uint64_t seed = 0;
            if (!fr.OptNum("frequency", 0.5f, 1e-4f, 1e4f, freq, error) ||
                !fr.OptInt("octaves", 5, 1, 10, oct, error) ||
                !fr.OptNum("lacunarity", 2.0f, 1.01f, 8.0f, lac, error) ||
                !fr.OptNum("gain", 0.5f, 0.05f, 0.99f, gain, error) ||
                !fr.OptU64("seed", 0, seed, error) || !fr.CheckNoUnknown(error)) return false;
            vH2d[id] = (op == "fbm_height") ? MakeFbmHeight(freq, oct, lac, gain, seed)
                                            : MakeRidgedHeight(freq, oct, lac, gain, seed);
        }
        else if (op == "voronoi_height")
        {
            float freq = 1.0f, jit = 1.0f; bool edges = false; std::uint64_t seed = 0;
            if (!fr.OptNum("frequency", 1.0f, 1e-4f, 1e4f, freq, error) ||
                !fr.OptNum("jitter", 1.0f, 0.0f, 1.0f, jit, error) ||
                !fr.OptBool("edges", false, edges, error) ||
                !fr.OptU64("seed", 0, seed, error) || !fr.CheckNoUnknown(error)) return false;
            vH2d[id] = MakeVoronoiHeight(freq, jit, edges, seed);
        }
        else if (op == "ramp_height")
        {
            Vector2f dir; float s = -1.0f, e = 1.0f, lo = 0.0f, hi = 1.0f;
            if (!fr.ReadVec2("direction", false, Vector2f(1.0f, 0.0f), dir, error) ||
                !fr.OptNum("start", -1.0f, -1e5f, 1e5f, s, error) ||
                !fr.OptNum("end", 1.0f, -1e5f, 1e5f, e, error) ||
                !fr.OptNum("low", 0.0f, -1e5f, 1e5f, lo, error) ||
                !fr.OptNum("high", 1.0f, -1e5f, 1e5f, hi, error) || !fr.CheckNoUnknown(error)) return false;
            vH2d[id] = MakeRampHeight(dir, s, e, lo, hi);
        }
        else if (op == "radial_height")
        {
            Vector2f c; float r = 2.0f, pk = 1.0f, fo = 2.0f;
            if (!fr.ReadVec2("center", false, Vector2f::ZERO, c, error) ||
                !fr.OptNum("radius", 2.0f, 1e-4f, 1e5f, r, error) ||
                !fr.OptNum("peak", 1.0f, -1e4f, 1e4f, pk, error) ||
                !fr.OptNum("falloff", 2.0f, 0.1f, 16.0f, fo, error) || !fr.CheckNoUnknown(error)) return false;
            vH2d[id] = MakeRadialHeight(c, r, pk, fo);
        }
        else if (op == "sdf2d_height")
        {
            std::string prof; float h = 1.0f, bev = 0.1f; bool inv = false;
            if (!fr.ReqStr("profile", prof, error) ||
                !fr.OptNum("height", 1.0f, -1e4f, 1e4f, h, error) ||
                !fr.OptNum("bevel", 0.1f, 1e-4f, 1e4f, bev, error) ||
                !fr.OptBool("invert", false, inv, error) || !fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, prof, p)) return false;
            vH2d[id] = MakeSdf2DHeight(std::move(p), h, bev, inv);
        }
        else if (op == "warp_height")
        {
            std::string src, fx, fy; float st = 0.25f;
            if (!fr.ReqStr("source", src, error) || !fr.ReqStr("field_x", fx, error) ||
                !fr.OptStr("field_y", {}, fy, error) ||
                !fr.OptNum("strength", 0.25f, -1e3f, 1e3f, st, error) || !fr.CheckNoUnknown(error)) return false;
            Height2DPtr ps, px, py;
            if (!getH2D(id, src, ps) || !getH2D(id, fx, px)) return false;
            if (!fy.empty() && !getH2D(id, fy, py)) return false;
            vH2d[id] = MakeWarpHeight(std::move(ps), std::move(px), std::move(py), st);
        }
        else if (op == "terrace_height")
        {
            std::string src; int steps = 6; float sm = 0.15f;
            if (!fr.ReqStr("source", src, error) || !fr.OptInt("steps", 6, 2, 64, steps, error) ||
                !fr.OptNum("smoothness", 0.15f, 0.0f, 0.49f, sm, error) || !fr.CheckNoUnknown(error)) return false;
            Height2DPtr ps;
            if (!getH2D(id, src, ps)) return false;
            vH2d[id] = MakeTerraceHeight(std::move(ps), steps, sm);
        }
        else if (op == "clamp_height")
        {
            std::string src; float lo = 0.0f, hi = 1.0f;
            if (!fr.ReqStr("source", src, error) || !fr.RequireNum("min", lo, -1e5f, 1e5f, error) ||
                !fr.RequireNum("max", hi, -1e5f, 1e5f, error) || !fr.CheckNoUnknown(error)) return false;
            Height2DPtr ps;
            if (!getH2D(id, src, ps)) return false;
            vH2d[id] = MakeClampHeight(std::move(ps), lo, hi);
        }
        else if (op == "remap_height")
        {
            std::string src; float im = 0.0f, iM = 1.0f, om = 0.0f, oM = 1.0f, ex = 1.0f;
            if (!fr.ReqStr("source", src, error) ||
                !fr.OptNum("in_min", 0.0f, -1e5f, 1e5f, im, error) ||
                !fr.OptNum("in_max", 1.0f, -1e5f, 1e5f, iM, error) ||
                !fr.OptNum("out_min", 0.0f, -1e5f, 1e5f, om, error) ||
                !fr.OptNum("out_max", 1.0f, -1e5f, 1e5f, oM, error) ||
                !fr.OptNum("exponent", 1.0f, 0.05f, 16.0f, ex, error) || !fr.CheckNoUnknown(error)) return false;
            Height2DPtr ps;
            if (!getH2D(id, src, ps)) return false;
            vH2d[id] = MakeRemapHeight(std::move(ps), im, iM, om, oM, ex);
        }
        else if (op == "blend_height")
        {
            std::string ra, rb, modeStr; float w = 0.5f;
            if (!fr.ReqStr("a", ra, error) || !fr.ReqStr("b", rb, error) ||
                !fr.OptStr("mode", "add", modeStr, error) ||
                !fr.OptNum("weight", 0.5f, -1e4f, 1e4f, w, error) || !fr.CheckNoUnknown(error)) return false;
            HeightBlendOp bm = HeightBlendOp::Add;
            if (modeStr == "add") bm = HeightBlendOp::Add;
            else if (modeStr == "multiply") bm = HeightBlendOp::Multiply;
            else if (modeStr == "max") bm = HeightBlendOp::Max;
            else if (modeStr == "min") bm = HeightBlendOp::Min;
            else if (modeStr == "mix") bm = HeightBlendOp::Mix;
            else { error = id + ": unknown blend_height mode '" + modeStr + "'."; return false; }
            Height2DPtr pa, pb;
            if (!getH2D(id, ra, pa) || !getH2D(id, rb, pb)) return false;
            vH2d[id] = MakeBlendHeight(std::move(pa), std::move(pb), bm, w);
        }
        // ---- 3D SDF ----
        else if (op == "sphere")
        {
            float r = 0.5f;
            if (!fr.RequireNum("radius", r, 1e-4f, 1e4f, error) || !fr.CheckNoUnknown(error)) return false;
            v3d[id] = MakeSphere3D(r);
        }
        else if (op == "box")
        {
            Vector3f sz; float rnd = 0.0f;
            if (!fr.ReadVec3("size", true, Vector3f::ONE, sz, error) ||
                !fr.OptNum("round", 0.0f, 0.0f, 1e3f, rnd, error) || !fr.CheckNoUnknown(error)) return false;
            v3d[id] = MakeBox3D(sz, rnd);
        }
        else if (op == "cylinder")
        {
            float r = 0.5f, h = 1.0f, rnd = 0.0f;
            if (!fr.RequireNum("radius", r, 1e-4f, 1e4f, error) ||
                !fr.RequireNum("height", h, 1e-4f, 1e4f, error) ||
                !fr.OptNum("round", 0.0f, 0.0f, 1e3f, rnd, error) || !fr.CheckNoUnknown(error)) return false;
            v3d[id] = MakeCylinder3D(r, h, rnd);
        }
        else if (op == "cone")
        {
            float r = 0.5f, h = 1.0f;
            if (!fr.RequireNum("radius", r, 1e-4f, 1e4f, error) ||
                !fr.RequireNum("height", h, 1e-4f, 1e4f, error) || !fr.CheckNoUnknown(error)) return false;
            v3d[id] = MakeCone3D(r, h);
        }
        else if (op == "capped_cone")
        {
            float rb = 0.5f, rt = 0.25f, h = 1.0f;
            if (!fr.RequireNum("radius_bottom", rb, 0.0f, 1e4f, error) ||
                !fr.RequireNum("radius_top", rt, 0.0f, 1e4f, error) ||
                !fr.RequireNum("height", h, 1e-4f, 1e4f, error) || !fr.CheckNoUnknown(error)) return false;
            v3d[id] = MakeCappedCone3D(rb, rt, h);
        }
        else if (op == "torus")
        {
            float mj = 1.0f, mn = 0.25f;
            if (!fr.RequireNum("major_radius", mj, 1e-4f, 1e4f, error) ||
                !fr.RequireNum("minor_radius", mn, 1e-4f, 1e4f, error) || !fr.CheckNoUnknown(error)) return false;
            v3d[id] = MakeTorus3D(mj, mn);
        }
        else if (op == "capsule")
        {
            Vector3f a, b; float r = 0.2f;
            if (!fr.ReadVec3("a", true, Vector3f::ZERO, a, error) ||
                !fr.ReadVec3("b", true, Vector3f::ZERO, b, error) ||
                !fr.RequireNum("radius", r, 1e-4f, 1e4f, error) || !fr.CheckNoUnknown(error)) return false;
            v3d[id] = MakeCapsule3D(a, b, r);
        }
        else if (op == "ellipsoid")
        {
            Vector3f r;
            if (!fr.ReadVec3("radii", true, Vector3f::ONE, r, error) || !fr.CheckNoUnknown(error)) return false;
            v3d[id] = MakeEllipsoid3D(r);
        }
        else if (op == "plane")
        {
            Vector3f n; float off = 0.0f;
            if (!fr.ReadVec3("normal", false, Vector3f::UNIT_Z, n, error) ||
                !fr.OptNum("offset", 0.0f, -1e5f, 1e5f, off, error) || !fr.CheckNoUnknown(error)) return false;
            v3d[id] = MakePlane3D(n, off);
        }
        else if (op == "extrude_2d")
        {
            std::string prof; float h = 1.0f, bev = 0.0f;
            if (!fr.ReqStr("profile", prof, error) ||
                !fr.RequireNum("height", h, 1e-4f, 1e4f, error) ||
                !fr.OptNum("bevel", 0.0f, 0.0f, 1e3f, bev, error) || !fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, prof, p)) return false;
            v3d[id] = MakeExtrude2D(std::move(p), h, bev);
        }
        else if (op == "lathe_2d")
        {
            std::string prof; float off = 0.0f, sweep = 360.0f;
            if (!fr.ReqStr("profile", prof, error) ||
                !fr.OptNum("offset", 0.0f, -1e4f, 1e4f, off, error) ||
                !fr.OptNum("sweep_deg", 360.0f, 1.0f, 360.0f, sweep, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, prof, p)) return false;
            v3d[id] = MakeLathe2D(std::move(p), off, sweep);
        }
        else if (op == "sweep_2d")
        {
            std::string prof; bool closed = false, cap = true; int subdiv = 8;
            float s0 = 1.0f, s1 = 1.0f, twist = 0.0f;
            if (!fr.ReqStr("profile", prof, error) ||
                !fr.OptBool("closed", false, closed, error) ||
                !fr.OptInt("subdivisions", 8, 1, 32, subdiv, error) ||
                !fr.OptNum("scale_start", 1.0f, 0.01f, 100.0f, s0, error) ||
                !fr.OptNum("scale_end", 1.0f, 0.01f, 100.0f, s1, error) ||
                !fr.OptNum("twist_deg", 0.0f, -3600.0f, 3600.0f, twist, error) ||
                !fr.OptBool("cap_ends", true, cap, error)) return false;
            fr.consumed.insert("points");
            if (!obj.contains("points") || !obj["points"].is_array() || obj["points"].size() < 2)
            {
                error = id + ": sweep_2d requires 'points' with at least 2 [x, y, z] items.";
                return false;
            }
            std::vector<Vector3f> pts;
            for (const auto& pv : obj["points"])
            {
                if (!pv.is_array() || pv.size() != 3 || !pv[0].is_number() || !pv[1].is_number() || !pv[2].is_number())
                {
                    error = id + ": sweep_2d point must be [x, y, z].";
                    return false;
                }
                pts.push_back(Vector3f(pv[0].get<float>(), pv[1].get<float>(), pv[2].get<float>()));
            }
            if (!fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, prof, p)) return false;
            v3d[id] = MakeSweep2D(std::move(p), std::move(pts), closed, subdiv, s0, s1, twist, cap);
        }
        else if (op == "loft_2d")
        {
            fr.consumed.insert("profiles");
            fr.consumed.insert("heights");
            if (!obj.contains("profiles") || !obj["profiles"].is_array() || obj["profiles"].size() < 2 ||
                !obj.contains("heights") || !obj["heights"].is_array() ||
                obj["heights"].size() != obj["profiles"].size())
            {
                error = id + ": loft_2d requires matching 'profiles' and 'heights' arrays (len >= 2).";
                return false;
            }
            if (!fr.CheckNoUnknown(error)) return false;
            std::vector<Sdf2DPtr> profs;
            std::vector<float> hs;
            for (std::size_t i = 0; i < obj["profiles"].size(); ++i)
            {
                Sdf2DPtr p;
                if (!get2D(id, obj["profiles"][i].get<std::string>(), p)) return false;
                if (!obj["heights"][i].is_number()) { error = id + ": heights must be numbers."; return false; }
                profs.push_back(std::move(p));
                hs.push_back(obj["heights"][i].get<float>());
            }
            v3d[id] = MakeLoft2D(std::move(profs), std::move(hs));
        }
        else if (op == "heightfield_3d")
        {
            std::string hRef; Vector2f sz; float bz = 0.0f, scZ = 1.0f, th = 0.0f, stepSc = 0.6f;
            if (!fr.ReqStr("height", hRef, error) ||
                !fr.ReadVec2("size_xy", true, Vector2f(4.0f, 4.0f), sz, error) ||
                !fr.OptNum("base_z", 0.0f, -1e4f, 1e4f, bz, error) ||
                !fr.OptNum("scale_z", 1.0f, -1e4f, 1e4f, scZ, error) ||
                !fr.OptNum("thickness", 0.0f, 0.0f, 1e4f, th, error) ||
                !fr.OptNum("step_scale", 0.6f, 0.1f, 1.0f, stepSc, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Height2DPtr ph;
            if (!getH2D(id, hRef, ph)) return false;
            v3d[id] = MakeHeightfield3D(std::move(ph), sz, bz, scZ, th, stepSc);
        }
        else if (IsBoolOp(op) && dag.types.at(id) == PortType::Sdf3D)
        {
            const SdfBoolOp bop = ParseBoolOpName(op);
            float k = 0.0f;
            const bool isSmooth = (bop == SdfBoolOp::SmoothUnion || bop == SdfBoolOp::SmoothSubtract || bop == SdfBoolOp::SmoothIntersect);
            if (isSmooth && !fr.OptNum("k", 0.08f, 0.0f, 1e3f, k, error)) return false;

            std::vector<Sdf3DPtr> args;
            if (obj.contains("inputs"))
            {
                fr.consumed.insert("inputs");
                if (obj["inputs"].size() < 2) { error = id + ": boolean 'inputs' needs >= 2 nodes."; return false; }
                for (const auto& r : obj["inputs"])
                {
                    Sdf3DPtr p;
                    if (!get3D(id, r.get<std::string>(), p)) return false;
                    args.push_back(std::move(p));
                }
            }
            else
            {
                std::string ra, rb;
                if (!fr.ReqStr("a", ra, error) || !fr.ReqStr("b", rb, error)) return false;
                Sdf3DPtr pa, pb;
                if (!get3D(id, ra, pa) || !get3D(id, rb, pb)) return false;
                args = {std::move(pa), std::move(pb)};
            }
            if (!fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr acc = args[0];
            for (std::size_t i = 1; i < args.size(); ++i)
                acc = MakeBool3D(bop, acc, args[i], k);
            v3d[id] = std::move(acc);
        }
        else if (op == "transform")
        {
            std::string src; Vector3f t, rot, s;
            if (!fr.ReqStr("source", src, error) ||
                !fr.ReadVec3("translate", false, Vector3f::ZERO, t, error) ||
                !fr.ReadVec3("rotate_euler_deg", false, Vector3f::ZERO, rot, error) ||
                !fr.ReadScaleVec3("scale", s, false, error) || !fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakeTransform3D(std::move(p), t, rot, s);
        }
        else if (op == "round")
        {
            std::string src; float r = 0.05f;
            if (!fr.ReqStr("source", src, error) || !fr.RequireNum("radius", r, 0.0f, 1e3f, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakeRound3D(std::move(p), r);
        }
        else if (op == "shell")
        {
            std::string src; float th = 0.1f;
            if (!fr.ReqStr("source", src, error) || !fr.RequireNum("thickness", th, 1e-4f, 1e3f, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakeShell3D(std::move(p), th);
        }
        else if (op == "mirror")
        {
            std::string src; int axis = 0; float off = 0.0f;
            if (!fr.ReqStr("source", src, error) || !fr.ReadAxis("axis", 0, axis, error) ||
                !fr.OptNum("offset", 0.0f, -1e4f, 1e4f, off, error) || !fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakeMirror3D(std::move(p), axis, off);
        }
        else if (op == "repeat")
        {
            std::string src; Vector3f sp, cmin, cmax;
            if (!fr.ReqStr("source", src, error) ||
                !fr.ReadVec3("spacing", true, Vector3f::ONE, sp, error) ||
                !fr.ReadVec3("count_min", false, Vector3f(-1.0f, -1.0f, -1.0f), cmin, error) ||
                !fr.ReadVec3("count_max", false, Vector3f(1.0f, 1.0f, 1.0f), cmax, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakeRepeat3D(std::move(p), sp, cmin, cmax);
        }
        else if (op == "polar_repeat")
        {
            std::string src; int count = 6, axis = 2; float off = 0.0f;
            if (!fr.ReqStr("source", src, error) || !fr.OptInt("count", 6, 2, 128, count, error) ||
                !fr.ReadAxis("axis", 2, axis, error) ||
                !fr.OptNum("offset_deg", 0.0f, -360.0f, 360.0f, off, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakePolarRepeat3D(std::move(p), count, axis, off);
        }
        else if (op == "bend")
        {
            std::string src; float ang = 20.0f; int a = 0, ba = 2;
            if (!fr.ReqStr("source", src, error) ||
                !fr.RequireNum("angle_deg", ang, -360.0f, 360.0f, error) ||
                !fr.ReadAxis("axis", 0, a, error) ||
                !fr.ReadAxis("bend_axis", 2, ba, error) || !fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakeBend3D(std::move(p), ang, a, ba);
        }
        else if (op == "twist")
        {
            std::string src; float rate = 45.0f; int a = 2;
            if (!fr.ReqStr("source", src, error) ||
                !fr.RequireNum("rate_deg", rate, -3600.0f, 3600.0f, error) ||
                !fr.ReadAxis("axis", 2, a, error) || !fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakeTwist3D(std::move(p), rate, a);
        }
        else if (op == "taper")
        {
            std::string src; float sb = 1.0f, st = 0.5f, z0 = -1.0f, z1 = 1.0f;
            if (!fr.ReqStr("source", src, error) ||
                !fr.RequireNum("scale_bottom", sb, 0.05f, 20.0f, error) ||
                !fr.RequireNum("scale_top", st, 0.05f, 20.0f, error) ||
                !fr.RequireNum("z_min", z0, -1e4f, 1e4f, error) ||
                !fr.RequireNum("z_max", z1, -1e4f, 1e4f, error) || !fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakeTaper3D(std::move(p), sb, st, z0, z1);
        }
        else if (op == "displace")
        {
            std::string src, ntype; float freq = 2.0f, amp = 0.1f, stepSc = 0.7f; int oct = 4; std::uint64_t seed = 0;
            if (!fr.ReqStr("source", src, error) ||
                !fr.OptStr("noise_type", "fbm", ntype, error) ||
                !fr.OptNum("frequency", 2.0f, 1e-4f, 1e3f, freq, error) ||
                !fr.OptNum("amplitude", 0.1f, -1e2f, 1e2f, amp, error) ||
                !fr.OptInt("octaves", 4, 1, 8, oct, error) ||
                !fr.OptU64("seed", 0, seed, error) ||
                !fr.OptNum("step_scale", 0.7f, 0.1f, 1.0f, stepSc, error) ||
                !fr.CheckNoUnknown(error)) return false;
            DisplaceNoiseType nt = DisplaceNoiseType::Fbm;
            if (ntype == "fbm") nt = DisplaceNoiseType::Fbm;
            else if (ntype == "ridged") nt = DisplaceNoiseType::Ridged;
            else if (ntype == "voronoi") nt = DisplaceNoiseType::Voronoi;
            else if (ntype == "gyroid") nt = DisplaceNoiseType::Gyroid;
            else { error = id + ": unknown displace noise_type '" + ntype + "'."; return false; }
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakeDisplace3D(std::move(p), nt, freq, amp, oct, seed, stepSc);
        }
        else if (op == "material")
        {
            std::string src, slot;
            if (!fr.ReqStr("source", src, error) || !fr.ReqStr("slot", slot, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            v3d[id] = MakeMaterial3D(std::move(p), slotTable.Intern(slot));
        }
        // ---- Mesh Ops ----
        else if (op == "sdf_to_mesh")
        {
            std::string src;
            DualContouringParams dp;
            if (!fr.ReqStr("source", src, error) ||
                !fr.OptNum("sharpness", 0.9f, 0.0f, 1.0f, dp.sharpness, error) ||
                !fr.OptNum("uv_world_scale", 1.0f, 1e-3f, 1e4f, dp.uvWorldScale, error) ||
                !fr.OptBool("use_block_culling", true, dp.useBlockCulling, error)) return false;
            fr.consumed.insert("resolution");
            if (obj.contains("resolution"))
            {
                const json& rv = obj["resolution"];
                if (rv.is_number_integer())
                {
                    const auto r = rv.get<std::int64_t>();
                    if (r < 8 || r > static_cast<std::int64_t>(budget.maxVoxelAxis))
                    {
                        error = id + ": resolution out of budget [8, " + std::to_string(budget.maxVoxelAxis) + "].";
                        return false;
                    }
                    dp.resX = dp.resY = dp.resZ = static_cast<std::uint32_t>(r);
                }
                else if (rv.is_array() && rv.size() == 3 && rv[0].is_number_integer() &&
                         rv[1].is_number_integer() && rv[2].is_number_integer())
                {
                    for (int k = 0; k < 3; ++k)
                    {
                        const auto r = rv[k].get<std::int64_t>();
                        if (r < 8 || r > static_cast<std::int64_t>(budget.maxVoxelAxis))
                        {
                            error = id + ": resolution axis out of budget [8, " + std::to_string(budget.maxVoxelAxis) + "].";
                            return false;
                        }
                    }
                    dp.resX = static_cast<std::uint32_t>(rv[0].get<int>());
                    dp.resY = static_cast<std::uint32_t>(rv[1].get<int>());
                    dp.resZ = static_cast<std::uint32_t>(rv[2].get<int>());
                }
                else
                {
                    error = id + ": resolution must be integer or [nx, ny, nz].";
                    return false;
                }
            }
            fr.consumed.insert("bounds");
            if (obj.contains("bounds"))
            {
                const json& bv = obj["bounds"];
                if (!bv.is_object() || !bv.contains("min") || !bv.contains("max") ||
                    !bv["min"].is_array() || bv["min"].size() != 3 ||
                    !bv["max"].is_array() || bv["max"].size() != 3 ||
                    !std::all_of(bv["min"].begin(), bv["min"].end(), [](const json& v) { return v.is_number(); }) ||
                    !std::all_of(bv["max"].begin(), bv["max"].end(), [](const json& v) { return v.is_number(); }))
                {
                    error = id + ": bounds must be {\"min\":[x,y,z], \"max\":[x,y,z]}.";
                    return false;
                }
                AABB b(Vector3f(bv["min"][0].get<float>(), bv["min"][1].get<float>(), bv["min"][2].get<float>()),
                    Vector3f(bv["max"][0].get<float>(), bv["max"][1].get<float>(), bv["max"][2].get<float>()));
                if (!IsValidAabb3(b)) { error = id + ": invalid bounds."; return false; }
                dp.bounds = b;
            }
            float creaseDummy = 45.0f;
            if (!fr.OptNum("crease_angle_deg", 45.0f, 0.0f, 180.0f, creaseDummy, error)) return false;
            finalCreaseDeg = creaseDummy;
            if (!fr.CheckNoUnknown(error)) return false;
            Sdf3DPtr p;
            if (!get3D(id, src, p)) return false;
            if (!dryValidateOnly)
            {
                if (!ExtractSdfDualContouring(*p, slotTable, dp, budget, vMesh[id], error))
                {
                    error = id + ": " + error;
                    return false;
                }
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "mesh_beveled_box" || op == "mesh_beveled_cylinder" || op == "mesh_corrugate" ||
                 op == "mesh_profile_extrude" || op == "mesh_loft" || op == "mesh_sweep")
        {
            ProfileMeshParams p;
            if (!DecodeProfile(fr, op, p, error) || !fr.CheckNoUnknown(error))
                return false;
            auto& out = vMesh[id];
            if (!BuildProfileMesh(p, budget, dryValidateOnly ? nullptr : &out, error))
            {
                error = id + ": " + error;
                return false;
            }
        }
        else if (op == "contour_extrude")
        {
            std::string prof, slot; float h = 1.0f, bev = 0.0f, simp = 8.0f, uvSc = 1.0f;
            int bSeg = 2, res = 64;
            if (!fr.ReqStr("profile", prof, error) ||
                !fr.RequireNum("height", h, 1e-4f, 1e4f, error) ||
                !fr.OptNum("bevel", 0.0f, 0.0f, 1e3f, bev, error) ||
                !fr.OptInt("bevel_segments", 2, 1, 12, bSeg, error) ||
                !fr.OptInt("resolution", 64, 12, 256, res, error) ||
                !fr.OptNum("simplify_angle_deg", 8.0f, 0.0f, 45.0f, simp, error) ||
                !fr.OptStr("slot", "default", slot, error) ||
                !fr.OptNum("uv_world_scale", 1.0f, 1e-3f, 1e4f, uvSc, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, prof, p)) return false;
            if (!dryValidateOnly)
            {
                AABB2D b2 = p->EstimateBounds();
                if (!b2.IsValid()) { error = id + ": unbounded 2D SDF."; return false; }
                b2.Expand((std::max)(0.05f, (std::max)(b2.Size().x, b2.Size().y) * 0.08f));
                std::vector<ContourLoop> loops;
                if (!ExtractSdf2DContours(*p, b2, static_cast<std::uint32_t>(res), simp, loops, error) ||
                    !BuildContourExtrudeMesh(loops, h, bev, static_cast<std::uint32_t>(bSeg), slot, uvSc, budget, vMesh[id], error))
                {
                    error = id + ": " + error;
                    return false;
                }
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "contour_lathe")
        {
            std::string prof, slot; float off = 0.0f, sweep = 360.0f, simp = 6.0f, uvSc = 1.0f;
            int segs = 32, res = 64;
            if (!fr.ReqStr("profile", prof, error) ||
                !fr.OptNum("offset", 0.0f, -1e4f, 1e4f, off, error) ||
                !fr.OptNum("sweep_deg", 360.0f, 1.0f, 360.0f, sweep, error) ||
                !fr.OptInt("segments", 32, 6, 192, segs, error) ||
                !fr.OptInt("resolution", 64, 12, 256, res, error) ||
                !fr.OptNum("simplify_angle_deg", 6.0f, 0.0f, 45.0f, simp, error) ||
                !fr.OptStr("slot", "default", slot, error) ||
                !fr.OptNum("uv_world_scale", 1.0f, 1e-3f, 1e4f, uvSc, error) ||
                !fr.CheckNoUnknown(error)) return false;
            Sdf2DPtr p;
            if (!get2D(id, prof, p)) return false;
            if (!dryValidateOnly)
            {
                AABB2D b2 = p->EstimateBounds();
                if (!b2.IsValid()) { error = id + ": unbounded 2D SDF."; return false; }
                b2.Expand((std::max)(0.05f, (std::max)(b2.Size().x, b2.Size().y) * 0.08f));
                std::vector<ContourLoop> loops;
                if (!ExtractSdf2DContours(*p, b2, static_cast<std::uint32_t>(res), simp, loops, error) ||
                    !BuildContourLatheMesh(loops, off, sweep, static_cast<std::uint32_t>(segs), slot, uvSc, budget, vMesh[id], error))
                {
                    error = id + ": " + error;
                    return false;
                }
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "heightfield_to_mesh")
        {
            std::string hRef, slot; Vector2f sz; float bz = 0.0f, scZ = 1.0f, botZ = -0.5f, uvSc = 1.0f;
            bool solid = false;
            std::uint32_t rx = 64, ry = 64;
            if (!fr.ReqStr("height", hRef, error) ||
                !fr.ReadVec2("size_xy", true, Vector2f(6.0f, 6.0f), sz, error) ||
                !fr.OptNum("base_z", 0.0f, -1e4f, 1e4f, bz, error) ||
                !fr.OptNum("scale_z", 1.0f, -1e4f, 1e4f, scZ, error) ||
                !fr.OptBool("solid_bottom", false, solid, error) ||
                !fr.OptNum("bottom_z", -0.5f, -1e4f, 1e4f, botZ, error) ||
                !fr.OptStr("slot", "default", slot, error) ||
                !fr.OptNum("uv_world_scale", 1.0f, 1e-3f, 1e4f, uvSc, error)) return false;
            fr.consumed.insert("resolution_xy");
            if (obj.contains("resolution_xy"))
            {
                const json& rv = obj["resolution_xy"];
                if (rv.is_number_integer())
                {
                    const auto v = rv.get<std::int64_t>();
                    if (v < 2 || v > static_cast<std::int64_t>(budget.maxHeightfieldAxis))
                    {
                        error = id + ": resolution_xy out of budget.";
                        return false;
                    }
                    rx = ry = static_cast<std::uint32_t>(v);
                }
                else if (rv.is_array() && rv.size() == 2 && rv[0].is_number_integer() && rv[1].is_number_integer())
                {
                    const auto vx = rv[0].get<std::int64_t>();
                    const auto vy = rv[1].get<std::int64_t>();
                    if (vx < 2 || vy < 2 || vx > static_cast<std::int64_t>(budget.maxHeightfieldAxis) ||
                        vy > static_cast<std::int64_t>(budget.maxHeightfieldAxis))
                    {
                        error = id + ": resolution_xy out of budget.";
                        return false;
                    }
                    rx = static_cast<std::uint32_t>(vx);
                    ry = static_cast<std::uint32_t>(vy);
                }
                else
                {
                    error = id + ": resolution_xy must be int or [rx, ry].";
                    return false;
                }
            }
            if (!fr.CheckNoUnknown(error)) return false;
            Height2DPtr ph;
            if (!getH2D(id, hRef, ph)) return false;
            if (!dryValidateOnly)
            {
                if (!BuildHeightfieldMesh(*ph, sz, rx, ry, bz, scZ, solid, botZ, slot, uvSc, budget, vMesh[id], error))
                {
                    error = id + ": " + error;
                    return false;
                }
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "mesh_merge")
        {
            fr.consumed.insert("inputs");
            if (!obj.contains("inputs") || !obj["inputs"].is_array() || obj["inputs"].empty())
            {
                error = id + ": mesh_merge requires non-empty 'inputs' array.";
                return false;
            }
            if (!fr.CheckNoUnknown(error)) return false;
            std::vector<RawTriangleMesh> list;
            for (const auto& r : obj["inputs"])
            {
                const RawTriangleMesh* m = nullptr;
                if (!getMesh(id, r.get<std::string>(), m)) return false;
                if (!dryValidateOnly) list.push_back(*m);
            }
            if (!dryValidateOnly)
            {
                if (!MergeRawMeshes(list, budget, vMesh[id], error))
                {
                    error = id + ": " + error;
                    return false;
                }
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "mesh_transform")
        {
            std::string src, pivStr; Vector3f t, rot, s;
            if (!fr.ReqStr("source", src, error) ||
                !fr.ReadVec3("translate", false, Vector3f::ZERO, t, error) ||
                !fr.ReadVec3("rotate_euler_deg", false, Vector3f::ZERO, rot, error) ||
                !fr.ReadScaleVec3("scale", s, true, error) ||
                !fr.OptStr("pivot", "none", pivStr, error) || !fr.CheckNoUnknown(error)) return false;
            PivotAlign piv = PivotAlign::None;
            if (pivStr == "none") piv = PivotAlign::None;
            else if (pivStr == "center") piv = PivotAlign::Center;
            else if (pivStr == "bottom") piv = PivotAlign::Bottom;
            else if (pivStr == "top") piv = PivotAlign::Top;
            else { error = id + ": unknown pivot '" + pivStr + "'."; return false; }
            const RawTriangleMesh* m = nullptr;
            if (!getMesh(id, src, m)) return false;
            if (!dryValidateOnly)
            {
                vMesh[id] = *m;
                TransformRawMesh(vMesh[id], t, rot, s, piv);
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "mesh_array")
        {
            std::string src, modeStr;
            MeshArrayParams ap;
            int cnt = 3, cols = 3, rows = 3;
            if (!fr.ReqStr("source", src, error) || !fr.ReqStr("mode", modeStr, error) ||
                !fr.OptInt("count", 3, 1, static_cast<int>(budget.maxArrayCopies), cnt, error) ||
                !fr.ReadVec3("start", false, Vector3f::ZERO, ap.start, error) ||
                !fr.ReadVec3("step", false, Vector3f(1.0f, 0.0f, 0.0f), ap.step, error) ||
                !fr.OptInt("columns", 3, 1, static_cast<int>(budget.maxArrayCopies), cols, error) ||
                !fr.OptInt("rows", 3, 1, static_cast<int>(budget.maxArrayCopies), rows, error) ||
                !fr.ReadVec2("spacing", false, Vector2f(1.0f, 1.0f), ap.spacing, error) ||
                !fr.ReadVec3("center", false, Vector3f::ZERO, ap.center, error) ||
                !fr.OptNum("radius", 2.0f, 0.0f, 1e4f, ap.radius, error) ||
                !fr.OptNum("start_angle_deg", 0.0f, -3600.0f, 3600.0f, ap.startAngleDeg, error) ||
                !fr.OptNum("sweep_deg", 360.0f, -3600.0f, 3600.0f, ap.sweepDeg, error) ||
                !fr.OptBool("align", true, ap.align, error) || !fr.CheckNoUnknown(error)) return false;
            ap.count = static_cast<std::uint32_t>(cnt);
            ap.columns = static_cast<std::uint32_t>(cols);
            ap.rows = static_cast<std::uint32_t>(rows);
            if (modeStr == "linear") ap.mode = MeshArrayMode::Linear;
            else if (modeStr == "radial") ap.mode = MeshArrayMode::Radial;
            else if (modeStr == "grid") ap.mode = MeshArrayMode::Grid;
            else { error = id + ": unknown mesh_array mode '" + modeStr + "'."; return false; }
            const RawTriangleMesh* m = nullptr;
            if (!getMesh(id, src, m)) return false;
            if (!dryValidateOnly)
            {
                if (!BuildMeshArray(*m, ap, budget, vMesh[id], error))
                {
                    error = id + ": " + error;
                    return false;
                }
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "mesh_scatter")
        {
            std::string tgt, inst;
            MeshScatterParams sp;
            int cnt = 16;
            if (!fr.ReqStr("target", tgt, error) || !fr.ReqStr("instance", inst, error) ||
                !fr.OptInt("count", 16, 1, static_cast<int>(budget.maxArrayCopies), cnt, error) ||
                !fr.OptU64("seed", 42, sp.seed, error) ||
                !fr.OptBool("align_normal", true, sp.alignNormal, error) ||
                !fr.OptNum("max_slope_deg", 180.0f, 0.0f, 180.0f, sp.maxSlopeDeg, error) ||
                !fr.OptNum("min_distance", 0.0f, 0.0f, 1e4f, sp.minDistance, error) ||
                !fr.ReadVec2("yaw_range_deg", false, Vector2f(0.0f, 360.0f), sp.yawRangeDeg, error) ||
                !fr.ReadVec2("scale_range", false, Vector2f(0.8f, 1.2f), sp.scaleRange, error) ||
                !fr.OptNum("offset_along_normal", 0.0f, -1e3f, 1e3f, sp.offsetAlongNormal, error) ||
                !fr.CheckNoUnknown(error)) return false;
            sp.count = static_cast<std::uint32_t>(cnt);
            const RawTriangleMesh* mt = nullptr;
            const RawTriangleMesh* mi = nullptr;
            if (!getMesh(id, tgt, mt) || !getMesh(id, inst, mi)) return false;
            if (!dryValidateOnly)
            {
                if (!BuildMeshScatter(*mt, *mi, sp, budget, vMesh[id], error))
                {
                    error = id + ": " + error;
                    return false;
                }
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "mesh_refine")
        {
            RefineOptions options;
            std::string src;
            const RawTriangleMesh* mesh = nullptr;
            if (!fr.ReqStr("source", src, error) || !DecodeRefine(fr, options, error) || !getMesh(id, src, mesh))
                return false;
            auto& refined = vMesh[id];
            if (!dryValidateOnly && !RefineMesh(*mesh, options, budget, refined, error))
            {
                error = id + ": " + error;
                return false;
            }
        }
        else if (op == "mesh_retriangulate" || op == "mesh_simplify")
        {
            std::string src;
            RetriangulateOptions retess;
            SimplifyOptions simplify;
            if (!fr.ReqStr("source", src, error))
                return false;
            if (op == "mesh_retriangulate")
            {
                if (!fr.OptNum("min_angle_deg", 15, .01f, 60, retess.minAngleDeg, error) ||
                    !fr.OptNum("max_displacement", 0, 0, 1e6f, retess.maxDisplacement, error) ||
                    !fr.OptNum("crease_deg", 45, 1, 180, retess.creaseDeg, error) ||
                    !fr.OptInt("iterations", 4, 1, 12, retess.iterations, error))
                    return false;
            }
            else if (!fr.RequireNum("ratio", simplify.ratio, .001f, 1, error) ||
                     !fr.OptNum("target_error", .01f, 0, 1, simplify.targetError, error) ||
                     !fr.OptNum("min_angle_deg", 5, 0, 60, simplify.minAngleDeg, error) ||
                     !fr.OptNum("max_edge", 0, 0, 1e6f, simplify.maxEdge, error))
                return false;
            const RawTriangleMesh* mesh = nullptr;
            if (!fr.CheckNoUnknown(error) || !getMesh(id, src, mesh))
                return false;
            auto& result = vMesh[id];
            if (!dryValidateOnly)
            {
                result = *mesh;
                bool ok = op == "mesh_retriangulate" ? RetriangulateMesh(result, retess, error)
                                                      : SimplifyMesh(result, simplify, error);
                if (!ok)
                {
                    error = id + ": " + error;
                    return false;
                }
            }
        }
        else if (op == "mesh_bevel" || op == "mesh_curvature_mask" || op == "mesh_occlusion_mask")
        {
            std::string src;
            BevelOptions bevel;
            float angle = 90, radius = 0;
            int samples = 32;
            if (!fr.ReqStr("source", src, error))
                return false;
            if (op == "mesh_bevel")
            {
                if (!fr.RequireNum("width", bevel.width, 1e-5f, 1e4f, error) ||
                    !fr.OptNum("angle_deg", 30, 0.01f, 180, bevel.angleDeg, error) ||
                    !fr.OptStr("selection", "both", bevel.selection, error) ||
                    !fr.OptInt("segments", 1, 1, 8, bevel.segments, error) ||
                    !fr.OptBool("clamp_width", false, bevel.clampWidth, error) ||
                    !fr.OptStr("bevel_slot", {}, bevel.slot, error))
                    return false;
                if (bevel.selection != "convex" && bevel.selection != "concave" && bevel.selection != "both")
                {
                    error = id + ": selection must be convex, concave or both";
                    return false;
                }
            }
            else if (op == "mesh_curvature_mask")
            {
                if (!fr.OptNum("angle_deg", 90, 0.01f, 180, angle, error))
                    return false;
            }
            else if (op == "mesh_occlusion_mask")
            {
                if (!fr.RequireNum("radius", radius, 1e-5f, 1e5f, error) ||
                    !fr.OptInt("samples", 32, 1, 128, samples, error))
                    return false;
            }
            const RawTriangleMesh* m = nullptr;
            if (!fr.CheckNoUnknown(error) || !getMesh(id, src, m))
                return false;
            auto& result = vMesh[id];
            if (!dryValidateOnly)
            {
                result = *m;
                bool ok = op == "mesh_bevel" ? BevelEdges(result, bevel, budget, error) :
                          op == "mesh_curvature_mask" ? CurvatureMask(result, angle, error) :
                          OcclusionMaskBake(result, radius, samples, error);
                if (!ok)
                {
                    error = id + ": " + error;
                    return false;
                }
            }
        }
        else if (op == "mesh_bend" || op == "mesh_twist" || op == "mesh_taper" || op == "mesh_noise_displace" ||
                 op == "mesh_vertex_mask")
        {
            DeformParams p{};
            std::string src;
            if (!fr.ReqStr("source", src, error) || !fr.OptInt("axis", 2, 0, 2, p.axis, error) ||
                !fr.ReadVec2("range", false, {0, 1}, p.range, error))
                return false;
            if (!(0 <= p.range.x && p.range.x < p.range.y && p.range.y <= 1))
            {
                error = id + ": expected 0 <= range start < end <= 1.";
                return false;
            }
            if (op == "mesh_vertex_mask")
                p.mode = DeformMode::Mask;
            else if (op == "mesh_noise_displace")
            {
                p.mode = DeformMode::Noise;
                if (!fr.RequireNum("amplitude", p.strength, 0, 100, error) ||
                    !fr.OptNum("frequency", 1, 1e-4f, 1e4f, p.frequency, error) || !fr.OptU64("seed", 0, p.seed, error))
                    return false;
            }
            else if (op == "mesh_taper")
            {
                p.mode = DeformMode::Taper;
                if (!fr.RequireNum("end_scale", p.strength, 0.001f, 100, error))
                    return false;
            }
            else
            {
                p.mode = op == "mesh_bend" ? DeformMode::Bend : DeformMode::Twist;
                if (!fr.RequireNum("angle_deg", p.strength, -360, 360, error))
                    return false;
            }
            const RawTriangleMesh* m = nullptr;
            if (!fr.CheckNoUnknown(error) || !getMesh(id, src, m))
                return false;
            auto& resultMesh = vMesh[id];
            if (!dryValidateOnly)
            {
                resultMesh = *m;
                if (!DeformRawMesh(resultMesh, p, error))
                {
                    error = id + ": " + error;
                    return false;
                }
            }
        }
        else if (op == "mesh_smooth")
        {
            std::string src; int iters = 4; float lam = 0.5f, mu = -0.53f;
            if (!fr.ReqStr("source", src, error) ||
                !fr.OptInt("iterations", 4, 1, 20, iters, error) ||
                !fr.OptNum("lambda", 0.5f, 0.01f, 0.99f, lam, error) ||
                !fr.OptNum("mu", -0.53f, -0.99f, -0.01f, mu, error) || !fr.CheckNoUnknown(error)) return false;
            const RawTriangleMesh* m = nullptr;
            if (!getMesh(id, src, m)) return false;
            if (!dryValidateOnly)
            {
                vMesh[id] = *m;
                SmoothRawMeshTaubin(vMesh[id], iters, lam, mu);
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "uv_map")
        {
            std::string src, modeStr;
            UvMapParams up;
            if (!fr.ReqStr("source", src, error) || !fr.OptStr("mode", "triplanar_box", modeStr, error) ||
                !fr.ReadAxis("axis", 2, up.axis, error) ||
                !fr.OptNum("world_scale", 1.0f, 1e-3f, 1e4f, up.worldScale, error) ||
                !fr.ReadScaleVec2("scale", up.scale, error) ||
                !fr.ReadVec2("offset", false, Vector2f::ZERO, up.offset, error) ||
                !fr.OptNum("rotate_deg", 0.0f, -3600.0f, 3600.0f, up.rotateDeg, error) ||
                !fr.CheckNoUnknown(error)) return false;
            if (modeStr == "triplanar_box") up.mode = UvMapMode::TriplanarBox;
            else if (modeStr == "planar") up.mode = UvMapMode::Planar;
            else if (modeStr == "cylindrical") up.mode = UvMapMode::Cylindrical;
            else if (modeStr == "spherical") up.mode = UvMapMode::Spherical;
            else if (modeStr == "uv_transform") up.mode = UvMapMode::UvTransform;
            else { error = id + ": unknown uv_map mode '" + modeStr + "'."; return false; }
            const RawTriangleMesh* m = nullptr;
            if (!getMesh(id, src, m)) return false;
            if (!dryValidateOnly)
            {
                vMesh[id] = *m;
                ApplyUvMapRaw(vMesh[id], up);
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "assign_material")
        {
            std::string src, slot, fromSlot;
            if (!fr.ReqStr("source", src, error) || !fr.ReqStr("slot", slot, error) ||
                !fr.OptStr("from_slot", {}, fromSlot, error) || !fr.CheckNoUnknown(error)) return false;
            const RawTriangleMesh* m = nullptr;
            if (!getMesh(id, src, m)) return false;
            if (!dryValidateOnly)
            {
                vMesh[id] = *m;
                AssignMaterialRaw(vMesh[id], slot, fromSlot);
            }
            else
            {
                vMesh[id] = RawTriangleMesh{};
            }
        }
        else if (op == "compute_normals")
        {
            std::string src; float deg = 45.0f;
            if (!fr.ReqStr("source", src, error) ||
                !fr.OptNum("crease_angle_deg", 45.0f, 0.0f, 180.0f, deg, error) ||
                !fr.CheckNoUnknown(error)) return false;
            finalCreaseDeg = deg;
            const RawTriangleMesh* m = nullptr;
            if (!getMesh(id, src, m)) return false;
            if (!dryValidateOnly) vMesh[id] = *m;
            else vMesh[id] = RawTriangleMesh{};
        }
    }

    if (dryValidateOnly)
        return true;

    result->id = dag.output;
    const PortType type = dag.types.at(dag.output);
    result->type = PortTypeName(type);
    result->creaseAngleDeg = finalCreaseDeg;
    switch (type)
    {
    case PortType::Sdf2D: result->sdf2d = std::move(v2d.at(dag.output)); break;
    case PortType::Height2D: result->height2d = std::move(vH2d.at(dag.output)); break;
    case PortType::Sdf3D:
        result->sdf3d = std::move(v3d.at(dag.output));
        result->materials = std::move(slotTable);
        break;
    case PortType::Mesh:
        result->mesh = std::move(vMesh.at(dag.output));
        result->materials = result->mesh.materials;
        break;
    }
    return true;
}

bool ReadGraphBody(const json& doc, json& body, std::string& error)
{
    if (!doc.is_object())
    {
        error = "MeshGraph JSON must be an object.";
        return false;
    }
    body = doc.contains("mesh_graph") && doc["mesh_graph"].is_object() ? doc["mesh_graph"] : doc;
    if (!body.contains("nodes") || !body["nodes"].is_object() ||
        !body.contains("output") || !body["output"].is_string())
    {
        error = "MeshGraph requires object 'nodes' and string 'output'.";
        return false;
    }
    if (body.contains("schema_version") && !body["schema_version"].is_number())
    {
        error = "MeshGraph 'schema_version' must be numeric.";
        return false;
    }
    return true;
}

bool SampleMeshXY(const RawTriangleMesh& mesh, const std::vector<Vector3f>& points,
    std::vector<MeshNodeSample>& out, std::string& error)
{
    // Bin queries, not faces. This keeps scratch storage linear in the number of
    // queries even if many triangles span the entire query rectangle.
    AABB2D bounds;
    for (const auto& p : points)
        bounds.Merge(Vector2f(p.x, p.y));
    const int side = std::clamp(static_cast<int>(std::sqrt(points.size())), 1, 256);
    auto bin = [side](double x, double lo, double hi) {
        if (x <= lo || lo == hi) return 0;
        if (x >= hi) return side - 1;
        return (std::min)(side - 1, static_cast<int>((x - lo) / (hi - lo) * side));
    };
    auto binX = [&](float x) { return bin(x, bounds.vMin.x, bounds.vMax.x); };
    auto binY = [&](float y) { return bin(y, bounds.vMin.y, bounds.vMax.y); };
    std::vector<std::vector<std::size_t>> bins(side * side);
    for (std::size_t i = 0; i < points.size(); ++i)
        bins[binY(points[i].y) * side + binX(points[i].x)].push_back(i);

    for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
    {
        const auto& tri = mesh.triangles[t];
        const auto [a, b, c] = tri.idx;
        if ((std::max)({a, b, c}) >= mesh.positions.size())
        {
            error = "Mesh sample: invalid triangle index.";
            return false;
        }
        const Vector3f& p = mesh.positions[a];
        const Vector3f& q = mesh.positions[b];
        const Vector3f& r = mesh.positions[c];
        const float x0 = (std::min)({p.x, q.x, r.x}), x1 = (std::max)({p.x, q.x, r.x});
        const float y0 = (std::min)({p.y, q.y, r.y}), y1 = (std::max)({p.y, q.y, r.y});
        if (x1 < bounds.vMin.x || x0 > bounds.vMax.x || y1 < bounds.vMin.y || y0 > bounds.vMax.y)
            continue;

        const double ux = double(q.x) - p.x, uy = double(q.y) - p.y;
        const double vx = double(r.x) - p.x, vy = double(r.y) - p.y;
        const double det = ux * vy - uy * vx;
        if (det == 0.0 || !std::isfinite(det))
            continue; // Vertical or degenerate face.
        Vector3f normal = Vector3f::Cross(q - p, r - p);
        const float len = normal.Length();
        if (!(len > 0.0f) || !std::isfinite(len))
            continue;
        normal = normal * (1.0f / len);
        const int left = binX(x0), right = binX(x1), top = binY(y0), bottom = binY(y1);
        for (int y = top; y <= bottom; ++y)
        for (int x = left; x <= right; ++x)
        for (const auto i : bins[y * side + x])
        {
            const double dx = double(points[i].x) - p.x, dy = double(points[i].y) - p.y;
            const double u = (dx * vy - dy * vx) / det;
            const double v = (ux * dy - uy * dx) / det;
            const double w = 1.0 - u - v;
            if (u < -1e-9 || v < -1e-9 || w < -1e-9)
                continue;
            const float z = static_cast<float>(w * p.z + u * q.z + v * r.z);
            auto& hit = out[i];
            if (hit.hit && z <= hit.value)
                continue; // Stable face order on shared edges and coincident faces.
            hit.hit = true;
            hit.value = hit.position.z = z;
            hit.triangle = static_cast<std::uint32_t>(t);
            hit.matId = tri.matId;
            hit.normal = normal;
            if (mesh.uvs.size() == mesh.positions.size())
                hit.uv = mesh.uvs[a] * float(w) + mesh.uvs[b] * float(u) + mesh.uvs[c] * float(v);
            if (!mesh.masks.empty())
                for (unsigned j = 0; j < MaskCount; ++j)
                    hit.masks[j] = mesh.masks[a][j] * float(w) + mesh.masks[b][j] * float(u) + mesh.masks[c][j] * float(v);
        }
    }
    return true;
}

} // namespace

bool MeshNodeValue::Sample(const std::vector<Vector3f>& points, std::vector<MeshNodeSample>& out,
    std::string& error, float epsilon) const
{
    out.clear();
    if (points.empty() || !std::isfinite(epsilon) || epsilon <= 0.0f)
    {
        error = "Sampling requires points and a finite positive epsilon.";
        return false;
    }
    out.reserve(points.size());
    for (const auto& p : points)
    {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
        {
            error = "Sample coordinates must be finite.";
            return false;
        }
        MeshNodeSample sample;
        sample.position = p;
        out.push_back(sample);
    }
    if (type == "mesh")
        return SampleMeshXY(mesh, points, out, error);
    if (!height2d && !sdf2d && !sdf3d)
    {
        error = "Cannot sample an empty MeshGraph node.";
        return false;
    }
    for (auto& sample : out)
    {
        const Vector3f p = sample.position;
        sample.hit = true;
        if (sdf3d)
        {
            const SdfSample value = sdf3d->Eval(p);
            sample.value = value.dist;
            sample.matId = value.matId;
            auto diff = [&](const Vector3f& axis) {
                return sdf3d->Eval(p + axis * epsilon).dist - sdf3d->Eval(p - axis * epsilon).dist;
            };
            sample.normal = Vector3f(diff(Vector3f::UNIT_X), diff(Vector3f::UNIT_Y), diff(Vector3f::UNIT_Z));
        }
        else
        {
            const Vector2f xy(p.x, p.y);
            auto eval = [&](const Vector2f& q) { return height2d ? height2d->Eval(q) : sdf2d->Eval(q); };
            sample.value = eval(xy);
            const float dx = eval(xy + Vector2f(epsilon, 0)) - eval(xy - Vector2f(epsilon, 0));
            const float dy = eval(xy + Vector2f(0, epsilon)) - eval(xy - Vector2f(0, epsilon));
            sample.normal = height2d ? Vector3f(-dx, -dy, 2.0f * epsilon) : Vector3f(dx, dy, 0);
            sample.position.z = height2d ? sample.value : 0.0f;
        }
        const float len = sample.normal.Length();
        if (!std::isfinite(sample.value) || !std::isfinite(len))
        {
            error = id + ": non-finite field sample.";
            return false;
        }
        if (len > 0.0f)
            sample.normal = sample.normal * (1.0f / len);
    }
    return true;
}

bool MeshGraph::FromJson(const json& doc, MeshGraph& outGraph, std::string& error)
{
    return ReadGraphBody(doc, outGraph.doc_, error) && outGraph.Validate(error);
}

bool MeshGraph::EvaluateNode(const json& doc, const std::string& node, MeshNodeValue& out,
    std::string& error, const json& paramOverrides, const MeshEvalBudget& budget)
{
    out = {};
    MeshGraph graph;
    if (!ReadGraphBody(doc, graph.doc_, error))
        return false;
    if (!node.empty())
        graph.doc_["output"] = node;
    json resolved;
    CompiledDag dag;
    return graph.ResolveWithParams(paramOverrides, resolved, error) &&
        CompileDag(resolved, budget, dag, error, false) &&
        ExecuteDag(dag, budget, &out, error);
}

bool MeshGraph::Load(const std::filesystem::path& file, MeshGraph& outGraph, std::string& error)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
    {
        error = "Cannot open MeshGraph file: " + file.u8string();
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    try
    {
        const json doc = json::parse(ss.str());
        return FromJson(doc, outGraph, error);
    }
    catch (const std::exception& e)
    {
        error = "Failed parsing MeshGraph JSON: " + std::string(e.what());
        return false;
    }
}

bool MeshGraph::ResolveWithParams(const json& paramOverrides, json& outResolved, std::string& error) const
{
    json params = json::object();
    if (doc_.contains("parameters"))
    {
        if (!doc_["parameters"].is_object())
        {
            error = "MeshGraph 'parameters' must be an object.";
            return false;
        }
        params = doc_["parameters"];
    }
    if (!paramOverrides.is_null())
    {
        if (!paramOverrides.is_object())
        {
            error = "Parameter overrides must be a JSON object.";
            return false;
        }
        for (auto it = paramOverrides.begin(); it != paramOverrides.end(); ++it)
            params[it.key()] = it.value();
    }

    json resolvedNodes;
    if (!SubstituteParamsRecursive(doc_["nodes"], params, resolvedNodes, 0, error))
        return false;
    outResolved = json{
        {"schema_version", doc_.value("schema_version", 1)},
        {"nodes", std::move(resolvedNodes)},
        {"output", doc_["output"]},
    };
    return true;
}

bool MeshGraph::Validate(std::string& error, const json& paramOverrides, const MeshEvalBudget& budget) const
{
    json resolved;
    if (!ResolveWithParams(paramOverrides, resolved, error))
        return false;
    CompiledDag dag;
    if (!CompileDag(resolved, budget, dag, error))
        return false;
    return ExecuteDag(dag, budget, nullptr, error);
}

bool MeshGraph::Evaluate(ProceduralModelData& outModel, std::string& error,
    const json& paramOverrides, const MeshEvalBudget& budget) const
{
    json resolved;
    if (!ResolveWithParams(paramOverrides, resolved, error))
        return false;
    CompiledDag dag;
    if (!CompileDag(resolved, budget, dag, error))
        return false;
    const auto startTime = std::chrono::steady_clock::now();
    MeshNodeValue value;
    if (!ExecuteDag(dag, budget, &value, error) ||
        !FinalizeMesh(value.mesh, value.creaseAngleDeg, budget, outModel, error))
        return false;
    const auto endTime = std::chrono::steady_clock::now();
    outModel.evalTimeMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();
    return true;
}

namespace
{

// All examples can be evaluated by adding the example node to this shared set.
json SchemaExampleNodes()
{
    return {
        {"disc", {{"op", "circle_2d"}, {"radius", 0.4}}},
        {"rect", {{"op", "box_2d"}, {"size", {1, 0.5}}}},
        {"hill", {{"op", "radial_height"}, {"radius", 2}}},
        {"noise", {{"op", "noise_height"}, {"seed", 7}}},
        {"ball", {{"op", "sphere"}, {"radius", 0.5}}},
        {"cube", {{"op", "box"}, {"size", {1, 1, 1}}}},
        {"ground", {{"op", "heightfield_to_mesh"}, {"height", "hill"}, {"size_xy", {5, 5}}, {"resolution_xy", 8}}},
        {"hard_box", {{"op", "mesh_beveled_box"}, {"size", {1, 1, 1}}}},
        {"post", {{"op", "contour_extrude"}, {"profile", "disc"}, {"height", 1}, {"resolution", 24}}},
    };
}

json SchemaExample(const std::string& op, PortType output)
{
    json n = {{"op", op}};
    if (IsBoolOp(op) || op == "blend_height")
    {
        n["a"] = output == PortType::Sdf2D ? "disc" : output == PortType::Sdf3D ? "ball" : "hill";
        n["b"] = output == PortType::Sdf2D ? "rect" : output == PortType::Sdf3D ? "cube" : "noise";
    }
    else if (op == "circle_2d" || op == "regular_polygon_2d" || op == "sphere") n["radius"] = 0.5;
    else if (op == "box_2d") n["size"] = {1, 0.6};
    else if (op == "box") n["size"] = {1, 1, 1};
    else if (op == "ellipse_2d") n["radii"] = {1, 0.5};
    else if (op == "ellipsoid") n["radii"] = {1, 0.5, 0.75};
    else if (op == "ring_2d" || op == "star_2d") { n["outer_radius"] = 1; n["inner_radius"] = 0.5; }
    else if (op == "capsule_2d") { n["a"] = {-1, 0}; n["b"] = {1, 0}; n["radius"] = 0.2; }
    else if (op == "capsule") { n["a"] = {0, 0, -1}; n["b"] = {0, 0, 1}; n["radius"] = 0.2; }
    else if (op == "arc_2d") { n["radius"] = 1; n["aperture_deg"] = 180; n["thickness"] = 0.1; }
    else if (op == "polygon_2d") n["points"] = {{0, 0}, {1, 0}, {0, 1}};
    else if (op == "sdf2d_height" || op == "extrude_2d" || op == "contour_extrude")
    {
        n["profile"] = "disc";
        n["height"] = 1;
    }
    else if (op == "lathe_2d" || op == "contour_lathe") { n["profile"] = "disc"; n["offset"] = 1; }
    else if (op == "loft_2d") { n["profiles"] = {"rect", "disc"}; n["heights"] = {0, 1}; }
    else if (op == "sweep_2d") { n["profile"] = "disc"; n["points"] = {{0, 0, 0}, {0, 0, 2}}; }
    else if (op == "heightfield_3d" || op == "heightfield_to_mesh")
    {
        n["height"] = "hill";
        n["size_xy"] = {4, 4};
    }
    else if (op == "cylinder" || op == "cone") { n["radius"] = 0.5; n["height"] = 1; }
    else if (op == "capped_cone") { n["radius_bottom"] = 0.5; n["radius_top"] = 0.25; n["height"] = 1; }
    else if (op == "torus") { n["major_radius"] = 1; n["minor_radius"] = 0.25; }
    else if (op == "plane") n["normal"] = {0, 0, 1};
    else if (op == "sdf_to_mesh") { n["source"] = "ball"; n["resolution"] = 16; }
    else if (op == "mesh_retriangulate")
    {
        n["source"] = "hard_box";
        n["min_angle_deg"] = 15;
        n["max_displacement"] = 0.01;
    }
    else if (op == "mesh_refine")
    {
        n["source"] = "hard_box";
        n["selection"] = "crease";
        n["max_edge"] = 0.25;
        n["iterations"] = 2;
    }
    else if (op == "mesh_beveled_box")
    {
        n["size"] = {1, 2, 1};
        n["bevel"] = 0.1;
    }
    else if (op == "mesh_corrugate")
        n["size"] = {3, 0.04, 2};
    else if (op == "mesh_beveled_cylinder")
    {
        n["radius"] = 0.5;
        n["height"] = 1;
        n["bevel"] = 0.05;
    }
    else if (op == "mesh_profile_extrude" || op == "mesh_sweep" || op == "mesh_loft")
    {
        const json section = {{-0.1, -0.1}, {0.1, -0.1}, {0.1, 0.1}, {-0.1, 0.1}};
        if (op == "mesh_loft")
        {
            n["sections"] = {section, section};
            n["heights"] = {0, 1};
        }
        else
            n["section"] = section;
        if (op == "mesh_profile_extrude")
            n["height"] = 1;
        if (op == "mesh_sweep")
            n["path"] = {{0, 0, 0}, {0, 0, 1}, {1, 0, 2}};
    }
    else if (op == "mesh_bevel" || op == "mesh_curvature_mask" || op == "mesh_occlusion_mask" || op == "mesh_simplify")
    {
        n["source"] = "hard_box";
        if (op == "mesh_bevel") n["width"] = 0.05;
        if (op == "mesh_occlusion_mask") n["radius"] = 1;
        if (op == "mesh_simplify") n["ratio"] = 0.5;
    }
    else if (op == "mesh_merge") n["inputs"] = {"ground", "post"};
    else if (op == "mesh_scatter") { n["target"] = "ground"; n["instance"] = "post"; n["count"] = 4; }
    else if (output == PortType::Height2D && op != "warp_height" && op != "clamp_height" &&
        op != "terrace_height" && op != "remap_height")
        n[op == "radial_height" ? "radius" : op == "ramp_height" ? "end" : "frequency"] = 1;
    else
    {
        n["source"] = output == PortType::Sdf2D ? "disc" : output == PortType::Sdf3D ? "ball" :
            output == PortType::Height2D ? "hill" : "post";
        if (op == "mesh_bend" || op == "mesh_twist")
            n["angle_deg"] = 15;
        if (op == "mesh_taper")
            n["end_scale"] = 0.7;
        if (op == "mesh_noise_displace")
            n["amplitude"] = 0.02;
        if (op == "repeat_2d") n["spacing"] = {1, 1};
        if (op == "repeat") n["spacing"] = {2, 2, 2};
        if (op == "round" || op == "round_2d") n["radius"] = 0.05;
        if (op == "shell" || op == "onion_2d") n["thickness"] = 0.1;
        if (op == "warp_height") n["field_x"] = "noise";
        if (op == "clamp_height") { n["min"] = 0; n["max"] = 0.8; }
        if (op == "bend") n["angle_deg"] = 30;
        if (op == "twist") n["rate_deg"] = 45;
        if (op == "taper") { n["scale_bottom"] = 1; n["scale_top"] = 0.5; n["z_min"] = -1; n["z_max"] = 1; }
        if (op == "material" || op == "assign_material") n["slot"] = "stone";
        if (op == "mesh_array") n["mode"] = "linear";
    }
    return n;
}

json DescribeOperator(const OpMeta& meta, const json& dependencies, const MeshEvalBudget& budget)
{
    const std::string op = meta.name;
    const json example = SchemaExample(op, meta.outType);
    json graph = {{"nodes", dependencies}, {"output", "example"}};
    graph["nodes"]["example"] = example;
    json fields = json::object();
    CompiledDag dag;
    std::string error;
    if (!CompileDag(graph, budget, dag, error, false) || !ExecuteDag(dag, budget, nullptr, error, &fields))
        throw std::logic_error("Invalid MeshGraph schema example for " + op + ": " + error);

    // These variadic/union fields have custom decoding outside FieldReader.
    auto arrayField = [](const json& items, int minItems) {
        return json{{"type", "array"}, {"required", true}, {"items", items}, {"minItems", minItems}};
    };
    auto vectorType = [](int size) {
        return json{{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", size}, {"maxItems", size}};
    };
    if (fields.contains("section"))
        fields["section"]["items"] = vectorType(2);
    if (op == "mesh_sweep")
        fields["path"]["items"] = vectorType(3);
    if (op == "mesh_loft")
    {
        fields["sections"]["items"] = arrayField(vectorType(2), 3);
        fields["heights"]["items"] = {{"type", "number"}};
    }
    if (op == "polygon_2d") fields["points"] = arrayField(vectorType(2), 3);
    if (op == "sweep_2d") fields["points"] = arrayField(vectorType(3), 2);
    if (op == "loft_2d")
    {
        fields["profiles"] = arrayField({{"type", "node"}}, 2);
        fields["heights"] = arrayField({{"type", "number"}}, 2);
        fields["heights"]["length_matches"] = "profiles";
    }
    if (op == "mesh_merge") fields["inputs"] = arrayField({{"type", "node"}}, 1);
    if (IsBoolOp(op))
    {
        fields["inputs"] = arrayField({{"type", "node"}}, 2);
        for (const char* key : {"inputs", "a", "b"}) fields[key]["required"] = false;
    }
    if (op == "sdf_to_mesh" || op == "heightfield_to_mesh")
    {
        const bool voxel = op == "sdf_to_mesh";
        const int dims = voxel ? 3 : 2;
        const json limits = {{"minimum", voxel ? 8 : 2},
            {"maximum", voxel ? budget.maxVoxelAxis : budget.maxHeightfieldAxis}};
        auto& resolution = fields[voxel ? "resolution" : "resolution_xy"];
        resolution = limits;
        resolution["type"] = {"integer", "array"};
        resolution["required"] = false;
        resolution["default"] = voxel ? DualContouringParams{}.resX : 64u;
        resolution["minItems"] = resolution["maxItems"] = dims;
        resolution["items"] = limits;
        resolution["items"]["type"] = "integer";
        if (voxel)
            fields["bounds"] = {{"type", "object"}, {"required", false}, {"auto", "source_bounds"},
                {"properties", {{"min", vectorType(3)}, {"max", vectorType(3)}}}, {"required_keys", {"min", "max"}}};
    }
    if (op == "mesh_refine")
    {
        fields["selection"]["enum"] = {"all", "crease", "mask", "bounds", "boundary"};
        fields["mask"]["enum"] = MaskNames;
        fields["angle_deg"]["selection"] = "crease";
        for (auto field : {"mask", "threshold"}) fields[field]["selection"] = "mask";
        for (auto field : {"bounds_min", "bounds_max"}) fields[field]["required_for"] = "bounds";
    }
    if (op == "mirror_2d") fields["axis"]["enum"] = {"x", "y"};
    if (op == "blend_height") fields["mode"]["enum"] = {"add", "multiply", "max", "min", "mix"};
    if (op == "displace") fields["noise_type"]["enum"] = {"fbm", "ridged", "voronoi", "gyroid"};
    if (op == "mesh_transform") fields["pivot"]["enum"] = {"none", "center", "bottom", "top"};
    if (op == "mesh_array") fields["mode"]["enum"] = {"linear", "radial", "grid"};
    if (op == "uv_map") fields["mode"]["enum"] = {"triplanar_box", "planar", "cylindrical", "spherical", "uv_transform"};
    if (op == "warp_height")
    {
        fields["field_y"].erase("default");
        fields["field_y"]["default_ref"] = "field_x";
    }
    for (auto it = fields.begin(); it != fields.end(); ++it)
    {
        if (const char* ref = ReferenceType(op, it.key(), meta.outType))
        {
            it.value()["ref_type"] = ref;
            if (it.value()["type"] == "array") it.value()["items"]["ref_type"] = ref;
            else it.value()["type"] = "node";
        }
    }
    json description = {{"op", op}, {"output_type", PortTypeName(meta.outType)}, {"params", meta.paramsHint},
        {"fields", std::move(fields)}, {"example", example}};
    if (IsBoolOp(op)) description["one_of_required"] = {{"a", "b"}, {"inputs"}};
    return description;
}

} // namespace

json MeshGraph::DescribeSchema(AgentDetailLevel detail)
{
    MeshEvalBudget b;
    json budgetJson{
        {"max_nodes", b.maxNodes},
        {"max_vertices", b.maxVertices},
        {"max_triangles", b.maxTriangles},
        {"max_voxel_axis", b.maxVoxelAxis},
        {"max_active_cells", b.maxActiveCells},
        {"max_heightfield_axis", b.maxHeightfieldAxis},
        {"max_array_copies", b.maxArrayCopies},
    };
    if (detail == AgentDetailLevel::Summary)
    {
        std::map<std::string, json> groups;
        for (const auto& m : kOpRegistry)
            groups[PortTypeName(m.outType)].push_back(m.name);
        return json{
            {"schema_version", 1},
            {"coordinate_system", "right_handed_z_up"},
            {"unit", "meter"},
            {"ops", json{
                {"sdf2d", groups["sdf2d"]},
                {"height2d", groups["height2d"]},
                {"sdf3d", groups["sdf3d"]},
                {"mesh", groups["mesh"]},
            }},
            {"budgets", std::move(budgetJson)},
        };
    }

    static const json dependencies = SchemaExampleNodes();
    static const json ops = [] {
        json entries = json::array();
        for (const auto& m : kOpRegistry)
            entries.push_back(DescribeOperator(m, dependencies, MeshEvalBudget{}));
        return entries;
    }();
    return json{
        {"schema_version", 1},
        {"coordinate_system", "right_handed_z_up"},
        {"unit", "meter"},
        {"ops", ops},
        {"example_nodes", dependencies},
        {"uv_modes", {"triplanar_box", "planar", "cylindrical", "spherical", "uv_transform"}},
        {"texture_channels", {"base_color", "normal", "roughness", "metallic", "ao", "emissive", "opacity"}},
        {"budgets", std::move(budgetJson)},
    };
}

} // namespace Aurora::MeshGen
