#include "FbxPreviewSession.h"
#include "FbxPreview.h"

#include "Core/Application.h"
#include "Core/CVarConfig.h"
#include "DX11/DX11Internal.h"
#include "DX11/DirectionalShadowDX11.h"
#include "DX11/FrameReadbackDX11.h"
#include "DX11/ShaderProgramDX11.h"
#include "DX11/SkinningPassDX11.h"
#include "PlatformWin.h"
#include "Render/DiffuseSphericalHarmonics.h"
#include "Render/PostProcess.h"
#include "Resource/FileSystem.h"
#include "Shader/Shader.h"

#include <d3dcompiler.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <thread>

namespace
{

class TestApp : public Aurora::Application
{
public:
    TestApp() : Application("FBXViewerSwitchTest") {}
    bool OnInitApp() override { return true; }
};

bool CheckViewportControls()
{
    using namespace Aurora;
    using namespace FbxViewer;
    const auto equal = [](const Vector3f& a, const Vector3f& b) { return (a - b).LengthSQ() < 1e-8f; };
    PreviewShaders settings;
    if (!settings.ShadowsEnabled(true) || settings.ShadowsEnabled(false))
        return false;
    settings.shadows = false;
    if (settings.ShadowsEnabled(true))
        return false;
    settings.shadows = true;
    if (!settings.ShadowsEnabled(false))
        return false;

    PreviewSession session;
    auto& orbit = session.orbit;
    const auto drag = [&](PreviewDrag mode, float x, float y)
    {
        ApplyPreviewDrag(mode, x, y, 1.0f, Mathf::PI / 3.0f, 1000, 600,
            orbit, session.modelRotation, settings.lightDirection);
    };
    session.AlignView(PreviewAxis::Front);
    const auto initialLight = settings.lightDirection;
    drag(PreviewDrag::Model, 32, 0);
    auto world = PreviewModelMatrix(session.modelRotation);
    if ((-Vector3f::UNIT_Y * world).x <= 0 || settings.lightDirection != initialLight ||
        orbit.axis != PreviewAxis::Front || !equal(orbit.target, Vector3f::ZERO))
        return false;

    drag(PreviewDrag::Light, 12, 27);
    const auto afterLight = settings.lightDirection;
    if (afterLight == initialLight || orbit.axis != PreviewAxis::Front ||
        !equal(-Vector3f::UNIT_Y * PreviewModelMatrix(session.modelRotation), -Vector3f::UNIT_Y * world))
        return false;

    drag(PreviewDrag::Pan, 50, 25);
    if (orbit.target.x >= 0 || orbit.target.z <= 0 || orbit.target.y != 0 ||
        !equal(orbit.Eye(2.0f) - orbit.target, -Vector3f::UNIT_Y * 2) ||
        !equal(-Vector3f::UNIT_Y * PreviewModelMatrix(session.modelRotation), -Vector3f::UNIT_Y * world))
        return false;
    const auto panned = orbit.target;
    drag(PreviewDrag::Camera, 28, -40);
    if (orbit.axis || equal(orbit.Axes().back, -Vector3f::UNIT_Y) || !equal(panned, orbit.target) ||
        settings.lightDirection != afterLight ||
        !equal(-Vector3f::UNIT_Y * PreviewModelMatrix(session.modelRotation), -Vector3f::UNIT_Y * world))
        return false;
    orbit.ZoomBy(1);
    const auto zoom = orbit.zoom;
    if (zoom >= 1.0f || !equal(orbit.target, panned))
        return false;

    const std::pair<PreviewAxis, Vector3f> axes[] = {
        {PreviewAxis::Front, -Vector3f::UNIT_Y}, {PreviewAxis::Back, Vector3f::UNIT_Y},
        {PreviewAxis::Top, Vector3f::UNIT_Z}, {PreviewAxis::Bottom, -Vector3f::UNIT_Z},
        {PreviewAxis::Left, -Vector3f::UNIT_X}, {PreviewAxis::Right, Vector3f::UNIT_X}
    };
    for (const auto& [axis, back] : axes)
    {
        session.AlignView(axis);
        const auto basis = orbit.Axes();
        if (orbit.zoom != zoom || !equal(orbit.target, Vector3f::ZERO) || !equal(orbit.Eye(1), back) ||
            !equal(Vector3f::UNIT_X * PreviewModelMatrix(session.modelRotation), Vector3f::UNIT_X) ||
            !equal(Vector3f::Cross(basis.up, basis.back), basis.right) || settings.lightDirection != afterLight)
            return false;
        if (axis == PreviewAxis::Top || axis == PreviewAxis::Bottom)
        {
            const float sign = axis == PreviewAxis::Top ? 1.0f : -1.0f;
            if (!equal(basis.up, Vector3f::UNIT_Y * sign))
                return false;
            drag(PreviewDrag::Camera, 20, -sign * 25);
            if (orbit.axis || equal(orbit.Axes().back, back) ||
                std::abs(Vector3f::Dot(orbit.Axes().back, orbit.Axes().up)) > 1e-4f)
                return false;
        }
    }
    drag(PreviewDrag::Pan, -20, 40);
    orbit.Fit();
    if (!equal(orbit.target, Vector3f::ZERO) || orbit.zoom != 1.0f || orbit.axis != PreviewAxis::Right)
        return false;

    const auto rotated = TransformPreviewBounds({{1, -1, -2}, {4, 2, 3}}, Matrix4f::RotateZ(Mathf::HALF_PI));
    if (!equal(rotated.vMin, {-2, 1, -2}) || !equal(rotated.vMax, {1, 4, 3}))
        return false;
    const auto clip = PreviewClipPlanes({{-1, -1, -10}, {1, 1, -0.4f}}, Matrix4f::IDENTITY, 2.2f);
    return clip.x > 0 && clip.x < 0.4f && clip.y > 10.0f;
}

bool CheckDiffuseShProjection()
{
    using namespace Aurora;
    constexpr unsigned edge = 64;
    constexpr double pi = 3.14159265358979323846;
    constexpr float y00 = 0.282094791774f;
    constexpr float y1 = 0.488602511903f;
    constexpr float y20 = 0.315391565253f;
    const Vector3f constant(2.0f, 1.0f, 0.5f);
    const Vector3f linear(0.2f, -0.3f, 0.125f);
    constexpr float quadratic = 0.1f;
    DiffuseShProjection flat, directional;
    double totalSolidAngle = 0.0;
    for (unsigned y = 0; y < edge; ++y)
    {
        for (unsigned x = 0; x < edge; ++x)
        {
            const float u = 2.0f * (x + 0.5f) / edge - 1.0f;
            const float v = 2.0f * (y + 0.5f) / edge - 1.0f;
            const double solidAngle = DiffuseShProjection::CubeTexelSolidAngle(x, y, edge);
            Vector3f directions[] = {{1, u, v}, {-1, u, v}, {u, 1, v}, {u, -1, v}, {u, v, 1}, {u, v, -1}};
            for (auto& direction : directions)
            {
                direction.Normalize();
                auto light = constant + Vector3f(linear.x * direction.x, linear.y * direction.y, linear.z * direction.z);
                light.x += quadratic * (3.0f * direction.z * direction.z - 1.0f);
                flat.AddSample(direction, constant, solidAngle);
                directional.AddSample(direction, light, solidAngle);
                totalSolidAngle += solidAngle;
            }
        }
    }
    if (std::abs(totalSolidAngle - 4.0 * pi) > 1e-8 ||
        DiffuseShProjection::CubeTexelSolidAngle(0, 0, edge) >=
            DiffuseShProjection::CubeTexelSolidAngle(edge / 2, edge / 2, edge))
        return false;

    const auto flatCoefficients = flat.ConvolveLambert();
    const auto directionalCoefficients = directional.ConvolveLambert();
    using Coefficients = DiffuseShProjection::Coefficients;
    const Coefficients expected{
        constant / y00, {0, linear.y * (2.0f / 3.0f) / y1, 0}, {0, 0, linear.z * (2.0f / 3.0f) / y1},
        {linear.x * (2.0f / 3.0f) / y1, 0, 0}, Vector3f::ZERO, Vector3f::ZERO,
        {quadratic * 0.25f / y20, 0, 0}, Vector3f::ZERO, Vector3f::ZERO
    };
    const auto matches = [](const Vector3f& a, const Vector3f& b) { return (a - b).Length() < 2e-4f; };
    if (!matches(flatCoefficients[0] * y00, constant))
        return false;
    for (size_t i = 1; i < flatCoefficients.size(); ++i)
        if (!matches(flatCoefficients[i], Vector3f::ZERO))
            return false;
    return std::equal(directionalCoefficients.begin(), directionalCoefficients.end(), expected.begin(), matches);
}

bool CheckShadowProjection(unsigned size = Aurora::DirectionalShadowPassDX11::MapSize)
{
    using namespace Aurora;
    const AABB box({-7, 2, -14}, {-3, 9, -6});
    const AABB flat({-2, 1, 3}, {2, 3, 3});
    const auto clipLimit = 1.0f - 4.0f / size + 0.0001f;
    Matrix4f projection;
    for (const auto& bounds : {box, flat})
    {
        for (const auto& light : {Vector3f::UNIT_Z, -Vector3f::UNIT_Z, Vector3f::UNIT_Y, Vector3f(1, 2, 3)})
        {
            if (!FitDirectionalShadow(bounds, light, size, projection))
                return false;
            std::vector<Vector3f> corners;
            bounds.GetVertexPos(corners);
            for (const auto& corner : corners)
            {
                const auto clip = corner * projection;
                if (std::abs(clip.x) > clipLimit || std::abs(clip.y) > clipLimit || clip.z <= 0 || clip.z >= 1)
                    return false;
            }
        }
    }
    const auto center = (box.vMin + box.vMax) * 0.5f;
    if (!FitDirectionalShadow(box, Vector3f::UNIT_Z, size, projection) ||
        ((center + Vector3f::UNIT_Z) * projection).z >= ((center - Vector3f::UNIT_Z) * projection).z)
        return false;
    const float infinity = std::numeric_limits<float>::infinity();
    return !FitDirectionalShadow({}, Vector3f::UNIT_Z, size, projection) &&
        !FitDirectionalShadow(box, Vector3f::ZERO, size, projection) &&
        !FitDirectionalShadow(box, {0, 0, infinity}, size, projection) &&
        !FitDirectionalShadow(box, Vector3f::UNIT_Z, 4, projection);
}

bool ReadShadowDepth(const Aurora::Texture& texture, std::vector<float>& texels)
{
    using namespace Aurora;
    if (!GRenderDevice)
        return false;
    const auto& shape = texture.GetDesc();
    texels.resize(static_cast<size_t>(shape.nWidth) * shape.nHeight);
    return GRenderDevice->ReadTexture2D(texture, texels.data(), texels.size() * sizeof(float));
}

bool ReadShadowMask(const Aurora::Texture& texture, std::vector<uint8_t>& mask)
{
    std::vector<float> texels;
    if (!ReadShadowDepth(texture, texels))
        return false;
    mask.resize(texels.size());
    for (size_t i = 0; i < texels.size(); ++i)
        mask[i] = texels[i] < 1.0f ? 1 : 0;
    return std::find(mask.begin(), mask.end(), 1) != mask.end();
}

bool HasShaderDebugInfo(const std::vector<uint8_t>& bytecode)
{
    for (const auto part : {D3D_BLOB_DEBUG_INFO, D3D_BLOB_PDB})
    {
        Microsoft::WRL::ComPtr<ID3DBlob> debug;
        if (SUCCEEDED(D3DGetBlobPart(bytecode.data(), bytecode.size(), part, 0, debug.GetAddressOf())) &&
            debug && debug->GetBufferSize() != 0)
            return true;
    }
    return false;
}

bool CheckConfiguredRendering(const std::filesystem::path& modelPath, const std::filesystem::path& shaderRoot,
    const std::filesystem::path& packPath)
{
    using namespace Aurora;
    auto& cvars = GetCommandSystem();
    if (!GetDX11Device() || (GetDX11Device()->GetCreationFlags() & D3D11_CREATE_DEVICE_DEBUG) != 0)
    {
        std::cerr << "DX11 device was not created with the configured debug layer setting\n";
        return false;
    }

    std::string error;
    ShaderAssetsDX11 debugSources;
    const auto caster = debugSources.OpenSources(shaderRoot, error) ?
        debugSources.Load(DirectionalShadowPassDX11::CasterShaderId, error) : nullptr;
    if (!caster || !HasShaderDebugInfo(caster->vertex.bytecode))
    {
        std::cerr << "configured source shader has no debug information: " << error << '\n';
        return false;
    }
    ShaderAssetsDX11 publishedSources;
    const auto publishedCaster = PublishShaderPackDX11(shaderRoot, packPath, error) &&
        publishedSources.OpenPack(packPath, error) ?
        publishedSources.Load(DirectionalShadowPassDX11::CasterShaderId, error) : nullptr;
    if (!publishedCaster || HasShaderDebugInfo(publishedCaster->vertex.bytecode))
    {
        std::cerr << "shader pack publication was affected by the runtime debug CVar: " << error << '\n';
        return false;
    }
    if (cvars.SetCVarText("r.D3D11.ShaderDebugInfo", "off", CVarSource::ConfigFile) != CVarSetResult::Applied)
        return false;
    ShaderAssetsDX11 plainSources;
    const auto plainCaster = plainSources.OpenSources(shaderRoot, error) ?
        plainSources.Load(DirectionalShadowPassDX11::CasterShaderId, error) : nullptr;
    if (!plainCaster || HasShaderDebugInfo(plainCaster->vertex.bytecode) ||
        publishedCaster->vertex.bytecode != plainCaster->vertex.bytecode ||
        debugSources.Load(DirectionalShadowPassDX11::CasterShaderId, error) != caster)
    {
        std::cerr << "debug-off source or the already opened debug shader library was incorrect: " << error << '\n';
        return false;
    }

    FbxViewer::PreviewSession session;
    if (!session.OpenModel(modelPath, error))
    {
        std::cerr << "CVar test model could not open: " << error << '\n';
        return false;
    }
    const auto& model = *session.Model();
    const ShadowCasterDraw draw{RenderOperator(model.Geometry(), RenderOperator::PT_TRIANGLELIST,
        0, 0, static_cast<int32>(model.scene.indices.size()), &session.VertexFactory())};
    const Vector3f light(0.5f, -0.7f, 1.0f);
    const auto capture = [&](DirectionalShadowPassDX11& pass, std::vector<float>& texels)
    {
        const auto frame = pass.Render(caster, model.displayBounds, light, &draw, 1, error);
        return frame && frame.depth->GetDesc().nWidth == 2048 && frame.depth->GetDesc().nHeight == 2048 &&
            ReadShadowDepth(*frame.depth, texels);
    };

    DirectionalShadowPassDX11 configured;
    std::vector<float> baseline, constantChanged, slopeChanged;
    if (!CheckShadowProjection(2048) || !capture(configured, baseline) ||
        cvars.SetCVarText("r.Shadow.Directional.DepthBias", "200000", CVarSource::ConfigFile) != CVarSetResult::Applied)
    {
        std::cerr << "2048 shadow texture or projection check failed: " << error << '\n';
        return false;
    }
    DirectionalShadowPassDX11 constantBias;
    if (!capture(constantBias, constantChanged) || constantChanged == baseline ||
        cvars.SetCVarText("r.Shadow.Directional.DepthBias", "2", CVarSource::ConfigFile) != CVarSetResult::Applied ||
        cvars.SetCVarText("r.Shadow.Directional.SlopeScaledDepthBias", "11", CVarSource::ConfigFile) != CVarSetResult::Applied)
    {
        std::cerr << "constant depth bias did not change the shadow depth: " << error << '\n';
        return false;
    }
    DirectionalShadowPassDX11 slopeBias;
    if (!capture(slopeBias, slopeChanged) || slopeChanged == baseline)
    {
        std::cerr << "slope-scaled bias did not change the shadow depth: " << error << '\n';
        return false;
    }
    if (!capture(configured, constantChanged) || constantChanged != baseline)
    {
        std::cerr << "existing shadow pass did not retain its startup parameters: " << error << '\n';
        return false;
    }
    return true;
}

bool CheckShadowFrames(Aurora::DirectionalShadowPassDX11& pass,
    const std::shared_ptr<const Aurora::ShaderAssetDX11>& shader,
    const std::shared_ptr<const Aurora::ShaderAssetDX11>& receiverShader, const std::filesystem::path& modelPath)
{
    using namespace Aurora;
    FbxViewer::PreviewSession session;
    std::string error;
    if (!session.OpenModel(modelPath, error))
        return false;
    const auto& model = *session.Model();
    ShadowCasterDraw draw{RenderOperator(model.Geometry(), RenderOperator::PT_TRIANGLELIST,
        0, 0, static_cast<int32>(model.scene.indices.size()), &session.VertexFactory())};
    auto& device = *GRenderDevice;
    uint width = 0, height = 0;
    device.GetFrameBufferSize(width, height);
    if (width < 128 || height < 128 || !device.SetRasterizerState({true, CullMode::Front, FillMode::WireFrame}))
        return false;
    if (!device.SetDepthStencilState(DepthStencilDesc{}, 3))
        return false;
    device.SetViewport(13, 17, width - 26, height - 34);
    const auto render = [&]()
    {
        const auto before = device.CaptureOutputState();
        auto frame = pass.Render(shader, model.displayBounds, {0.5f, -0.7f, 1.0f}, &draw, 1, error);
        if (!(before == device.CaptureOutputState()))
            return DirectionalShadowFrameDX11{};
        return frame;
    };
    ShaderProgramDX11 receiver;
    if (!receiver.Create(receiverShader, error))
        return false;
    using Scope = ShaderScopeDX11;
    auto view = receiver.MakeParameters(Scope::View);
    auto material = receiver.MakeParameters(Scope::Material);
    auto object = receiver.MakeParameters(Scope::Draw);
    DirectionalShadowReceiverDX11 binding;
    binding.Find(receiver);
    if (!binding || !view.Set(receiver.Find(Scope::View, "LightDirection"), Vector3f(0.5f, -0.7f, 1.0f)) ||
        !view.Set(receiver.Find(Scope::View, "LightColor"), Vector3f(1, 1, 1)) ||
        !view.Set(receiver.Find(Scope::View, "LightIntensity"), 1.0f) ||
        !object.Set(receiver.Find(Scope::Draw, "World"), Matrix4f::IDENTITY) ||
        !object.Set(receiver.Find(Scope::Draw, "NormalTransform"), Matrix4f::IDENTITY))
        return false;
    const auto capture = [&](const Vector3f& camera, DirectionalShadowFrameDX11& shadow, Dx11Frame& image)
    {
        auto cameraView = Matrix4f::LookAtRH(camera);
        const auto cameraProjection = Matrix4f::PerspectiveFovRH(0.8f, float(width - 26) / (height - 34), 0.1f, 10.0f);
        if (!view.Set(receiver.Find(Scope::View, "ViewProjection"), cameraView * cameraProjection))
            return false;
        shadow = render();
        if (!shadow || !binding.Apply(view, material, shadow))
            return false;
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, Color::BLACK);
        return receiver.Draw(draw.draw, view, material, object) && ReadDx11Frame(image);
    };
    DirectionalShadowFrameDX11 first, orbited;
    Dx11Frame firstView, secondView;
    std::vector<uint8_t> mask, sameMask, movedMask;
    if (!capture({2, -2, 2}, first, firstView) || !ReadShadowMask(*first.depth, mask) ||
        !capture({-2, -2, 2}, orbited, secondView) || firstView.rgba == secondView.rgba ||
        !ReadShadowMask(*orbited.depth, sameMask) || sameMask != mask ||
        std::memcmp(first.worldToClip.Ptr(), orbited.worldToClip.Ptr(), sizeof(first.worldToClip.m)) != 0 ||
        !device.ResizeFrameBuffer(width - 32, height - 32))
        return false;
    const auto resized = render();
    const bool reused = resized && resized.depth == first.depth &&
        std::memcmp(resized.worldToClip.Ptr(), first.worldToClip.Ptr(), sizeof(first.worldToClip.m)) == 0 &&
        ReadShadowMask(*resized.depth, sameMask) && sameMask == mask;
    draw.world = Matrix4f::Translate({0.15f, 0, 0});
    const auto moved = render();
    return device.ResizeFrameBuffer(width, height) && reused && moved &&
        ReadShadowMask(*moved.depth, movedMask) && movedMask != mask &&
        !pass.Render(shader, model.displayBounds, Vector3f::ZERO, &draw, 1, error) && error.empty() &&
        !pass.Render(shader, model.displayBounds, Vector3f::UNIT_Z, nullptr, 0, error) && error.empty() &&
        !pass.Render({}, model.displayBounds, Vector3f::UNIT_Z, &draw, 1, error) && !error.empty();
}

