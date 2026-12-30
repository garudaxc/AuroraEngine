#include "Render/Common/CameraProjectionUtils.h"

#include "Math/MathFunction.h"

#include <cmath>
#include <cstdio>
#include <limits>

int TestCameraProjection()
{
    using namespace Aurora;
    using json = nlohmann::json;
    int failures = 0;
    auto check = [&](bool condition, const char* description) {
        if (!condition)
        {
            std::fprintf(stderr, "FAIL (camera projection): %s\n", description);
            ++failures;
        }
    };
    auto close = [](const json& values, std::initializer_list<double> expected) {
        if (!values.is_array() || values.size() != expected.size())
            return false;
        std::size_t i = 0;
        for (const auto v : expected)
        {
            if (!values[i].is_number() || !(std::abs(values[i].get<double>() - v) < 1e-4))
                return false;
            ++i;
        }
        return true;
    };
    ProjectionView view{Matrix4f::PerspectiveFovRH(Mathf::PI / 2.0f, 1.0f, 1.0f, 9.0f),
                        100, 50, 400, 400, Vector3f::ZERO};
    auto query = [&](const char* command, const json& params) {
        return CameraProjectionQuery(command, view, params, AgentDetailLevel::Summary);
    };
    const auto projected = query("camera.project", {{"points", {
        {1, 0.5, -2}, {0, 0, -4}, {0, 0, 1}, {3, 0, -2}, {0, 0, -0.5}, {0, 0, 0}}}});
    auto points = projected.result["items"];
    check(projected.ok && projected.truncated && points.size() == 6, "six points in input order");
    check(close(points[0]["pixel"], {400, 200}) && points[0]["in_frustum"] == true, "side panel and Y flip");
    check(close(points[1]["pixel"], {300, 250}), "center projection");
    check(points[2]["behind_camera"] == true && points[2]["pixel"].is_null(), "behind eye");
    check(points[3]["in_frustum"] == false && points[3]["behind_camera"] == false, "outside right");
    check(points[4]["in_frustum"] == false && points[4]["behind_camera"] == false, "before near");
    check(points[5]["depth"].is_null(), "zero w");
    auto world = query("camera.unproject", {{"pixels", {points[0]["pixel"], points[1]["pixel"]}},
                                        {"depths", {points[0]["depth"], points[1]["depth"]}}});
    check(world.ok && close(world.result["items"][0]["world"], {1, 0.5, -2}) &&
          close(world.result["items"][1]["world"], {0, 0, -4}), "world to screen to world");

    const json pixels{{300, 250}, {400, 200}};
    auto rays = query("camera.screen_ray", {{"pixels", pixels}});
    check(rays.ok && close(rays.result["items"][0]["origin"], {0, 0, -1}) &&
          close(rays.result["items"][0]["direction"], {0, 0, -1}), "near-plane ray origin");
    rays = query("camera.screen_ray", {{"pixels", {{99, 200}, {100, 200}}}});
    check(rays.ok && rays.result["items"][0]["in_viewport"] == false &&
          rays.result["items"][1]["in_viewport"] == true, "sidebar excluded from viewport");
    world = query("camera.unproject", {{"pixels", pixels}, {"plane", {0, 0, 2, 4}}});
    check(world.ok && close(world.result["items"][1]["world"], {1, 0.5, -2}), "nonunit plane");
    world = query("camera.unproject", {{"pixels", pixels}, {"plane", {1, 0, 0, -1}}});
    check(world.ok && world.result["items"][0]["reason"] == "parallel_to_plane" &&
          close(world.result["items"][1]["world"], {1, 0.5, -2}), "mixed plane hits");
    world = query("camera.unproject", {{"pixels", pixels}, {"plane", {0, 0, 1, -1}}});
    check(world.ok && world.result["items"][0]["reason"] == "behind_ray", "plane behind ray");
    auto frustum = query("camera.frustum", json::object());
    check(frustum.ok && frustum.result["view_projection"].size() == 16 &&
          close(frustum.result["planes"]["near"], {0, 0, -1, -1}) &&
          close(frustum.result["planes"]["far"], {0, 0, 1, 9}) &&
          frustum.result["planes"]["left"][0].get<double>() > 0.0 &&
          frustum.result["planes"]["right"][0].get<double>() < 0.0 &&
          frustum.result["planes"]["bottom"][1].get<double>() > 0.0 &&
          frustum.result["planes"]["top"][1].get<double>() < 0.0, "inward normalized planes");

    const AABB small({-0.5f, -0.5f, -3}, {0.5f, 0.5f, -2});
    const AABB wall({-100, -100, -4}, {100, 100, -2});
    const AABB nearCrossing({-0.25f, -0.25f, -2}, {0.25f, 0.25f, 1});
    auto areas = CameraProjectionQuery("camera.screen_bounds", view, json::object(), AgentDetailLevel::Full,
        {{42, small}, {76, wall}, {87, nearCrossing}, {95, AABB()}});
    auto boxes = areas.result["items"];
    check(areas.ok && !areas.truncated && boxes[0]["id"] == 42 && boxes[0]["fully_inside"] == true &&
          close(boxes[0]["bounds_px"], {250, 200, 350, 300}), "inside box");
    check(boxes[1]["clipped"] == true && close(boxes[1]["bounds_px"], {100, 50, 500, 450}),
          "wall covering frustum without any on-screen AABB corners");
    check(boxes[2]["clipped"] == true && close(boxes[2]["bounds_px"], {250, 200, 350, 300}),
          "clipping across eye and near plane");
    check(boxes[3]["in_frustum"].is_null(), "empty bounds are unknown");
    check(ProjectScreenBounds(view, {{-1, -1, 2}, {1, 1, 3}})["in_frustum"] == false, "behind box");
    check(ProjectScreenBounds(view, {{-1, -1, -15}, {1, 1, -10}})["in_frustum"] == false, "far box");
    check(close(ProjectScreenBounds(view, {{-100, -100, -100}, {100, 100, 100}})["bounds_px"],
                {100, 50, 500, 450}), "camera and entire frustum contained");

    view.viewProj = Matrix4f::OrthoRH(4, 4, 1, 9);
    rays = query("camera.screen_ray", {{"pixels", pixels}});
    check(rays.ok && close(rays.result["items"][1]["origin"], {1, 0.5, -1}) &&
          close(rays.result["items"][1]["direction"], {0, 0, -1}), "parallel orthographic rays");
    world = query("camera.unproject", {{"pixels", pixels}, {"depth", 0.5}});
    check(world.ok && close(world.result["items"][1]["world"], {1, 0.5, -5}), "shared depth");
    points = query("camera.project", {{"points", {{0, 0, 2}, {0, 0, -0.1}}}}).result["items"];
    check(points[0]["behind_camera"] == true && points[1]["behind_camera"] == false, "orthographic eye plane");
    view.eye = std::nullopt;
    points = query("camera.project", {{"points", {{0, 0, 2}}}}).result["items"];
    check(points[0]["behind_camera"].is_null(), "orthographic without eye reports null behind_camera");
    view.eye = Vector3f::ZERO;
    view.viewProj = Matrix4f::OrthoRH(400, 400, 1, 1001);
    world = query("camera.unproject", {{"pixels", pixels}, {"depth", 0.5}});
    check(world.ok && close(world.result["items"][1]["world"], {100, 50, -501}), "small determinant");

    const Vector3f eye(3, -4, 1);
    MatrixMultiply(view.viewProj, Matrix4f::LookAtRH(eye, {0, 0, 1}),
                   Matrix4f::PerspectiveFovRH(Mathf::PI / 2.0f, 1, 0.01f, 1000.0f));
    view.eye = eye;
    world = query("camera.unproject", {{"pixels", pixels}, {"plane", {0, 1, 0, 0}}});
    check(world.ok && close(world.result["items"][0]["world"], {0, 0, 1}), "rotated and translated camera");
    check(!query("camera.unproject", {{"pixels", pixels}, {"depth", -1}}).ok &&
          !query("camera.unproject", {{"pixels", pixels}, {"depths", {0.1}}}).ok &&
          !query("camera.unproject", {{"pixels", pixels}, {"plane", {0, 0, 0, 1}}}).ok &&
          !query("camera.unproject", {{"pixels", pixels}, {"depth", 0.2}, {"plane", {0, 1, 0, 0}}}).ok,
          "invalid depth or plane inputs");
    check(!query("camera.project", {{"points", {{1, 2}}}}).ok &&
          !query("camera.project", {{"points", {{1, 2, std::numeric_limits<double>::infinity()}}}}).ok,
          "invalid world points");
    view.viewProj = Matrix4f::ZERO;
    check(!query("camera.frustum", json::object()).ok, "singular matrix");
    view.viewProj = Matrix4f::IDENTITY;
    view.width = 0;
    check(!query("camera.frustum", json::object()).ok, "empty viewport");
    return failures;
}
