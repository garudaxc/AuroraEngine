#include "Core/stdheader.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Core/CmdSystem.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/Lighting/ShadowRender.h"
#include "Render/Diagnostics/RenderVisualization.h"

#include <cmath>
#include <iostream>
#include <limits>

using namespace Aurora;

namespace
{
int failures = 0;
void Check(bool ok, const char* what)
{
    if (!ok)
    {
        std::cerr << "CSM: " << what << '\n';
        ++failures;
    }
}

ExtractedCamera Camera()
{
    ExtractedCamera camera;
    camera.eye = {12.5f, -19.0f, 2.2f};
    camera.view = Matrix4f::LookAtRH(camera.eye, camera.eye + camera.forward, camera.up);
    camera.proj = Matrix4f::PerspectiveFovRH(camera.fovRadians, 16.0f / 9, camera.nearPlane, camera.farPlane);
    camera.viewProj = camera.view * camera.proj;
    return camera;
}

void CheckFit(ExtractedCamera cam, const Vector3f& sun, unsigned count, unsigned tile)
{
    ShadowCascadeSet set;
    Check(FitShadowCascades(cam, sun, 300, count, tile, set), "valid frustum rejected");
    Check(set.count == count && set.tileSize == tile, "quality parameters");
    const float expected[] = {19.09f, 40.41f, 81.82f, 300.0f};
    for (unsigned i = 0; i < set.count; ++i)
    {
        const auto& c = set.levels[i];
        Check(c.start < c.blendStart && c.blendStart < c.end, "monotonic split/transition");
        if (count == 4) Check(std::abs(c.end - expected[i]) < 0.02f, "practical split");
        Check(c.texelWorldSize > 0 && c.depthSpan > 0, "invalid world texel/span");
        const auto z0 = i > 0 ? set.levels[i-1].blendStart : cam.nearPlane;
        for (float d : {z0, c.end})
            for (float sx : {-1.f, 1.f})
                for (float sy : {-1.f, 1.f})
                {
                    const float w = cam.proj._44 - d * cam.proj._34;
                    const auto corner = cam.eye + cam.forward*d +
                        cam.right*((sx*w+d*cam.proj._31-cam.proj._41)/cam.proj._11) +
                        cam.up*((sy*w+d*cam.proj._32-cam.proj._42)/cam.proj._22);
                    const auto clip = corner * c.worldToClip;
                    const float limit = 1.0f - 6.0f / float(tile);
                    Check(std::abs(clip.x) <= limit && std::abs(clip.y) <= limit &&
                        clip.z > 0 && clip.z < 1, "receiver clipped or PCF guard missing");
                    const auto blocker = corner + sun * 24.0f;
                    Check(c.casterBounds.IsInside(blocker), "BVH query lost offscreen caster");
                    Check(ShadowCascadeIntersects(c, AABB(blocker, blocker)), "offscreen caster culled");
                    Check((blocker * c.worldToClip).z < clip.z, "depth must decrease toward sun");
                }
        const Vector3f outside(1e6f, 1e6f, 1e6f);
        Check(!ShadowCascadeIntersects(c, AABB(outside, outside)), "disjoint box accepted");
        Check(ShadowCascadeIntersects(c, AABB()), "missing external bounds must be conservative");
    }
}

void Stability()
{
    auto cam = Camera();
    cam.eye = Vector3f::ZERO;
    ShadowCascadeSet initial, shifted;
    Check(FitShadowCascades(cam, Vector3f::UNIT_Z, 300, 4, 2048, initial), "zenith");
    cam.eye.x += initial.levels[0].texelWorldSize * 0.2f;
    Check(FitShadowCascades(cam, Vector3f::UNIT_Z, 300, 4, 2048, shifted), "camera shift");
    for (unsigned i = 0; i < initial.count; ++i)
        Check(shifted.levels[i].worldToClip._41 == initial.levels[i].worldToClip._41 &&
              shifted.levels[i].texelWorldSize == initial.levels[i].texelWorldSize, "subtexel swimming");
    Check(FitShadowCascades(cam, Vector3f(0.0001f, 0, 1), 300, 4, 2048, shifted), "near zenith");
    Check(std::abs(shifted.levels[0].worldToClip._11 - initial.levels[0].worldToClip._11) < 1e-5f,
        "basis discontinuity at zenith");
}
} // namespace

int main()
{
    auto camera = Camera();
    CheckFit(camera, Vector3f::UNIT_Z, 4, 2048);
    CheckFit(camera, {0, -0.9848078f, 0.1736482f}, 2, 1024);
    camera.proj._31 = 0.13f;
    CheckFit(camera, {0.6f, 0.0f, 0.8f}, 4, 2048);
    camera.proj = Matrix4f::OrthoRH(21, 15, camera.nearPlane, camera.farPlane);
    CheckFit(camera, Vector3f::UNIT_Y, 4, 2048);
    Stability();
    RegisterDirectionalShadowCVars();
    DirectionalShadowPass single(4096);
    Check(single.GetMapSize() == 4096 && ShadowCascadeTileSize(1) == 1024 && ShadowCascadeTileSize(2) == 2048,
        "desktop shadow sizes");
    Check(ShadowPcfSamples(0) == 25 && ShadowPcfSamples(2) == 9 && ShadowPcfSamples(4) == 25, "desktop PCF");
    auto& vars = GetCommandSystem();
    vars.SetCVarText("r.Shadow.Directional.MaxSize","1025",CVarSource::Code);
    Check(single.GetMapSize() == 1025 && ShadowCascadeTileSize(1) == 512 && ShadowCascadeTileSize(2) == 512,
        "runtime hard limit covers single maps and the entire atlas");
    for (unsigned taps : {1u,4u,9u,25u})
    {
        vars.SetCVarText("r.Shadow.Directional.PcfSamples",std::to_string(taps),CVarSource::Code);
        Check(ShadowPcfSamples(0)==taps && ShadowPcfSamples(2)==taps && ShadowPcfSamples(4)==taps, "PCF override");
    }
    Check(vars.ValidateCVarText("r.Shadow.Directional.PcfSamples","5")==CVarSetResult::InvalidValue,
        "invalid PCF count accepted");
    CheckFit(Camera(), Vector3f::UNIT_Z, 2, ShadowCascadeTileSize(1));
    ShadowCascadeSet set;
    Check(!FitShadowCascades(camera, Vector3f::ZERO, 300, 4, 2048, set), "zero direction");
    Check(!FitShadowCascades(camera, Vector3f::UNIT_Z, camera.nearPlane, 4, 2048, set), "empty interval");
    Check(!FitShadowCascades(camera, Vector3f::UNIT_Z, 300, 3, 2048, set), "unsupported count");
    Check(!FitShadowCascades(camera, Vector3f::UNIT_Z, 300, 4, 4, set), "insufficient PCF guard");
    camera.farPlane = std::numeric_limits<float>::quiet_NaN();
    Check(!FitShadowCascades(camera, Vector3f::UNIT_Z, 300, 4, 2048, set), "non-finite far plane");
    RenderVisualizationMode mode{};
    Check(ParseRenderVisualizationMode("csm-level", mode) && mode == RenderVisualizationMode::CsmLevel, "level visualization");
    Check(ParseRenderVisualizationMode("csm-blend", mode) && mode == RenderVisualizationMode::CsmBlend, "blend visualization");
    if (!failures) std::cout << "CSM CPU tests passed\n";
    return failures ? 1 : 0;
}