bool CheckLocalFile(const std::filesystem::path& path)
{
    using Aurora::FileSystem;
    auto file = FileSystem::OpenLocalFile(path);
    if (!file || file->Size() == 0)
        return false;
    std::array<uint8_t, 2> bytes{};
    file->Seek(file->Size() - 1);
    if (file->Read(bytes.data(), static_cast<int>(bytes.size())))
        return false;
    file->Seek(file->Size() - 1);
    if (!file->Read(bytes.data(), 1))
        return false;
    try
    {
        FileSystem::ReadLocalBytes(path, file->Size() - 1);
        return false;
    }
    catch (const std::runtime_error&)
    {
        return true;
    }
}

bool CheckMaskedShadow(Aurora::DirectionalShadowPassDX11& pass,
    const std::shared_ptr<const Aurora::ShaderAssetDX11>& shader, const std::filesystem::path& modelPath)
{
    using namespace Aurora;
    FbxViewer::PreviewSession session;
    std::string error;
    if (!session.OpenModel(modelPath, error))
        return false;
    const auto& model = *session.Model();
    const auto& range = model.scene.ranges.front();
    Texture::Desc desc{};
    desc.nWidth = 16;
    desc.nHeight = desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_R16F;
    std::array<std::uint16_t, 16> texels;
    texels.fill(0x3400); // Opacity 0.25 to the left of U=0.75.
    std::fill(texels.begin() + 12, texels.end(), std::uint16_t{0x3c00});
    const auto opacity = GRenderDevice->CreateTexture2D(desc, {texels.data(), sizeof(texels), sizeof(texels)});
    if (!opacity)
        return false;
    const auto capture = [&](float cutoff, std::vector<uint8_t>& pixels)
    {
        ShadowCasterDraw caster{RenderOperator(model.Geometry(), RenderOperator::PT_TRIANGLELIST,
            0, static_cast<uint>(range.firstIndex), static_cast<int32>(range.indexCount), &session.VertexFactory())};
        caster.opacity = opacity.get();
        caster.cutoff = cutoff;
        const auto frame = pass.Render(shader, model.displayBounds, {0.5f, -0.7f, 1.0f}, &caster, 1, error);
        return frame && ReadShadowMask(*frame.depth, pixels);
    };
    std::vector<uint8_t> full, masked, checkerUv1;
    return capture(0.2f, full) && capture(0.5f, masked) &&
        std::count(masked.begin(), masked.end(), 1) < std::count(full.begin(), full.end(), 1) &&
        session.SetCheckerUv(range.node, 1, error) && capture(0.5f, checkerUv1) && checkerUv1 == masked;
}

bool CheckTextureRouteSwitch(const std::filesystem::path& firstModel, const std::filesystem::path& secondModel,
    const std::filesystem::path& brightPreset, const std::filesystem::path& dimPreset)
{
    using namespace FbxViewer;
    PreviewSession session;
    std::string error;
    const auto waitForRoutes = [&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do
        {
            session.UpdateTextureRoutes();
            if (!session.RoutingInProgress())
                return session.RouteError().empty();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    if (!session.OpenModel(firstModel, error) || !session.LoadRoutePreset(brightPreset, error) || !waitForRoutes())
        return false;
    const auto& first = *session.Model();
    const auto* geometry = first.Geometry();
    if (first.routedDraws.empty() || !first.scene.ranges.front().materialSlot)
        return false;
    const auto bright = first.routedDraws.front().images[RouteEmissive];
    const auto base = first.routedDraws.front().images[RouteBase];
    const auto& range = first.scene.ranges.front();
    const RouteSlot slot{range.node, *range.materialSlot};
    if (!session.LoadRoutePreset(dimPreset, error) || !waitForRoutes())
        return false;
    const auto dim = first.routedDraws.front().images[RouteEmissive];
    if (dim == bright || first.routedDraws.front().images[RouteBase] != base || first.Geometry() != geometry)
        return false;
    session.SelectRoutePreset(1);
    if (!waitForRoutes() || first.routedDraws.front().images[RouteEmissive] != bright)
        return false;
    auto values = session.RouteValues(slot);
    if (values.size() != 1)
        return false;
    values.front().components[0] = 2.0f;
    session.SetRouteValues(slot, std::move(values));
    if (!waitForRoutes() || first.routedDraws.front().images[RouteEmissive] == bright ||
        first.routedDraws.front().images[RouteBase] != base || first.Geometry() != geometry)
        return false;

    session.ResetRouteValues(slot);
    session.UpdateTextureRoutes();
    session.SelectRoutePreset(2);
    if (!waitForRoutes() || first.routedDraws.front().images[RouteEmissive] != dim)
        return false;
    session.SelectRoutePreset(0);
    session.UpdateTextureRoutes();
    if (!session.OpenModel(secondModel, error) || !waitForRoutes())
        return false;
    const auto& second = *session.Model();
    return second.path == secondModel && second.routedDraws.size() == second.scene.ranges.size();
}

bool CheckSkeletalRuntime()
{
    using namespace Aurora;
    using namespace Aurora::Animation;
    std::string error;
    if (Skeleton::Create({{0, "invalid", {}}}, error))
        return false;
    LocalTransform root, child;
    root.scale = {2.0f, 3.0f, 1.0f};
    root.rotation = Quaternionf(Vector3f{0.0f, 0.0f, 1.0f}, Math<float>::HALF_PI);
    child.translation = {1.0f, 0.0f, 0.0f};
    const std::vector<Joint> joints{{-1, "root", root}, {0, "child", child}};
    const auto skeleton = Skeleton::Create(joints, error);
    const auto other = Skeleton::Create(joints, error);
    std::vector<JointTrack> tracks(2);
    tracks[0].translations = {{0.0, {1, 0, 0}}, {2.0, {5, 0, 0}}};
    tracks[0].rotations = {{0.0, root.rotation}, {2.0, -root.rotation}};
    const auto clip = AnimationClip::Create(skeleton, 2.0, tracks, error);
    tracks[0].translations[1].seconds = 0.0;
    if (!clip || AnimationClip::Create(skeleton, 2.0, tracks, error))
        return false;
    tracks[0].translations.clear();
    tracks[0].rotations = {{0.0, {0, 0, 0, 0}}};
    if (AnimationClip::Create(skeleton, 2.0, tracks, error))
        return false;
    const auto still = AnimationClip::Create(skeleton, 0.0, std::vector<JointTrack>(2), error);
    const auto binding = SkinBinding::Create(skeleton,
        {{1, Matrix4f::IDENTITY}, {0, Matrix4f::IDENTITY}}, error);
    if (!binding || SkinBinding::Create(skeleton, {{2, Matrix4f::IDENTITY}}, error))
        return false;
    AnimationPlayer once, loop;
    std::vector<Matrix4f> palette;
    if (!once.Play(clip, PlaybackMode::Once) || !loop.Play(clip, PlaybackMode::Loop) ||
        !once.Update(1.0) || once.Update(-1.0) || !loop.Update(10.5) ||
        once.Time() != 1.0 || loop.Time() != 0.5 ||
        BuildSkinMatrices(*binding, *other, once.JointMatrices(), palette) ||
        !BuildSkinMatrices(*binding, *skeleton, once.JointMatrices(), palette))
        return false;
    if (std::abs(palette[0]._41 - 3.0f) > 1e-5f || std::abs(palette[0]._42 - 2.0f) > 1e-5f ||
        std::abs(palette[1]._42) > 1e-5f || !once.Update(20.0) || once.Time() != 2.0 ||
        !once.Finished() || !loop.Update(1.5) || loop.Time() != 0.0)
        return false;
    if (!once.Seek(0.5) || once.Finished() || once.LocalPose()[0].translation.x != 2.0f ||
        once.Seek(std::numeric_limits<double>::quiet_NaN()) || once.Time() != 0.5 ||
        !once.Seek(-1.0) || once.Time() != 0.0 || !once.Seek(3.0) || once.Time() != 2.0 || !once.Finished() ||
        !loop.Seek(3.0) || loop.Time() != 2.0 || loop.Finished() || !loop.Update(0.25) || loop.Time() != 0.25)
        return false;
    return once.Play(still, PlaybackMode::Once) && once.Finished() &&
        loop.Play(still, PlaybackMode::Loop) && loop.Update(1.0e30) && loop.Time() == 0.0;
}

bool CheckComputeSkinningMath(Aurora::SkinningPassDX11& pass,
    const std::shared_ptr<const Aurora::ShaderAssetDX11>& shader)
{
    using namespace Aurora;
    CVertexFactory factory;
    factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TANGENT, 0});
    factory.mStride = 10 * sizeof(float);

    struct TestVertex
    {
        float pos[3];
        float normal[3];
        float tangent[4];
    };
    static_assert(sizeof(TestVertex) == 10 * sizeof(float));

    CGeometry geometry(3, 1);
    const float bindPos[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    const float bindNorm[] = {0, 0, 1, 0, 0, 1, 0, 0, 1};
    const float bindTan[] = {1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1};
    const uint32 indices[] = {0, 1, 2};
    std::memcpy(geometry.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), bindPos, sizeof(bindPos));
    std::memcpy(geometry.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3), bindNorm, sizeof(bindNorm));
    std::memcpy(geometry.AddStream(Vertex::USAGE_TANGENT, Vertex::TYPE_FLOAT4), bindTan, sizeof(bindTan));
    std::memcpy(geometry.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), indices, sizeof(indices));

    // Exercise multi-weight blending, non-uniform scale, and mirror/rotation on position, normal, and tangent.
    std::vector<SkinWeightInput> weights{
        {0, 0.25f}, {1, 0.75f},
        {0, 1.0f},
        {1, 1.0f},
    };
    std::vector<SkinVertexInput> inputs(3);
    inputs[0] = {{0, 0, 0}, 0, {0, 0, 1}, 0, {1, 0, 0}, 2, {0, 1, 0}, 1};
    inputs[1] = {{1, 0, 0}, 1, {0, 0, 1}, 2, {1, 0, 0}, 1, {0, 1, 0}, 1};
    inputs[2] = {{0, 1, 0}, 2, {0, 0, 1}, 3, {1, 0, 0}, 1, {0, 1, 0}, 1};

    std::string error;
    auto skinned = SkinnedGeometry::Create(&geometry, &factory, inputs, weights, 2, error);
    if (!skinned)
    {
        std::cerr << "error: compute skinning math geometry creation failed: " << error << '\n';
        return false;
    }

    Matrix4f bone0 = Matrix4f::IDENTITY;
    bone0._11 = 2.0f;
    bone0._22 = 1.0f;
    bone0._33 = 0.5f;
    bone0._41 = 1.0f;
    bone0._42 = -2.0f;
    bone0._43 = 3.0f;

    Matrix4f bone1 = Matrix4f::RotateZ(Mathf::HALF_PI);
    bone1._12 *= -1.0f; // Mirrored + rotated linear transform to verify cofactor detSign and tangent handedness.
    bone1._41 = -3.0f;
    bone1._42 = 4.0f;
    bone1._43 = 1.0f;

    const std::vector<Matrix4f> bones{bone0, bone1};
    constexpr float invRadius = 0.5f;
    if (!pass.Execute(shader, *skinned, bones, invRadius, error))
    {
        std::cerr << "error: compute skinning math pass failed: " << error << '\n';
        return false;
    }

    std::vector<TestVertex> output(3);
    if (!GRenderDevice->ReadBuffer(*skinned->GeometryBuffer()->GetVertexBuffer(),
        output.data(), output.size() * sizeof(TestVertex)))
    {
        std::cerr << "error: compute skinning math readback failed\n";
        return false;
    }

    // Vertex 1 (weight 1.0 on bone0): pos = (1*2+1, -2, 3)*0.5 = (1.5, -1, 1.5), normal = (0,0,1), tangent = (1,0,0,1).
    if (std::abs(output[1].pos[0] - 1.5f) > 1e-5f || std::abs(output[1].pos[1] - (-1.0f)) > 1e-5f ||
        std::abs(output[1].pos[2] - 1.5f) > 1e-5f || std::abs(output[1].normal[2] - 1.0f) > 1e-5f ||
        std::abs(output[1].tangent[0] - 1.0f) > 1e-5f || std::abs(output[1].tangent[3] - 1.0f) > 1e-5f)
    {
        std::cerr << "error: compute skinning math failed for non-uniform scale bone\n";
        return false;
    }

    // Vertex 2 (weight 1.0 on bone1, negative determinant): normal stays +Z, tangent points -Y, handedness flips to -1.
    if (std::abs(output[2].pos[0] - (-2.0f)) > 1e-5f || std::abs(output[2].pos[1] - 2.0f) > 1e-5f ||
        std::abs(output[2].pos[2] - 0.5f) > 1e-5f || std::abs(output[2].normal[2] - 1.0f) > 1e-5f ||
        std::abs(output[2].tangent[1] - (-1.0f)) > 1e-5f || std::abs(output[2].tangent[3] - (-1.0f)) > 1e-5f)
    {
        std::cerr << "error: compute skinning math failed for mirrored tangent handedness\n";
        return false;
    }

    // Vertex 0 (0.25*bone0 + 0.75*bone1): translation = (0.25 - 2.25, -0.5 + 3.0, 0.75 + 0.75)*0.5 = (-1.0, 1.25, 0.75).
    if (std::abs(output[0].pos[0] - (-1.0f)) > 1e-5f || std::abs(output[0].pos[1] - 1.25f) > 1e-5f ||
        std::abs(output[0].pos[2] - 0.75f) > 1e-5f || std::abs(output[0].normal[2] - 1.0f) > 1e-5f)
    {
        std::cerr << "error: compute skinning math failed for multi-bone weight blending\n";
        return false;
    }
    return true;
}

bool CheckAnimationPreview(const std::filesystem::path& rig, const std::filesystem::path& staticModel,
    const std::filesystem::path& shaderRoot)
{
    using namespace Aurora;
    using namespace std::chrono_literals;
    FbxViewer::PreviewSession session;
    std::string error;
    if (!session.AnimationLoop() || !session.OpenModel(rig, error) || !session.Model()->scene.rig)
    {
        std::cerr << "error: could not open the skinned model: " << error << '\n';
        return false;
    }
    const auto wait = [&](auto pending)
    {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (pending() && std::chrono::steady_clock::now() < deadline)
        {
            session.UpdateAnimation(0);
            std::this_thread::sleep_for(1ms);
        }
        return !pending();
    };
    if (!wait([&] { return session.ScanningAnimations(); }) || session.Animations().clips.size() != 2 ||
        session.Animations().clips.front().name != "Reach")
    {
        std::cerr << "error: directory scan did not find the two compatible stacks: "
            << session.Animations().error << '\n';
        return false;
    }
    const auto& model = *session.Model();
    const auto socket = std::find_if(model.skeleton.begin(), model.skeleton.end(), [&](const auto& bone) {
        return model.scene.nodes[bone.node].name == "Socket";
    });
    if (model.skeleton.size() != 3 || socket == model.skeleton.end() || !socket->parent ||
        model.scene.nodes[*socket->parent].name != "Tip" || model.scene.nodes[socket->node].animationJoint >= 0)
    {
        std::cerr << "error: skeleton did not include the unweighted socket under the correct bone\n";
        return false;
    }
    const auto& socketTransform = model.displayedBoneTransforms[socket->node];
    const auto& tipTransform = model.displayedBoneTransforms[*socket->parent];
    const float socketStart = socketTransform._41;
    const float socketOffset = socketStart - tipTransform._41;
    if (std::abs(socketOffset - 0.2 / model.radius) > 1e-5)
    {
        std::cerr << "error: skeleton did not preserve the socket bind pose\n";
        return false;
    }
    const auto& range = model.scene.ranges.front();
    const auto lastCorner = range.firstIndex + range.indexCount - 1;
    const auto start = model.DisplayCorner(lastCorner).position;
    auto* geometry = model.Geometry();
    session.SelectAnimation(0);
    if (!wait([&] { return session.LoadingAnimation(); }) || !session.AnimationReady())
    {
        std::cerr << "error: animation selection failed: " << session.AnimationError() << '\n';
        return false;
    }
    if (std::abs(session.AnimationDuration() - 1.0) > 1e-6 ||
        std::abs(model.DisplayCorner(lastCorner).position[0] - start[0]) > 1e-5f)
    {
        std::cerr << "error: nonzero start time or geometry offset is incorrect: duration "
            << session.AnimationDuration() << ", start " << start[0] << ", posed "
            << model.DisplayCorner(lastCorner).position[0] << '\n';
        return false;
    }

    ShaderAssetsDX11 shaders;
    const bool openedShaders = std::filesystem::is_directory(shaderRoot)
        ? shaders.OpenSources(shaderRoot, error)
        : shaders.OpenPack(shaderRoot, error);
    ShaderProgramDX11 program;
    const auto skinningShader = openedShaders ? shaders.Load(SkinningPassDX11::ShaderId, error) : nullptr;
    if (!skinningShader ||
        !program.Create(shaders.Load("preview-unlit", error), error) || !program.Prepare(session.VertexFactory()))
    {
        std::cerr << "error: animation test shader failed: " << error << '\n';
        return false;
    }
    SkinningPassDX11 skinningPass;
    if (!CheckComputeSkinningMath(skinningPass, skinningShader))
        return false;
    unsigned skinningDispatches = 0;
    const auto runSkinning = [&]()
    {
        if (!model.NeedsSkinning())
            return true;
        auto* skinned = session.MutableSkinnedGeometry();
        if (!skinned || !skinningPass.Execute(skinningShader, *skinned, model.pose.gpuBones,
            static_cast<float>(1.0 / model.radius), error))
        {
            std::cerr << "error: compute skinning pass failed: " << error << '\n';
            return false;
        }
        session.MarkSkinned();
        ++skinningDispatches;
        return !model.NeedsSkinning();
    };
    const auto verifyGpuVertices = [&]()
    {
        const auto* vertexBuffer = model.Geometry() ? model.Geometry()->GetVertexBuffer() : nullptr;
        if (!vertexBuffer)
            return false;
        std::vector<FbxViewer::PreviewVertex> gpuVertices(model.scene.indices.size());
        if (!GRenderDevice->ReadBuffer(*vertexBuffer, gpuVertices.data(),
            gpuVertices.size() * sizeof(FbxViewer::PreviewVertex)))
        {
            std::cerr << "error: GPU skinned vertex buffer readback failed\n";
            return false;
        }
        for (std::size_t corner = 0; corner < gpuVertices.size(); ++corner)
        {
            const auto expected = model.DisplayCorner(corner);
            for (std::size_t axis = 0; axis < 3; ++axis)
            {
                if (std::abs(gpuVertices[corner].geometry.position[axis] - expected.position[axis]) > 1e-5f ||
                    std::abs(gpuVertices[corner].geometry.normal[axis] - expected.normal[axis]) > 1e-5f)
                {
                    std::cerr << "error: GPU skinned vertex " << corner << " diverged from expected pose\n";
                    return false;
                }
            }
        }
        return true;
    };
    using Scope = ShaderScopeDX11;
    auto view = program.MakeParameters(Scope::View);
    auto object = program.MakeParameters(Scope::Draw);
    auto material = program.MakeParameters(Scope::Material);
    Matrix4f projection = Matrix4f::ZERO;
    projection._11 = projection._32 = 0.60f;
    projection._43 = 0.5f;
    projection._44 = 1.0f;
    auto& device = *GRenderDevice;
    uint width = 0, height = 0;
    device.GetFrameBufferSize(width, height);
    device.SetViewport(0, 0, width, height);
    if (!device.SetRasterizerState({false, CullMode::None, FillMode::Solid}) ||
        !view.Set(program.Find(Scope::View, "ViewProjection"), projection) ||
        !object.Set(program.Find(Scope::Draw, "World"), Matrix4f::IDENTITY) ||
        !object.Set(program.Find(Scope::Draw, "NormalTransform"), Matrix4f::IDENTITY) ||
        !material.Set(program.Find(Scope::Material, "BaseColor"), Vector4f{1, 0, 0, 1}))
        return false;
    const auto makeDraw = [&]()
    {
        return RenderOperator(model.Geometry(), RenderOperator::PT_TRIANGLELIST, 0, 0,
            static_cast<int32>(range.indexCount), &session.VertexFactory());
    };
    const auto casterShader = shaders.Load(DirectionalShadowPassDX11::CasterShaderId, error);
    DirectionalShadowPassDX11 shadowPass;
    const AABB shadowEnvelope({-2, -2, -2}, {2, 2, 2});
    const auto readShadow = [&](std::vector<uint8_t>& mask)
    {
        const ShadowCasterDraw caster{makeDraw(), FbxViewer::PreviewModelMatrix(session.modelRotation)};
        const auto shadow = shadowPass.Render(casterShader, FbxViewer::TransformPreviewBounds(shadowEnvelope, caster.world),
            Vector3f::UNIT_Y, &caster, 1, error);
        return shadow && ReadShadowMask(*shadow.depth, mask);
    };
    const auto readFrame = [&](Dx11Frame& frame)
    {
        device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLACK);
        const auto world = FbxViewer::PreviewModelMatrix(session.modelRotation);
        return object.Set(program.Find(Scope::Draw, "World"), world) &&
            object.Set(program.Find(Scope::Draw, "NormalTransform"), world) &&
            program.Draw(makeDraw(), view, material, object) && ReadDx11Frame(frame);
    };
    Dx11Frame first, later;
    std::vector<uint8_t> firstShadow, laterShadow;
    const float firstMaxX = model.displayBounds.vMax.x;
    if (!runSkinning() || !verifyGpuVertices() || !readShadow(firstShadow) || !readFrame(first) ||
        skinningDispatches != 1)
        return false;
    session.TogglePlayback();
    session.UpdateAnimation(0.5);
    const auto halfway = model.DisplayCorner(lastCorner).position;
    if (socketTransform._41 != socketStart)
    {
        std::cerr << "error: skeleton advanced before the mesh was skinned\n";
        return false;
    }
    if (model.Geometry() != geometry || !model.NeedsSkinning() ||
        std::abs(halfway[0] - start[0] - 0.5 / model.radius) > 1e-5 ||
        model.displayBounds.vMax.x <= firstMaxX ||
        !runSkinning() || !verifyGpuVertices() ||
        !readShadow(laterShadow) || firstShadow == laterShadow ||
        !readFrame(later) || first.rgba == later.rgba ||
        skinningDispatches != 2)
    {
        std::cerr << "error: animation did not update the GPU skinned geometry, bounds and shadow as expected\n";
        return false;
    }
    if (std::abs(socketTransform._41 - socketStart - 0.5 / model.radius) > 1e-5 ||
        std::abs(socketTransform._41 - tipTransform._41 - socketOffset) > 1e-5)
    {
        std::cerr << "error: skeleton did not commit the socket pose with the skinned parent\n";
        return false;
    }
    FbxViewer::PreviewShaders lighting;
    FbxViewer::ApplyPreviewDrag(FbxViewer::PreviewDrag::Model, 22, -25, 1.0f,
        Mathf::PI / 3.0f, float(width), float(height), session.orbit, session.modelRotation, lighting.lightDirection);
    Dx11Frame rotated;
    std::vector<uint8_t> rotatedShadow;
    if (model.NeedsSkinning() || !readShadow(rotatedShadow) || rotatedShadow == laterShadow ||
        !readFrame(rotated) || rotated.rgba == later.rgba || skinningDispatches != 2)
    {
        std::cerr << "error: model rotation did not reuse the GPU skinned geometry and shadow\n";
        return false;
    }
    session.TogglePlayback();
    session.UpdateAnimation(0.5);
    if (session.AnimationTime() != 0.5 || session.AnimationPlaying() ||
        session.OpenModel(rig.parent_path() / "missing.fbx", error) || session.AnimationTime() != 0.5)
        return false;
    session.SeekAnimation(0.25);
    session.UpdateAnimation(0.5);
    if (session.AnimationPlaying() || session.AnimationTime() != 0.25 ||
        std::abs(model.DisplayCorner(lastCorner).position[0] - start[0] - 0.25 / model.radius) > 1e-5 ||
        !runSkinning() || !verifyGpuVertices() ||
        std::abs(socketTransform._41 - socketStart - 0.25 / model.radius) > 1e-5)
        return false;
    session.SelectAnimation(1);
    if (!wait([&] { return session.LoadingAnimation(); }) || !session.AnimationReady())
        return false;
    session.UpdateAnimation(0.5);
    if (session.AnimationPlaying() || session.AnimationTime() != 0.0 ||
        std::abs(model.DisplayCorner(lastCorner).position[0] - start[0]) > 1e-5)
        return false;
    session.SelectAnimation(0);
    session.TogglePlayback();
    if (!wait([&] { return session.LoadingAnimation(); }) || !session.AnimationReady() ||
        !session.AnimationPlaying() || session.AnimationTime() != 0.0)
        return false;
    session.UpdateAnimation(3.25);
    if (session.AnimationTime() != 0.25 || !session.AnimationPlaying())
        return false;
    session.SelectAnimation(1);
    session.TogglePlayback();
    if (!wait([&] { return session.LoadingAnimation(); }) || !session.AnimationReady() ||
        session.AnimationPlaying() || session.AnimationTime() != 0.0)
        return false;
    session.SetAnimationLoop(false);
    session.RestartAnimation();
    session.UpdateAnimation(2.0);
    if (session.AnimationTime() != 1.0 || session.AnimationPlaying())
        return false;
    session.SetAnimationLoop(true);
    session.RestartAnimation();
    session.UpdateAnimation(3.25);
    if (session.AnimationTime() != 0.25 || !session.AnimationPlaying())
        return false;
    session.SeekAnimation(0.75);
    session.UpdateAnimation(0.125);
    if (session.AnimationTime() != 0.875 || !session.AnimationPlaying())
        return false;
    session.SelectAnimation(0);
    session.UpdateAnimation(0);
    session.SelectAnimation(1);
    session.SelectAnimation(0);
    if (!wait([&] { return session.LoadingAnimation(); }) || !session.AnimationReady() ||
        !session.AnimationPlaying() || session.AnimationTime() != 0.0)
        return false;
    session.UpdateAnimation(0.25);
    if (session.AnimationTime() != 0.25 || !session.AnimationPlaying() ||
        std::abs(model.DisplayCorner(lastCorner).position[0] - start[0] - 0.25 / model.radius) > 1e-5)
        return false;
    session.SelectAnimation(1);
    session.UpdateAnimation(0);
    session.selectedNode = model.scene.nodes[socket->node].id;
    if (!session.OpenModel(staticModel, error))
        return false;
    session.UpdateAnimation(0);
    if (!session.Animations().clips.empty() || session.AnimationReady() || session.SelectedAnimation() ||
        session.selectedNode || !session.Model()->skeleton.empty())
        return false;
    return session.OpenModel(rig, error) && wait([&] { return session.ScanningAnimations(); }) &&
        session.Animations().clips.size() == 2 && !session.AnimationReady() && !session.SelectedAnimation();
}

bool CheckDeviceResources()
{
    using namespace Aurora;
    auto& device = *GRenderDevice;
    Texture::Desc desc{};
    desc.nWidth = 2;
    desc.nHeight = desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_R8G8B8A8_SRGB;
    const uint8 pixels[] = {128, 0, 0, 255, 0, 255, 0, 255};
    if (device.CreateTexture2D(desc, {pixels, sizeof(pixels) - 1, 8}) ||
        device.CreateTexture2D(desc, {pixels, sizeof(pixels), 4}))
    {
        std::cerr << "error: texture upload accepted incomplete pixel data\n";
        return false;
    }
    const auto texture = device.CreateTexture2D(desc, {pixels, sizeof(pixels), 8});
    if (!texture)
    {
        std::cerr << "error: sRGB texture upload failed\n";
        return false;
    }

    constexpr auto vertexCode = "float4 Main(float4 p : SV_POSITION) : SV_POSITION { return p; }";
    constexpr auto pixelCode = R"(
Texture2D CheckTexture : register(t3);
SamplerState CheckSampler : register(s2);
float4 Main() : SV_TARGET { return CheckTexture.SampleLevel(CheckSampler, float2(1.25, 0.5), 0); }
)";
    const std::unique_ptr<GPUShaderObject> vertex(device.CreateGPUShaderObject(
        {BaseShader::VERTEX_SHADER, "CheckDeviceResources.vs", vertexCode}, nullptr));
    const std::unique_ptr<GPUShaderObject> pixel(device.CreateGPUShaderObject(
        {BaseShader::PIXEL_SHADER, "CheckDeviceResources.ps", pixelCode}, nullptr));
    if (!vertex || !pixel)
    {
        std::cerr << "error: resource test shader creation failed\n";
        return false;
    }
    const auto textureBinding = device.CreateShaderTextureBinding(pixel.get(), {"CheckTexture"});
    const auto samplerBinding = device.CreateShaderSamplerBinding(pixel.get(), "CheckSampler");
    if (textureBinding < 0 || samplerBinding < 0)
    {
        std::cerr << "error: the resource test shader did not reflect its bindings\n";
        return false;
    }

    CVertexFactory factory;
    factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    factory.mStride = 3 * sizeof(float);
    CGeometry triangle(3, 1);
    const float positions[] = {-0.8f, -0.8f, 0.5f, 0.0f, 0.8f, 0.5f, 0.8f, -0.8f, 0.5f};
    const uint32 indices[] = {0, 1, 2};
    std::memcpy(triangle.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), positions, sizeof(positions));
    std::memcpy(triangle.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), indices, sizeof(indices));
    const std::unique_ptr<CGPUGeometryBuffer> geometry(device.CreateGeometryBuffer(&triangle, &factory));
    if (!geometry)
    {
        std::cerr << "error: resource test geometry upload failed\n";
        return false;
    }

    uint width = 0, height = 0;
    device.GetFrameBufferSize(width, height);
    device.SetViewport(0, 0, width, height);
    device.BindVertexShader(vertex.get());
    device.BindPixelShader(pixel.get());
    device.BindTexture(textureBinding, texture.get());
    const auto checkPixel = [&](uint8 red, uint8 green)
    {
        device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLACK);
        device.ExecuteOperator(RenderOperator(geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &factory));
        Dx11Frame frame;
        if (!ReadDx11Frame(frame))
            return false;
        const auto offset = (size_t(frame.height / 2) * frame.width + frame.width / 2) * 4;
        return std::abs(int(frame.rgba[offset]) - red) <= 2 &&
            std::abs(int(frame.rgba[offset + 1]) - green) <= 2 && frame.rgba[offset + 2] <= 2;
    };

    constexpr RasterizerDesc solid{false, CullMode::None, FillMode::Solid};
    constexpr RasterizerDesc wire{false, CullMode::None, FillMode::WireFrame};
    constexpr SamplerDesc wrap{TextureFilter::Point, TextureAddress::Wrap};
    constexpr SamplerDesc clamp{TextureFilter::Point, TextureAddress::Clamp};
    // sRGB byte 128 samples as approximately 55 in the linear output target.
    bool result = device.SetRasterizerState(solid) && device.SetSampler(samplerBinding, &wrap) && checkPixel(55, 0) &&
        device.SetSampler(samplerBinding, &clamp) && checkPixel(0, 255) &&
        device.SetRasterizerState(wire) && checkPixel(0, 0) &&
        device.SetRasterizerState(solid) && device.SetSampler(samplerBinding, &wrap) && checkPixel(55, 0);
    device.BindTexture(textureBinding, nullptr);
    result = result && checkPixel(0, 0);
    device.SetSampler(samplerBinding, nullptr);
    if (!result)
        std::cerr << "error: readback did not match sRGB, wrap/clamp, wireframe or texture unbinding\n";
    return result;
}

std::unique_ptr<Aurora::CGPUGeometryBuffer> CreateUnlitTestTriangle(Aurora::CVertexFactory& factory,
    bool fullscreen = false)
{
    using namespace Aurora;
    if (factory.mVertexLayouts.empty())
    {
        factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
        factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0});
        factory.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0});
        factory.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 1});
        factory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_COLOR, 0});
        factory.mStride = 14 * sizeof(float);
    }

    CGeometry triangle(3, 1);
    const float positions[] = {-0.8f, -0.8f, 0.5f, 0.0f, 0.8f, 0.5f, 0.8f, -0.8f, 0.5f};
    const float fullscreenPositions[] = {-1.0f, 1.0f, 0.5f, 3.0f, 1.0f, 0.5f, -1.0f, -3.0f, 0.5f};
    const float fullscreenUvs[] = {0, 0, 2, 0, 0, 2};
    const uint32 indices[] = {0, 1, 2};
    std::memcpy(triangle.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3),
        fullscreen ? fullscreenPositions : positions, sizeof(positions));
    std::memset(triangle.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3), 0, 9 * sizeof(float));
    auto* uv = triangle.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2);
    if (fullscreen)
        std::memcpy(uv, fullscreenUvs, sizeof(fullscreenUvs));
    else
        std::memset(uv, 0, sizeof(fullscreenUvs));
    std::memset(triangle.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), 0, 6 * sizeof(float));
    std::memset(triangle.AddStream(Vertex::USAGE_COLOR, Vertex::TYPE_FLOAT4), 0, 12 * sizeof(float));
    std::memcpy(triangle.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), indices, sizeof(indices));
    return GRenderDevice->CreateGeometryBuffer(&triangle, &factory, GeometryBufferDesc{true, false});
}

bool CheckAssetMaterials(const std::shared_ptr<const Aurora::ShaderAssetDX11>& asset)
{
    using namespace Aurora;
    if (!asset)
        return true;
    CVertexFactory factory;
    const auto geometry = CreateUnlitTestTriangle(factory);
    ShaderProgramDX11 program;
    std::string error;
    if (!geometry || !program.Create(asset, error) || !program.Prepare(factory))
    {
        std::cerr << "error: could not create the asset-based test draw: " << error << '\n';
        return false;
    }

    using Scope = ShaderScopeDX11;
    auto view = program.MakeParameters(Scope::View);
    auto object = program.MakeParameters(Scope::Draw);
    auto red = program.MakeParameters(Scope::Material);
    auto blue = program.MakeParameters(Scope::Material);
    const auto projection = program.Find(Scope::View, "ViewProjection");
    const auto world = program.Find(Scope::Draw, "World");
    const auto color = program.Find(Scope::Material, "BaseColor");
    const auto texture = program.FindShaderResource(ShaderValueType::Texture2D, "BaseTexture");
    const auto sampler = program.FindShaderResource(ShaderValueType::Sampler, "BaseSampler");
    const Vector4f redColor{1, 0, 0, 1};
    const Vector4f blueColor{0, 0, 1, 1};
    if (!view.Set(projection, Matrix4f::IDENTITY) ||
        !object.Set(world, Matrix4f::IDENTITY) ||
        !object.Set(program.Find(Scope::Draw, "NormalTransform"), Matrix4f::IDENTITY) ||
        !red.Set(color, redColor) || !blue.Set(color, blueColor) ||
        !red.SetTexture(texture, nullptr) || !red.SetSampler(sampler, nullptr))
    {
        std::cerr << "error: asset-based test parameters could not be set\n";
        return false;
    }

    // A separate layout has the same parameter indices and types.
    ShaderProgramDX11 other;
    if (!other.Create(std::make_shared<ShaderAssetDX11>(*asset), error) ||
        object.Set(projection, Matrix4f::IDENTITY) || view.Set(world, Matrix4f::IDENTITY) ||
        red.Set(color, 1.0f) || red.Set(other.Find(Scope::Material, "BaseColor"), blueColor) ||
        red.SetTexture(sampler, nullptr) || red.SetSampler(texture, nullptr) || view.SetSampler(sampler, nullptr))
    {
        std::cerr << "error: parameter handles accepted an incorrect layout, scope or type: " << error << '\n';
        return false;
    }

    auto& device = *GRenderDevice;
    const RenderOperator draw(geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &factory);
    constexpr RasterizerDesc solid{false, CullMode::None, FillMode::Solid};
    uint width = 0, height = 0;
    device.GetFrameBufferSize(width, height);
    device.SetViewport(0, 0, width, height);
    const auto checkColor = [&](const ShaderProgramDX11::Parameters& material, bool isRed)
    {
        device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLACK);
        Dx11Frame frame;
        if (!program.Draw(draw, view, material, object) || !ReadDx11Frame(frame))
            return false;
        const auto offset = (size_t(frame.height / 2) * frame.width + frame.width / 2) * 4;
        return frame.rgba[offset + (isRed ? 0 : 2)] >= 253 &&
            frame.rgba[offset + (isRed ? 2 : 0)] <= 2 && frame.rgba[offset + 1] <= 2;
    };
    if (!device.SetRasterizerState(solid) || !checkColor(red, true) ||
        !checkColor(blue, false) || !checkColor(red, true))
    {
        std::cerr << "error: material parameters did not survive alternating draws\n";
        return false;
    }
    return true;
}

#if defined(USE_VULKAN)
bool CheckVulkanDrawing(const std::filesystem::path& root, bool checkTargets)
{
    using namespace Aurora;
    CVertexFactory factory;
    const auto geometry = CreateUnlitTestTriangle(factory);
    ShaderProgram program;
    std::string error;
    const auto shaders = OpenShaderAssets(root, {}, error);
    const auto asset = shaders ? shaders->Load("preview-unlit", error) : nullptr;
    if (!geometry || !asset || !program.Create(asset, error) || !program.Prepare(factory))
    {
        std::cerr << "error: Vulkan Unlit test setup failed: " << error << '\n';
        return false;
    }
    auto view = program.MakeParameters(ShaderScope::View);
    auto material = program.MakeParameters(ShaderScope::Material);
    auto object = program.MakeParameters(ShaderScope::Draw);
    const auto projection = program.Find(ShaderScope::View, "ViewProjection");
    const auto world = program.Find(ShaderScope::Draw, "World");
    const auto normal = program.Find(ShaderScope::Draw, "NormalTransform");
    const auto color = program.Find(ShaderScope::Material, "BaseColor");
    const auto pattern = program.Find(ShaderScope::Material, "DisplayPattern");
    const auto texture = program.FindShaderResource(ShaderValueType::Texture2D, "BaseTexture");
    const auto sampler = program.FindShaderResource(ShaderValueType::Sampler, "BaseSampler");
    const SamplerDesc point{TextureFilter::Point};
    auto& device = *GRenderDevice;
    Texture::Desc desc{};
    desc.nWidth = desc.nHeight = desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_R8G8B8A8_SRGB;
    const uint8 redPixel[]{255, 0, 0, 255}, bluePixel[]{0, 0, 255, 255};
    const auto red = device.CreateTexture2D(desc, {redPixel, sizeof(redPixel), sizeof(redPixel)});
    const auto blue = device.CreateTexture2D(desc, {bluePixel, sizeof(bluePixel), sizeof(bluePixel)});
    if (!red || !blue || !view.Set(projection, Matrix4f::IDENTITY) ||
        !object.Set(normal, Matrix4f::IDENTITY) || !material.Set(color, Vector4f(1, 1, 1, 1)) ||
        !material.Set(pattern, 1.0f) || !material.SetSampler(sampler, &point) ||
        !device.SetRasterizerState({false, CullMode::None, FillMode::Solid}))
        return false;

    device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLACK);
    auto scale = Matrix4f::Scale({0.45f, 0.45f, 1.0f});
    const RenderOperator draw(geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &factory);
    const auto drawAt = [&](const Matrix4f& transform, Texture* image) {
        return object.Set(world, transform) &&
            material.SetTexture(texture, image) && program.Draw(draw, view, material, object);
    };
    FramePixels frame;
    const auto check = [&](uint32 x, uint32 y, const uint8* expected) {
        const auto index = (static_cast<size_t>(y) * frame.width + x) * 4;
        return index + 4 <= frame.rgba.size() && std::equal(expected, expected + 4, frame.rgba.data() + index);
    };
    if (!checkTargets)
    {
        return drawAt(scale * Matrix4f::Translate({-0.5f, 0, 0}), red.get()) &&
            drawAt(scale * Matrix4f::Translate({0.5f, 0, 0}), blue.get()) && ReadRenderFrame(frame) &&
            check(frame.width / 4, frame.height / 2, redPixel) &&
            check(frame.width * 3 / 4, frame.height / 2, bluePixel);
    }

    const auto colorTarget = device.CreateColorTarget(64, 48, Surface::FMT_R8G8B8A8);
    const auto depthTarget = device.CreateDepthTarget(64, 48, Surface::FMT_D32F);
    const auto fullscreen = CreateUnlitTestTriangle(factory, true);
    if (!colorTarget || !depthTarget || !fullscreen ||
        device.CreateColorTarget(UINT32_MAX, 48, Surface::FMT_R8G8B8A8) ||
        device.CreateDepthTarget(64, 48, Surface::FMT_R8G8B8A8))
        return false;
    const uint8 greenPixel[]{0, 255, 0, 255}, blackPixel[]{0, 0, 0, 255};
    const RenderOperator composite(fullscreen.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &factory);
    for (int iteration = 0; iteration < 2; ++iteration)
    {
        device.SetViewport(0, 0, 128, 96);
        device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color(0, 1, 0, 1));
        if (!drawAt(scale * Matrix4f::Translate({-0.75f, 0, 0}), red.get()))
            return false;
        device.SetViewport(32, 24, 64, 48);
        const auto saved = device.CaptureOutputState();
        RenderPassDesc offscreen{};
        offscreen.colorTarget = colorTarget.get();
        offscreen.depthTarget = depthTarget.get();
        offscreen.viewportWidth = 64;
        offscreen.viewportHeight = 48;
        offscreen.clearColor = offscreen.clearDepth = true;
        auto incompatible = offscreen;
        incompatible.depthTarget = device.GetDepthStencil();
        if (const ScopedRenderPass invalid(device, incompatible); invalid)
            return false;
        if (!(saved == device.CaptureOutputState()))
            return false;
        {
            const ScopedRenderPass pass(device, offscreen);
            if (!pass || !drawAt(scale * Matrix4f::Translate({0, 0, -0.25f}), red.get()) ||
                !drawAt(Matrix4f::Translate({0, 0, 0.25f}), blue.get()))
                return false;
        }
        if (!saved.handles[0] || !(saved == device.CaptureOutputState()))
            return false;
        RenderPassDesc output{};
        output.useActiveColor = true;
        {
            const ScopedRenderPass pass(device, output);
            if (!pass || !object.Set(world, Matrix4f::IDENTITY) || !material.SetTexture(texture, colorTarget.get()) ||
                !program.Draw(composite, view, material, object))
                return false;
        }
        if (!(saved == device.CaptureOutputState()) || !ReadRenderFrame(frame) ||
            !check(16, 48, redPixel) || !check(16, 10, greenPixel) ||
            !check(64, 48, redPixel) || !check(74, 48, bluePixel) || !check(38, 29, blackPixel))
            return false;
    }
    return true;
}

bool CheckVulkanCompute(const std::filesystem::path& root)
{
    using namespace Aurora;
    auto& device = *GRenderDevice;
    std::string error;
    const auto library = OpenShaderAssets(root, {}, error);
    const auto asset = library ? library->Load("rhi-compute", error) : nullptr;
    if (!device.SupportsCompute() || !asset)
    {
        std::cerr << "error: Vulkan compute setup failed: " << error << '\n';
        return false;
    }
    const auto hasResource = [&](ShaderResourceKind kind, uint32 slot) {
        return std::any_of(asset->compute.resources.begin(), asset->compute.resources.end(),
            [&](const auto& resource) { return resource.kind == kind && resource.slot == slot; });
    };
    if (!hasResource(ShaderResourceKind::StructuredBuffer, 1) ||
        !hasResource(ShaderResourceKind::RWByteAddressBuffer, 2))
        return false;
    const auto shader = device.CreateShaderStage(ShaderStage::Compute, asset->id,
        asset->compute.bytecode.data(), asset->compute.bytecode.size());
    constexpr std::array<uint32, 9> values{1, 3, 5, 7, 9, 11, 13, 15, 17};
    const std::array<uint32, 4> params{3, 7, static_cast<uint32>(values.size()), 0};
    const auto input = device.CreateBuffer({sizeof(values), sizeof(uint32), GPUBufferUsage::Immutable,
        GPU_BUFFER_BIND_SHADER_RESOURCE, GPUBufferViewType::Structured}, values.data());
    const auto output = device.CreateBuffer({sizeof(values), 0, GPUBufferUsage::Default,
        GPU_BUFFER_BIND_UNORDERED_ACCESS, GPUBufferViewType::Raw}, nullptr);
    const auto constants = device.CreateBuffer({sizeof(params), 0, GPUBufferUsage::Dynamic,
        GPU_BUFFER_BIND_CONSTANT}, params.data());
    if (!shader || !input || !output || !constants)
        return false;
    const GPUBuffer* srvs[]{nullptr, input.get()};
    GPUBuffer* uavs[]{nullptr, nullptr, output.get()};
    const GPUBuffer* cbuffers[]{nullptr, nullptr, nullptr, constants.get()};
    ComputeDispatchDesc dispatch{shader.get(), srvs, 2, uavs, 3, cbuffers, 4, 3, 1, 1};
    std::array<uint32, values.size()> actual{};
    const auto verify = [&](const auto& expectedParams) {
        if (!device.DispatchCompute(dispatch) || !device.ReadBuffer(*output, actual.data(), sizeof(actual)))
            return false;
        for (size_t i = 0; i < actual.size(); ++i)
            if (actual[i] != values[i] * expectedParams[0] + expectedParams[1])
                return false;
        return true;
    };
    auto invalid = dispatch;
    invalid.uavCount = 2;
    const std::array<uint32, 4> nextParams{5, 2, params[2], 0};
    return !device.DispatchCompute(invalid) && verify(params) &&
        device.UpdateBuffer(*constants, nextParams.data(), sizeof(nextParams)) && verify(nextParams);
}
#endif

bool CheckFxaaViewport(const std::filesystem::path& shaderRoot)
{
    using namespace Aurora;
    using Microsoft::WRL::ComPtr;
    ShaderAssetsDX11 assets;
    PostProcess postProcess;
    std::string error;
    if (!assets.OpenSources(shaderRoot, error) || !postProcess.Create(assets, error))
    {
        std::cerr << "error: " << error << '\n';
        return false;
    }

    ComPtr<ID3D11DeviceContext1> context;
    if (FAILED(GetDX11ImmediateContext()->QueryInterface(IID_PPV_ARGS(context.GetAddressOf()))))
        return false;
    auto& device = *GRenderDevice;
    const auto checkSize = [&](uint width, uint height)
    {
        if (!device.ResizeFrameBuffer(width, height))
            return false;

        const PostProcess::Viewport viewport{11, 7, width - 29, height - 21};
        const D3D11_RECT region{11, 7, static_cast<LONG>(width - 18), static_cast<LONG>(height - 14)};
        device.SetViewport(11, 7, viewport.width, viewport.height);
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, Color::BLUE);
        const auto before = device.CaptureOutputState();
        const auto drawScene = [&]
        {
            // Paint only the viewport. The rest of the input stays black to detect bleed at the edges.
            ComPtr<ID3D11RenderTargetView> scene;
            context->OMGetRenderTargets(1, scene.GetAddressOf(), nullptr);
            context->ClearView(scene.Get(), Color::RED.Ptr(), &region, 1);
        };
        Dx11Frame frame;
        if (!postProcess.TryDrawFxaa(width, height, viewport, Color::BLACK, drawScene, error) ||
            !(before == device.CaptureOutputState()) || !ReadDx11Frame(frame))
            return false;

        for (uint y = 0; y < height; ++y)
        {
            for (uint x = 0; x < width; ++x)
            {
                const bool inside = x >= viewport.x && x < viewport.x + viewport.width &&
                    y >= viewport.y && y < viewport.y + viewport.height;
                const auto* pixel = &frame.rgba[(size_t(y) * width + x) * 4];
                if (pixel[0] != (inside ? 255 : 0) || pixel[1] != 0 || pixel[2] != (inside ? 0 : 255))
                    return false;
            }
        }
        return true;
    };
    return checkSize(96, 72) && checkSize(113, 83) && checkSize(96, 72);
}

bool CheckSwitching(const std::filesystem::path& first, const std::filesystem::path& second,
                    const std::filesystem::path& invalid, const std::filesystem::path& textured)
{
    using namespace Aurora;
    FbxViewer::PreviewSession session;
    std::string error;
    if (session.Model() || !session.OpenModel(first, error) ||
        session.Model()->path != first || session.Model()->scene.indices.size() != 36)
    {
        std::cerr << "error: first model did not become active: " << error << '\n';
        return false;
    }
    session.orbit.zoom = 2.5f;
    session.orbit.target = Vector3f::UNIT_X;
    session.modelRotation = Quaternionf(Vector3f::UNIT_Z, 0.5f);
    session.selectedNode = session.Model()->scene.nodes.front().id;
    if (!session.OpenModel(second, error) || session.Model()->path != second ||
        session.Model()->scene.meshInstanceCount != 2 || session.selectedNode ||
        session.orbit.zoom != 1.0f || session.orbit.target.LengthSQ() != 0 || session.modelRotation.z != 0)
    {
        std::cerr << "error: switching did not publish the second model and reset its view: " << error << '\n';
        return false;
    }

    const auto* active = session.Model();
    const auto* geometry = active->Geometry();
    const auto selection = active->scene.nodes.back().id;
    session.selectedNode = selection;
    session.orbit = {0.3f, 0.8f, 2.0f};
    session.orbit.target = Vector3f::UNIT_Y;
    session.modelRotation = Quaternionf(Vector3f::UNIT_Z, 0.7f);
    const auto rotation = session.modelRotation;
    if (session.OpenModel(invalid, error) || error.empty() || session.Model() != active ||
        session.Model()->Geometry() != geometry || session.selectedNode != selection ||
        session.orbit.azimuth != 0.3f || session.orbit.elevation != 0.8f || session.orbit.zoom != 2.0f ||
        session.orbit.target.y != 1.0f || session.modelRotation.z != rotation.z)
    {
        std::cerr << "error: a failed open changed the active scene or its view.\n";
        return false;
    }

    if (!textured.empty())
    {
        for (int i = 0; i < 3; ++i)
        {
            if (!session.OpenModel(textured, error) || session.Model()->textures.size() != 1 ||
                !session.Model()->textures.front() || session.Model()->checkerNode || session.selectedNode ||
                session.Model()->scene.nodes.size() != 2 || !session.Model()->CheckerUv(1) ||
                !session.SetCheckerUv(0, 1, error) || session.Model()->CheckerUv(0)->name != "Diffuse" ||
                session.Model()->CheckerUv(1)->name != "Lightmap")
            {
                std::cerr << "error: texture and UV state did not follow the new model: " << error << '\n';
                return false;
            }
            if (!session.SetCheckerUv(1, 1, error) || session.Model()->CheckerUv(0)->name != "Lightmap" ||
                session.Model()->CheckerUv(1)->name != "Diffuse")
            {
                std::cerr << "error: checker UV selection did not follow the second instance: " << error << '\n';
                return false;
            }
            if (!session.OpenModel(first, error) || !session.Model()->textures.empty() || session.Model()->checkerNode)
            {
                std::cerr << "error: switching retained the previous model's textures or checker UV: " << error << '\n';
                return false;
            }
        }
    }
    std::cout << "FBXViewerSwitchTest: model switch and failed-open rollback passed\n";
    return true;
}

bool CheckPbrTextures(const std::filesystem::path& modelPath, const std::filesystem::path& cube)
{
    using namespace Aurora;
    FbxViewer::PreviewSession session;
    std::string error;
    if (!session.OpenModel(modelPath, error))
    {
        std::cerr << "error: PBR resource test could not open the model: " << error << '\n';
        return false;
    }
    const auto& model = *session.Model();
    const auto& range = model.scene.ranges.front();
    const auto* material = model.MaterialFor(range);
    const auto image = material ? material->texture.image : std::nullopt;
    const auto* color = image ? model.textures[*image].get() : nullptr;
    const auto* linear = material ? model.DataTexture(material->metallic.texture, range) : nullptr;
    if (!color || !linear || color == linear || image != material->metallic.texture.image ||
        color->GetDesc().nFormat != Surface::FMT_R8G8B8A8_SRGB || linear->GetDesc().nFormat != Surface::FMT_R8G8B8A8 ||
        !model.DataTexture(material->normalMap, range) || !model.DataTexture(material->roughness.texture, range))
    {
        std::cerr << "error: PBR color and data textures did not use separate GPU formats\n";
        return false;
    }
    if (!session.OpenModel(cube, error) || !session.Model()->textures.empty() || !session.Model()->dataTextures.empty())
    {
        std::cerr << "error: PBR textures survived a model switch: " << error << '\n';
        return false;
    }
    return true;
}

bool CheckTextureDrop(const std::filesystem::path& modelPath, const std::filesystem::path& cube,
                      const std::filesystem::path& tga, const std::filesystem::path& truncated)
{
    using namespace FbxViewer;
    using Aurora::Surface;
    PreviewSession session;
    std::string error;
    if (!session.OpenModel(modelPath, error))
        return false;
    const auto& model = *session.Model();
    const auto original = model.scene.nodes[0].materialSlots[0];
    const auto& ranges = model.scene.ranges;
    if (!original || model.scene.nodes[1].materialSlots[1] != original || !ranges[0].materialUv)
        return false;

    // Both instances share an FBX material. Only the target slot should change.
    session.selectedNode = model.scene.nodes[0].id;
    session.orbit.zoom = 2.0f;
    const auto* initialGeometry = model.Geometry();
    const auto originalCount = model.textures.size();
    if (!session.SetMaterialTexture(0, 0, MaterialMap::BaseColor, tga, error) ||
        model.scene.nodes[0].materialSlots[0] == original || model.scene.nodes[1].materialSlots[1] != original ||
        model.Geometry() != initialGeometry || session.selectedNode != model.scene.nodes[0].id || session.orbit.zoom != 2.0f)
        return false;
    const auto* base = model.textures.back().get();
    if (!base || base->GetDesc().nFormat != Surface::FMT_R8G8B8A8_SRGB || base->GetDesc().nWidth != 16 ||
        base->GetDesc().nHeight != 16 || model.MaterialFor(ranges[0])->texture.resolved != tga)
        return false;
    for (const auto map : {MaterialMap::Normal, MaterialMap::Metallic, MaterialMap::Roughness})
    {
        const auto* previousGeometry = model.Geometry();
        if (!session.SetMaterialTexture(0, 0, map, tga, error) ||
            model.Geometry() != previousGeometry ||
            !model.dataTextures.back() || model.dataTextures.back()->GetDesc().nFormat != Surface::FMT_R8G8B8A8)
            return false;
    }
    const auto* edited = model.MaterialFor(ranges[0]);
    if (model.textures.size() != originalCount + 4 ||
        ranges[0].materialUv != 0 ||
        !model.DataTexture(edited->normalMap, ranges[0]) ||
        !model.DataTexture(edited->metallic.texture, ranges[0]) ||
        !model.DataTexture(edited->roughness.texture, ranges[0]))
        return false;

    const auto* beforeFailure = model.Geometry();
    if (session.SetMaterialTexture(0, 0, MaterialMap::BaseColor, truncated, error) ||
        error.find("decode_failed") == std::string::npos || model.Geometry() != beforeFailure ||
        model.textures[originalCount].get() != base ||
        !session.SetMaterialTexture(0, 0, MaterialMap::BaseColor, tga, error) ||
        model.textures.size() != originalCount + 4)
        return false;

    if (!session.OpenModel(cube, error) || !session.Model()->textures.empty() || !session.Model()->dataTextures.empty())
        return false;
    std::cout << "FBXViewerSwitchTest: TGA texture overrides, slot isolation and failed-drop rollback passed\n";
    return true;
}

} // namespace

int wmain(int argc, wchar_t* argv[])
{
#if defined(USE_VULKAN)
    if (argc == 3 && (std::wstring_view(argv[1]) == L"--vulkan-unlit" ||
        std::wstring_view(argv[1]) == L"--vulkan-targets" || std::wstring_view(argv[1]) == L"--vulkan-compute"))
    {
        using namespace Aurora;
        class VulkanTestApp final : public Application
        {
        public:
            VulkanTestApp() : Application("FBXViewer Vulkan test") {}
            bool OnInitApp() override { return true; }
            RendererType GetPreferredRendererType() const override { return RendererType::Vulkan; }
        } app;
        WindowsApplicationOptions options;
        options.width = 128;
        options.height = 96;
        options.captureFrame = [&]() {
            const std::wstring_view test = argv[1];
            const bool passed = test == L"--vulkan-compute" ? CheckVulkanCompute(argv[2]) :
                CheckVulkanDrawing(argv[2], test == L"--vulkan-targets");
            if (!passed)
                std::wcerr << L"error: Vulkan RHI test failed: " << test << L'\n';
            return passed;
        };
        return RunWindowsApplication("", options);
    }
#endif
    if (argc == 5 && std::wstring_view(argv[1]) == L"--render-cvars")
    {
        using namespace Aurora;
        class ConfigureApp final : public Application
        {
        public:
            explicit ConfigureApp(std::filesystem::path path) : Application("CVar rendering test"), path_(std::move(path)) {}
            void OnConfigureStartup() override { report_ = LoadCVarConfig(path_); }
            bool OnInitApp() override
            {
                return report_.status == CVarConfigStatus::Ok && report_.applied == 5 && report_.diagnostics.empty();
            }
        private:
            std::filesystem::path path_;
            LoadReport report_;
        } app(argv[4]);
        WindowsApplicationOptions options;
        options.captureFrame = [&]()
        {
            const auto packPath = std::filesystem::path(argv[4]).parent_path() / L"cvar-verification.shaderpack";
            if (!CheckConfiguredRendering(argv[2], argv[3], packPath))
            {
                std::cerr << "error: startup CVar device flags, shader debug bytecode or shadow resources failed\n";
                return false;
            }
            std::cout << "FBXViewerSwitchTest: startup CVar device flags, shader debug bytecode and shadow size/bias passed\n";
            return true;
        };
        return RunWindowsApplication("", options);
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"--environment")
    {
        if (!CheckDiffuseShProjection())
        {
            std::cerr << "error: diffuse SH solid angles, axes, or Lambert normalization failed\n";
            return 1;
        }
        std::cout << "FBXViewerSwitchTest: diffuse SH solid angles and analytic RGB coefficients passed\n";
        return 0;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"--viewport")
    {
        if (!CheckViewportControls())
        {
            std::cerr << "error: viewport navigation or shadow defaults failed\n";
            return 1;
        }
        std::cout << "FBXViewerSwitchTest: viewport drags, axis snaps, fit, and shadow defaults passed\n";
        return 0;
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--fxaa-viewport")
    {
        TestApp app;
        Aurora::WindowsApplicationOptions options;
        options.captureFrame = [&]()
        {
            if (!CheckFxaaViewport(argv[2]))
            {
                std::cerr << "error: FXAA viewport edges, output state or resize failed\n";
                return false;
            }
            std::cout << "FBXViewerSwitchTest: FXAA viewport edges, output state and resize passed\n";
            return true;
        };
        return Aurora::RunWindowsApplication("", options);
    }
    if (argc == 5 && std::wstring_view(argv[1]) == L"--shadows")
    {
        using namespace Aurora;
        if (!CheckShadowProjection())
        {
            std::cerr << "error: directional shadow projection did not cover the supplied bounds\n";
            return 1;
        }
        std::string error;
        ShaderAssetsDX11 assets;
        const auto shader = assets.OpenSources(argv[3], error) ?
            assets.Load(DirectionalShadowPassDX11::CasterShaderId, error) : nullptr;
        const auto receiver = shader ? assets.Load("preview-lit", error) : nullptr;
        const auto mask = receiver ? assets.Load("directional-shadow-caster-mask", error) : nullptr;
        if (!mask)
        {
            std::cerr << "error: " << error << '\n';
            return 1;
        }
        TestApp app;
        WindowsApplicationOptions options;
        options.captureFrame = [&]()
        {
            DirectionalShadowPassDX11 pass;
            if (!CheckShadowFrames(pass, shader, receiver, argv[2]) || !CheckMaskedShadow(pass, mask, argv[4]))
            {
                std::cerr << "error: shadow submission, output-state restoration, camera orbit or resize reuse failed\n";
                return false;
            }
            GRenderDevice->Shutdown();
            if (!IRenderDevice::CreateDevice(RendererType::DirectX11, CPlatform::MainScreen) ||
                !CheckShadowFrames(pass, shader, receiver, argv[2]) || !CheckMaskedShadow(pass, mask, argv[4]))
            {
                std::cerr << "error: Shadow Pass did not recover after DX11 device recreation\n";
                return false;
            }
            std::cout << "FBXViewerSwitchTest: shadow bounds, camera orbit, world transform, opacity cutoff, output state, resize and DX11 device recreation passed\n";
            return true;
        };
        return RunWindowsApplication("", options);
    }
    if (argc == 5 && std::wstring_view(argv[1]) == L"--animation")
    {
        if (!CheckSkeletalRuntime())
        {
            std::cerr << "error: skeletal runtime validation failed\n";
            return 1;
        }
        TestApp app;
        Aurora::WindowsApplicationOptions options;
        options.captureFrame = [&]()
        {
            using namespace Aurora;
            if (!CheckAnimationPreview(argv[2], argv[3], argv[4]))
            {
                std::cerr << "error: animation preview validation failed\n";
                return false;
            }
            GRenderDevice->Shutdown();
            if (!IRenderDevice::CreateDevice(RendererType::DirectX11, CPlatform::MainScreen) ||
                !CheckAnimationPreview(argv[2], argv[3], argv[4]))
            {
                std::cerr << "error: compute skinning pass did not recover after DX11 device recreation\n";
                return false;
            }
            std::cout << "FBXViewerSwitchTest: skeletal playback, directory matching, compute skinning, shadow/forward reuse and device recreation passed\n";
            return true;
        };
        return Aurora::RunWindowsApplication("", options);
    }
    if (argc == 6 && std::wstring_view(argv[1]) == L"--texture-drop")
    {
        TestApp app;
        Aurora::WindowsApplicationOptions options;
        options.captureFrame = [&]()
        {
            if (CheckTextureDrop(argv[2], argv[3], argv[4], argv[5]))
                return true;
            std::cerr << "error: material-slot texture drop test failed\n";
            return false;
        };
        return Aurora::RunWindowsApplication("", options);
    }
    if (argc == 6 && std::wstring_view(argv[1]) == L"--texture-routing")
    {
        TestApp app;
        Aurora::WindowsApplicationOptions options;
        options.captureFrame = [&]()
        {
            if (CheckTextureRouteSwitch(argv[2], argv[3], argv[4], argv[5]))
            {
                std::cout << "FBXViewerSwitchTest: preset cache, parameter changes and async route switching passed\n";
                return true;
            }
            std::cerr << "error: texture route switching or cache validation failed\n";
            return false;
        };
        return Aurora::RunWindowsApplication("", options);
    }
    if (argc < 4 || argc > 7)
    {
        std::cerr << "Usage: FBXViewerSwitchTest <cube.fbx> <transforms.fbx> <invalid.fbx> [textured.fbx [shader-pack [pbr.fbx]]]\n";
        return 2;
    }
    if (!CheckLocalFile(argv[1]))
    {
        std::cerr << "error: local file failed exact-read or size-limit checks\n";
        return 1;
    }

    std::shared_ptr<const Aurora::ShaderAssetDX11> asset;
    if (argc >= 6)
    {
        Aurora::ShaderAssetsDX11 shaders;
        std::string error;
        if (shaders.OpenPack(argv[5], error))
            asset = shaders.Load("preview-unlit", error);
        if (!asset)
        {
            std::cerr << "error: " << error << '\n';
            return 1;
        }
    }
    TestApp app;
    Aurora::WindowsApplicationOptions options;
    options.captureFrame = [&]()
    {
        using namespace Aurora;
        if (!CheckSwitching(argv[1], argv[2], argv[3], argc >= 5 ? argv[4] : L"") ||
            !CheckDeviceResources() || !CheckAssetMaterials(asset) ||
            (argc == 7 && !CheckPbrTextures(argv[6], argv[1])))
            return false;
        GRenderDevice->Shutdown();
        if (!IRenderDevice::CreateDevice(RendererType::DirectX11, CPlatform::MainScreen))
        {
            std::cerr << "error: DX11 device recreation failed\n";
            return false;
        }
        if (!CheckDeviceResources() || !CheckAssetMaterials(asset) ||
            (argc == 7 && !CheckPbrTextures(argv[6], argv[1])))
            return false;
        std::cout << "FBXViewerSwitchTest: texture and state readback passed before and after DX11 device recreation\n";
        if (asset)
            std::cout << "FBXViewerSwitchTest: asset material readback passed before and after DX11 device recreation\n";
        if (argc == 7)
            std::cout << "FBXViewerSwitchTest: shared-image color spaces and PBR resource switching passed\n";
        return true;
    };
    return Aurora::RunWindowsApplication("", options);
}
