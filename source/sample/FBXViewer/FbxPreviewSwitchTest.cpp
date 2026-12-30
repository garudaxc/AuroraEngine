#include "FbxPreviewSession.h"
#include "FbxPreview.h"

#include "Core/Application.h"
#include "Core/CVarConfig.h"
#if defined(USE_DX11)
#include "DX11/DX11Internal.h"
#include "DX11/DirectionalShadowDX11.h"
#include "DX11/FrameReadbackDX11.h"
#include "DX11/ShaderProgramDX11.h"
#include "DX11/SkinningPassDX11.h"
#endif
#include "PlatformWin.h"
#include "Render/Textures/AsyncBlockCompressor.h"
#include "Render/PostProcess/BloomPass.h"
#include "Render/Lighting/DiffuseSphericalHarmonics.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/Visibility/GpuDrivenScene.h"
#include "Render/PostProcess/HdrScene.h"
#include "Render/Visibility/HiZPass.h"
#include "Render/Textures/ManagedTexture.h"
#include "Render/PostProcess/PostProcess.h"
#include "Render/RHI/RayTracing.h"
#include "Render/Lighting/RtaoPass.h"
#include "Render/Characters/SkinningPass.h"
#include "Render/Environment/StudioEnvironment.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Render/Terrain/TerrainRenderer.h"
#include "Resource/FileSystem.h"
#include "Resource/PakFile.h"
#include "Resource/TextureSource.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include "Scene/TerrainComponent.h"
#include "Shader/Shader.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"
#if defined(USE_VULKAN)
#include "vulkan/VulkanShaderAssets.h"
#endif

#if defined(USE_DX11)
#include <d3dcompiler.h>
#include <d3d11_1.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>
#endif
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <thread>

namespace
{

#if defined(USE_DX11)
class TestApp : public Aurora::Application
{
public:
    TestApp() : Application("FBXViewerSwitchTest") {}
    bool OnInitApp() override { return true; }
    Aurora::RendererType GetPreferredRendererType() const override { return Aurora::RendererType::DirectX11; }
};
#endif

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

bool CheckShadowProjection(unsigned size = Aurora::DirectionalShadowPass::MapSize)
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

#if defined(USE_DX11)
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
#endif

bool CheckShadowFrames(Aurora::DirectionalShadowPass& pass,
    const std::shared_ptr<const Aurora::ShaderAsset>& shader,
    const std::shared_ptr<const Aurora::ShaderAsset>& receiverShader, const std::filesystem::path& modelPath)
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
            return DirectionalShadowFrame{};
        return frame;
    };
    ShaderProgram receiver;
    if (!receiver.Create(receiverShader, error))
        return false;
    using Scope = ShaderScope;
    auto view = receiver.MakeParameters(Scope::View);
    auto material = receiver.MakeParameters(Scope::Material);
    auto object = receiver.MakeParameters(Scope::Draw);
    DirectionalShadowReceiver binding;
    binding.Find(receiver);
    if (!binding || !view.Set(receiver.Find(Scope::View, "LightDirection"), Vector3f(0.5f, -0.7f, 1.0f)) ||
        !view.Set(receiver.Find(Scope::View, "LightColor"), Vector3f(1, 1, 1)) ||
        !view.Set(receiver.Find(Scope::View, "LightIntensity"), 1.0f) ||
        !object.Set(receiver.Find(Scope::Draw, "World"), Matrix4f::IDENTITY) ||
        !object.Set(receiver.Find(Scope::Draw, "NormalTransform"), Matrix4f::IDENTITY))
        return false;
    const auto capture = [&](const Vector3f& camera, DirectionalShadowFrame& shadow, FramePixels& image)
    {
        auto cameraView = Matrix4f::LookAtRH(camera);
        const auto cameraProjection = Matrix4f::PerspectiveFovRH(0.8f, float(width - 26) / (height - 34), 0.1f, 10.0f);
        if (!view.Set(receiver.Find(Scope::View, "ViewProjection"), cameraView * cameraProjection))
            return false;
        shadow = render();
        if (!shadow || !binding.Apply(view, material, shadow))
            return false;
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, Color::BLACK);
        return receiver.Draw(draw.draw, view, material, object) && ReadRenderFrame(image);
    };
    DirectionalShadowFrame first, orbited;
    FramePixels firstView, secondView;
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

#if defined(USE_DX11)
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
#endif

bool CheckMaskedShadow(Aurora::DirectionalShadowPass& pass,
    const std::shared_ptr<const Aurora::ShaderAsset>& shader, const std::filesystem::path& modelPath)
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
    desc.nFormat = Surface::FMT_R8G8B8A8;
    std::array<std::uint8_t, 16 * 4> texels{};
    for (std::size_t i = 0; i < 16; ++i)
    {
        texels[i * 4 + 0] = 255;
        texels[i * 4 + 1] = 255;
        texels[i * 4 + 2] = 255;
        texels[i * 4 + 3] = i < 12 ? 64 : 255; // Opacity ~0.25 to the left of U=0.75.
    }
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

#if defined(USE_DX11)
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
#endif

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

bool CheckComputeSkinningMath(Aurora::SkinningPass& pass,
    const std::shared_ptr<const Aurora::ShaderAsset>& shader)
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

    const auto shaders = std::filesystem::is_directory(shaderRoot)
        ? OpenShaderAssets(shaderRoot, {}, error)
        : OpenShaderAssets({}, shaderRoot, error);
    ShaderProgram program;
    const auto skinningShader = shaders ? shaders->Load(SkinningPass::ShaderId, error) : nullptr;
    if (!skinningShader ||
        !program.Create(shaders->Load("preview-unlit", error), error) || !program.Prepare(session.VertexFactory()))
    {
        std::cerr << "error: animation test shader failed: " << error << '\n';
        return false;
    }
    SkinningPass skinningPass;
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
    using Scope = ShaderScope;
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
    const auto casterShader = shaders->Load(DirectionalShadowPass::CasterShaderId, error);
    DirectionalShadowPass shadowPass;
    const AABB shadowEnvelope({-2, -2, -2}, {2, 2, 2});
    const auto readShadow = [&](std::vector<uint8_t>& mask)
    {
        const ShadowCasterDraw caster{makeDraw(), FbxViewer::PreviewModelMatrix(session.modelRotation)};
        const auto shadow = shadowPass.Render(casterShader, FbxViewer::TransformPreviewBounds(shadowEnvelope, caster.world),
            Vector3f::UNIT_Y, &caster, 1, error);
        return shadow && ReadShadowMask(*shadow.depth, mask);
    };
    const auto readFrame = [&](FramePixels& frame)
    {
        device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLACK);
        const auto world = FbxViewer::PreviewModelMatrix(session.modelRotation);
        return object.Set(program.Find(Scope::Draw, "World"), world) &&
            object.Set(program.Find(Scope::Draw, "NormalTransform"), world) &&
            program.Draw(makeDraw(), view, material, object) && ReadRenderFrame(frame);
    };
    FramePixels first, later;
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
    FramePixels rotated;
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

#if defined(USE_DX11)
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
#endif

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

bool CheckTextureArrayAndR16Rhi(const std::filesystem::path& shaderDir)
{
    using namespace Aurora;
    auto& device = *GRenderDevice;
    if (!device.SupportsTextureFormat(Surface::FMT_R16_UNORM))
    {
        std::cerr << "error: active render device does not support Surface::FMT_R16_UNORM\n";
        return false;
    }

    std::string error;
    const auto library = OpenShaderAssets(shaderDir, {}, error);
    const auto shaderAsset = library ? library->Load("rhi-texarray", error) : nullptr;
    if (!shaderAsset)
    {
        std::cerr << "error: failed to load rhi-texarray shader: " << error << '\n';
        return false;
    }

    CVertexFactory factory;
    const auto geometry = CreateUnlitTestTriangle(factory, true);
    ShaderProgram program;
    if (!geometry || !program.Create(shaderAsset, error) || !program.Prepare(factory))
    {
        std::cerr << "error: failed to create rhi-texarray program: " << error << '\n';
        return false;
    }

    const auto pHeightTex = program.FindShaderResource(ShaderValueType::Texture2D, "HeightTex");
    const auto pLayerArray = program.FindShaderResource(ShaderValueType::Texture2DArray, "LayerArray");
    const auto pClampSamp = program.FindShaderResource(ShaderValueType::Sampler, "LinearClamp");
    const auto pWrapSamp = program.FindShaderResource(ShaderValueType::Sampler, "LinearWrap");
    const auto pSliceIdx = program.Find(ShaderScope::Material, "SliceIndex");
    if (!pHeightTex || !pLayerArray || !pClampSamp || !pWrapSamp || !pSliceIdx)
    {
        std::cerr << "error: rhi-texarray shader resource reflection missing expected parameters\n";
        return false;
    }

    AsyncBlockCompressor pool(4, 16);

    // 1. ManagedTexture dynamic R16_UNORM heightmap + in-place UpdateTexture2D
    ManagedTexture heightTex;
    heightTex.SetDynamicGpuUpdate(true);
    heightTex.SetRetainCpuPayload(true);
    TextureTargetSpec hTarget;
    hTarget.width = 16;
    hTarget.height = 16;
    hTarget.targetFormat = Surface::FMT_R16_UNORM;
    hTarget.generateMips = false;

    heightTex.Request(std::make_shared<ConstantTextureSource>(std::array<float, 4>{0.25f, 0.0f, 0.0f, 1.0f}), hTarget, &pool);
    if (!heightTex.WaitReady(error) || !heightTex.ActiveTexture() ||
        heightTex.ActiveTexture()->GetDesc().nFormat != Surface::FMT_R16_UNORM)
    {
        std::cerr << "error: ManagedTexture R16_UNORM initial upload failed: " << error << '\n';
        return false;
    }
    Texture* initialHeightPtr = heightTex.OwnedTexture();

    // 2. ManagedTextureArray with 4 heterogeneous slices compressed on background workers to BC7_SRGB
    auto makeSolidProcedural = [](uint8_t r, uint8_t g, uint8_t b) -> ProceduralTexturePayloadFn {
        return [r, g, b](const TextureSourceSpec&, const TextureTargetSpec& target,
            TextureMipPayload& out, std::atomic<bool>& cancelled, std::string&) -> bool {
            if (cancelled.load(std::memory_order_relaxed))
                return false;
            const uint32 w = target.width > 0 ? target.width : 32u;
            const uint32 h = target.height > 0 ? target.height : 32u;
            std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
            for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i)
            {
                rgba[i * 4 + 0] = r;
                rgba[i * 4 + 1] = g;
                rgba[i * 4 + 2] = b;
                rgba[i * 4 + 3] = 255;
            }
            out.width = w;
            out.height = h;
            out.format = Surface::FMT_R8G8B8A8_SRGB;
            BuildRgba8MipChain(std::move(rgba), w, h, true, false, false, out.mips);
            out.mipLevels = static_cast<uint32>(out.mips.size());
            return true;
        };
    };

    TextureSourceSpec procGreenSpec;
    procGreenSpec.kind = TextureSourceKind::Procedural;
    procGreenSpec.proceduralRecipe = "rhi_test_green";
    TextureSourceSpec procYellowSpec;
    procYellowSpec.kind = TextureSourceKind::Procedural;
    procYellowSpec.proceduralRecipe = "rhi_test_yellow";

    std::vector<std::shared_ptr<ITextureSource>> slices = {
        std::make_shared<ConstantTextureSource>(std::array<float, 4>{1.0f, 0.0f, 0.0f, 1.0f}), // slice 0: red
        CreateTextureSourceFromSpec(procGreenSpec, makeSolidProcedural(0, 255, 0), false),      // slice 1: green
        std::make_shared<ConstantTextureSource>(std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}), // slice 2: dark (R=0,G=0)
        CreateTextureSourceFromSpec(procYellowSpec, makeSolidProcedural(255, 255, 0), false),   // slice 3: yellow
    };

    TextureTargetSpec arrTarget;
    arrTarget.width = 32;
    arrTarget.height = 32;
    arrTarget.targetFormat = device.SupportsTextureFormat(Surface::FMT_BC7_SRGB)
        ? Surface::FMT_BC7_SRGB : Surface::FMT_R8G8B8A8_SRGB;
    arrTarget.generateMips = true;
    arrTarget.isSrgb = true;

    ManagedTextureArray layerArray;
    layerArray.Request(slices, arrTarget, &pool);
    if (!layerArray.WaitReady(error) || !layerArray.ActiveTexture() ||
        layerArray.ActiveTexture()->GetType() != Texture::TP_2D_ARRAY)
    {
        std::cerr << "error: ManagedTextureArray GPU upload failed: " << error << '\n';
        return false;
    }

    const auto targetRt = device.CreateColorTarget(32, 32, Surface::FMT_R8G8B8A8);
    if (!targetRt)
    {
        std::cerr << "error: failed to create color target for Texture2DArray test\n";
        return false;
    }

    auto view = program.MakeParameters(ShaderScope::View);
    auto object = program.MakeParameters(ShaderScope::Draw);
    auto material = program.MakeParameters(ShaderScope::Material);
    constexpr SamplerDesc clampSamp{TextureFilter::Linear, TextureAddress::Clamp};
    constexpr SamplerDesc wrapSamp{TextureFilter::Linear, TextureAddress::Wrap};
    if (!material.SetTexture(pHeightTex, heightTex.ActiveTexture()) ||
        !material.SetTexture(pLayerArray, layerArray.ActiveTexture()) ||
        !material.SetSampler(pClampSamp, &clampSamp) ||
        !material.SetSampler(pWrapSamp, &wrapSamp))
    {
        std::cerr << "error: failed to bind Texture2DArray / R16_UNORM resources to ShaderProgram\n";
        return false;
    }
    // Type mismatch check: binding a 2D texture to Texture2DArray parameter must fail.
    if (material.SetTexture(pLayerArray, heightTex.ActiveTexture()) ||
        material.SetTexture(pHeightTex, layerArray.ActiveTexture()))
    {
        std::cerr << "error: ShaderProgram::SetTexture failed to reject mismatched Texture2D/Texture2DArray types\n";
        return false;
    }

    const RenderOperator draw(geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &factory);
    const auto renderAndVerify = [&](float sliceIndex, uint8_t expR, uint8_t expG, uint8_t expB) -> bool {
        if (!material.Set(pSliceIdx, sliceIndex))
            return false;
        RenderPassDesc pass{};
        pass.colorTarget = targetRt.get();
        pass.clearColor = true;
        pass.clearColorValue = Color::BLACK;
        pass.viewportWidth = 32;
        pass.viewportHeight = 32;
        pass.resetBlendState = true;
        {
            ScopedRenderPass scope(device, pass);
            if (!scope)
                return false;
            device.SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            if (!program.Draw(draw, view, material, object))
                return false;
        }
        std::vector<uint8_t> rgba(32u * 32u * 4u, 0u);
        if (!device.ReadTexture2D(*targetRt, rgba.data(), rgba.size()))
            return false;
        const size_t center = (16u * 32u + 16u) * 4u;
        const int dr = std::abs(int(rgba[center + 0]) - int(expR));
        const int dg = std::abs(int(rgba[center + 1]) - int(expG));
        const int db = std::abs(int(rgba[center + 2]) - int(expB));
        if (dr > 8 || dg > 8 || db > 6)
        {
            std::cerr << "error: rhi-texarray slice " << sliceIndex << " readback ("
                      << int(rgba[center + 0]) << "," << int(rgba[center + 1]) << "," << int(rgba[center + 2])
                      << ") expected (" << int(expR) << "," << int(expG) << "," << int(expB) << ")\n";
            return false;
        }
        return true;
    };

    // Initial height 0.25 -> B ~= 64 across all 4 slices
    if (!renderAndVerify(0.0f, 255, 0, 64) ||
        !renderAndVerify(1.0f, 0, 255, 64) ||
        !renderAndVerify(2.0f, 0, 0, 64) ||
        !renderAndVerify(3.0f, 255, 255, 64))
        return false;

    // Now update R16_UNORM heightmap in-place to 0.75 -> must reuse the same GPU texture object and yield B ~= 191
    heightTex.Request(std::make_shared<ConstantTextureSource>(std::array<float, 4>{0.75f, 0.0f, 0.0f, 1.0f}), hTarget, &pool);
    if (!heightTex.WaitReady(error) || heightTex.OwnedTexture() != initialHeightPtr)
    {
        std::cerr << "error: ManagedTexture dynamic R16_UNORM did not update GPU texture in-place: " << error << '\n';
        return false;
    }
    if (!renderAndVerify(0.0f, 255, 0, 191) ||
        !renderAndVerify(1.0f, 0, 255, 191))
        return false;

    pool.Shutdown();
    return true;
}

bool CheckIndirectAndComputeMipRhi(const std::filesystem::path& shaderDir)
{
    using namespace Aurora;
    auto& device = *GRenderDevice;
    const RenderDeviceCaps caps = device.GetCapabilities();
    if (!caps.compute || !caps.drawIndirect || caps.maxTexture2DSize < 4096u)
    {
        std::cerr << "error: RenderDeviceCaps missing expected compute/drawIndirect support\n";
        return false;
    }

    std::string error;
    const auto library = OpenShaderAssets(shaderDir, {}, error);
    const auto hizCopyAsset = library ? library->Load("hiz-copy", error) : nullptr;
    const auto hizDownAsset = library ? library->Load("hiz-downsample", error) : nullptr;
    const auto clearAsset = library ? library->Load("gpu-cull-clear", error) : nullptr;
    const auto instPbrAsset = library ? library->Load("forward-pbr-instanced", error) : nullptr;
    if (!hizCopyAsset || !hizDownAsset || !clearAsset || !instPbrAsset)
    {
        std::cerr << "error: failed to load M2.1 RHI test shaders: " << error << '\n';
        return false;
    }

    const auto hizCopyCs = device.CreateShaderStage(ShaderStage::Compute, "hiz-copy:CS",
        hizCopyAsset->compute.bytecode.data(), hizCopyAsset->compute.bytecode.size());
    const auto hizDownCs = device.CreateShaderStage(ShaderStage::Compute, "hiz-downsample:CS",
        hizDownAsset->compute.bytecode.data(), hizDownAsset->compute.bytecode.size());
    const auto clearCs = device.CreateShaderStage(ShaderStage::Compute, "gpu-cull-clear:CS",
        clearAsset->compute.bytecode.data(), clearAsset->compute.bytecode.size());
    if (!hizCopyCs || !hizDownCs || !clearCs)
    {
        std::cerr << "error: failed to create M2.1 compute shaders\n";
        return false;
    }

    // 1. Odd-dimension depth target (33x19) -> multi-mip R32F compute texture (17x10, 5 mips)
    constexpr uint32 depthW = 33u;
    constexpr uint32 depthH = 19u;
    constexpr uint32 hizW = (depthW + 1u) / 2u;  // 17
    constexpr uint32 hizH = (depthH + 1u) / 2u;  // 10
    const auto depthRt = device.CreateDepthTarget(depthW, depthH, Surface::FMT_D32F);
    Texture::Desc hizDesc{};
    hizDesc.nWidth = hizW;
    hizDesc.nHeight = hizH;
    hizDesc.nDepth = 1;
    hizDesc.nMipLevels = 0; // auto full chain -> 5 mips
    hizDesc.nFormat = Surface::FMT_R32F;
    hizDesc.nUsage = Surface::USAGE_DEFAULT;
    const auto hizTex = device.CreateComputeTexture(hizDesc);
    if (!depthRt || !hizTex || hizTex->GetDesc().nMipLevels != 5u)
    {
        std::cerr << "error: failed to create depth target or 5-mip R32F Hi-Z compute texture\n";
        return false;
    }

    // Clear depth target in a depth-only render pass to 0.42f.
    {
        RenderPassDesc depthPass{};
        depthPass.depthTarget = depthRt.get();
        depthPass.clearDepth = true;
        depthPass.clearDepthValue = 0.42f;
        depthPass.viewportWidth = depthW;
        depthPass.viewportHeight = depthH;
        depthPass.debugName = "M21DepthClear";
        ScopedRenderPass scope(device, depthPass);
        if (!scope)
        {
            std::cerr << "error: depth-only render pass failed\n";
            return false;
        }
    }

    struct HiZCb { uint32 srcW, srcH, dstW, dstH; };
    const auto hizCb = device.CreateBuffer({sizeof(HiZCb), 0, GPUBufferUsage::Dynamic, GPU_BUFFER_BIND_CONSTANT});
    if (!hizCb)
        return false;

    // Copy depth -> Hi-Z mip 0
    {
        const HiZCb params{depthW, depthH, hizW, hizH};
        if (!device.UpdateBuffer(*hizCb, &params, sizeof(params)))
            return false;
        const ComputeBufferBinding cbs[]{{0, hizCb.get()}};
        const ComputeTextureBinding srvs[]{{0, {depthRt.get(), TextureView::kAllMips}}};
        const ComputeRWTextureBinding uavs[]{{0, hizTex.get(), 0u}};
        ComputeDispatchDesc d{};
        d.shader = hizCopyCs.get();
        d.constantBuffers = cbs; d.constantCount = 1;
        d.srvTextures = srvs; d.srvTextureCount = 1;
        d.uavTextures = uavs; d.uavTextureCount = 1;
        d.groupCountX = (hizW + 7u) / 8u;
        d.groupCountY = (hizH + 7u) / 8u;
        d.groupCountZ = 1;
        d.recordInFrame = true;
        d.debugName = "M21HiZCopy";
        if (!device.DispatchCompute(d))
        {
            std::cerr << "error: hiz-copy compute dispatch failed\n";
            return false;
        }
    }

    // Downsample mip 0 -> 1 -> 2 -> 3 -> 4 (testing per-mip SRV/UAV views & Vulkan per-mip barriers)
    uint32 prevW = hizW;
    uint32 prevH = hizH;
    for (uint32 mip = 1; mip < hizTex->GetDesc().nMipLevels; ++mip)
    {
        const uint32 dstW = (std::max)(1u, hizW >> mip);
        const uint32 dstH = (std::max)(1u, hizH >> mip);
        const HiZCb params{prevW, prevH, dstW, dstH};
        if (!device.UpdateBuffer(*hizCb, &params, sizeof(params)))
            return false;
        const ComputeBufferBinding cbs[]{{0, hizCb.get()}};
        const ComputeTextureBinding srvs[]{{0, {hizTex.get(), mip - 1u}}};
        const ComputeRWTextureBinding uavs[]{{0, hizTex.get(), mip}};
        ComputeDispatchDesc d{};
        d.shader = hizDownCs.get();
        d.constantBuffers = cbs; d.constantCount = 1;
        d.srvTextures = srvs; d.srvTextureCount = 1;
        d.uavTextures = uavs; d.uavTextureCount = 1;
        d.groupCountX = (dstW + 7u) / 8u;
        d.groupCountY = (dstH + 7u) / 8u;
        d.groupCountZ = 1;
        d.recordInFrame = true;
        d.debugName = "M21HiZDownsample";
        if (!device.DispatchCompute(d))
        {
            std::cerr << "error: hiz-downsample compute dispatch failed at mip " << mip << '\n';
            return false;
        }
        prevW = dstW;
        prevH = dstH;
    }

    // Readback mip 0 of hizTex and confirm all texels (including odd edges) match ~0.42f.
    std::vector<float> hizMip0(size_t(hizW) * hizH, 0.0f);
    if (!device.ReadTexture2D(*hizTex, hizMip0.data(), hizMip0.size() * sizeof(float)))
    {
        std::cerr << "error: ReadTexture2D failed on multi-mip R32F compute texture\n";
        return false;
    }
    for (size_t i = 0; i < hizMip0.size(); ++i)
    {
        if (std::fabs(hizMip0[i] - 0.42f) > 1e-3f)
        {
            std::cerr << "error: Hi-Z mip0 texel " << i << " = " << hizMip0[i] << ", expected 0.42\n";
            return false;
        }
    }

    // 2. ExecuteShaderDrawIndirect + ShaderProgram::DrawIndirect + gpu-cull-clear verification
    CVertexFactory geomFactory;
    geomFactory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0, 0, 0});
    geomFactory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0, 0, 0});
    geomFactory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TANGENT, 0, 0, 0});
    geomFactory.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0, 0, 0});
    geomFactory.mStride = 12 * sizeof(float);

    CVertexFactory instFactory;
    instFactory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0, 0, 0});
    instFactory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0, 0, 0});
    instFactory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TANGENT, 0, 0, 0});
    instFactory.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0, 0, 0});
    instFactory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TEXCOORD, 1, 1, 1});
    instFactory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TEXCOORD, 2, 1, 1});
    instFactory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TEXCOORD, 3, 1, 1});
    instFactory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_COLOR, 0, 1, 1});
    instFactory.mStride = 12 * sizeof(float);
    instFactory.mInstanceStride = sizeof(GpuInstanceData);

    CGeometry tri(3, 1);
    const float triPos[] = {-1.0f, 1.0f, 0.5f, 3.0f, 1.0f, 0.5f, -1.0f, -3.0f, 0.5f};
    const float triNrm[] = {0, 0, 1, 0, 0, 1, 0, 0, 1};
    const float triTan[] = {1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1};
    const float triUv[] = {0, 0, 2, 0, 0, 2};
    const uint32 triIdx[] = {0, 1, 2};
    std::memcpy(tri.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), triPos, sizeof(triPos));
    std::memcpy(tri.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3), triNrm, sizeof(triNrm));
    std::memcpy(tri.AddStream(Vertex::USAGE_TANGENT, Vertex::TYPE_FLOAT4), triTan, sizeof(triTan));
    std::memcpy(tri.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), triUv, sizeof(triUv));
    std::memcpy(tri.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), triIdx, sizeof(triIdx));
    const auto geom = device.CreateGeometryBuffer(&tri, &geomFactory, GeometryBufferDesc{true, false});

    std::array<GpuInstanceData, 2> instData{};
    // Slot 0: off-screen green
    instData[0].row0[3] = 20.0f;
    instData[0].color[0] = 0.0f; instData[0].color[1] = 1.0f; instData[0].color[2] = 0.0f; instData[0].color[3] = 1.0f;
    // Slot 1: centered red (selected via instanceBufferByteOffset = 64)
    instData[1].color[0] = 1.0f; instData[1].color[1] = 0.0f; instData[1].color[2] = 0.0f; instData[1].color[3] = 1.0f;

    const auto instBuf = device.CreateBuffer(
        {static_cast<uint32>(sizeof(instData)), 0, GPUBufferUsage::Default,
         GPU_BUFFER_BIND_VERTEX | GPU_BUFFER_BIND_UNORDERED_ACCESS, GPUBufferViewType::Raw},
        instData.data());

    std::array<DrawIndexedIndirectArgs, 2> args{};
    args[0] = {3u, 1u, 0u, 0, 0u};
    args[1] = {3u, 1u, 0u, 0, 0u};
    const auto argsBuf = device.CreateBuffer(
        {static_cast<uint32>(sizeof(args)), 0, GPUBufferUsage::Default,
         GPU_BUFFER_BIND_INDIRECT_ARGS | GPU_BUFFER_BIND_UNORDERED_ACCESS | GPU_BUFFER_BIND_SHADER_RESOURCE,
         GPUBufferViewType::Raw},
        args.data());
    std::array<uint32, 16> initialStats{};
    initialStats.fill(77u);
    const auto statsBuf = device.CreateBuffer(
        {static_cast<uint32>(sizeof(initialStats)), 0, GPUBufferUsage::Default,
         GPU_BUFFER_BIND_UNORDERED_ACCESS | GPU_BUFFER_BIND_SHADER_RESOURCE, GPUBufferViewType::Raw},
        initialStats.data());

    ShaderProgram instProgram;
    const auto colorRt = device.CreateColorTarget(32, 32, Surface::FMT_R8G8B8A8);
    constexpr uint32 whitePx = 0xFFFFFFFFu;
    Texture::Desc whiteDesc{1, 1, 1, 1, Surface::FMT_R8G8B8A8, Surface::USAGE_DEFAULT, 0, 0};
    const auto whiteTex = device.CreateTexture2D(whiteDesc, {&whitePx, 4, 4});
    if (!geom || !instBuf || !argsBuf || !statsBuf || !colorRt || !whiteTex ||
        !instProgram.Create(instPbrAsset, error) || !instProgram.Prepare(instFactory))
    {
        std::cerr << "error: failed to set up indirect draw test resources: " << error << '\n';
        return false;
    }

    auto view = instProgram.MakeParameters(ShaderScope::View);
    auto material = instProgram.MakeParameters(ShaderScope::Material);
    auto object = instProgram.MakeParameters(ShaderScope::Draw);
    if (auto p = instProgram.Find(ShaderScope::View, "ViewProjection")) view.Set(p, Matrix4f::IDENTITY);
    if (auto p = instProgram.Find(ShaderScope::View, "RenderVizMode")) view.Set(p, static_cast<float>(RenderVisualizationMode::BaseColor));
    if (auto p = instProgram.Find(ShaderScope::Draw, "World")) object.Set(p, Matrix4f::IDENTITY);
    if (auto p = instProgram.Find(ShaderScope::Material, "UseMaterialFactors")) material.Set(p, 1.0f);
    if (auto p = instProgram.Find(ShaderScope::Material, "BaseColorFactor")) material.Set(p, Vector4f(1, 1, 1, 1));
    if (auto p = instProgram.FindShaderResource(ShaderValueType::Texture2D, "BaseTexture")) material.SetTexture(p, whiteTex.get());
    if (auto p = instProgram.FindShaderResource(ShaderValueType::Texture2D, "NormalMap")) material.SetTexture(p, whiteTex.get());
    if (auto p = instProgram.FindShaderResource(ShaderValueType::Texture2D, "OrmMap")) material.SetTexture(p, whiteTex.get());
    if (auto p = instProgram.FindShaderResource(ShaderValueType::Texture2D, "EmissiveMap")) material.SetTexture(p, whiteTex.get());
    constexpr SamplerDesc clampSamp{TextureFilter::Point, TextureAddress::Clamp};
    if (auto p = instProgram.FindShaderResource(ShaderValueType::Sampler, "BaseSampler")) material.SetSampler(p, &clampSamp);

    IndirectDrawDesc drawDesc{};
    drawDesc.geometryBuffer = geom.get();
    drawDesc.instanceBuffer = instBuf.get();
    drawDesc.instanceBufferByteOffset = sizeof(GpuInstanceData); // select instance 1 (red)
    drawDesc.indirectArgsBuffer = argsBuf.get();
    drawDesc.indirectArgsOffset = sizeof(DrawIndexedIndirectArgs); // select args slot 1
    drawDesc.vertexFactory = &instFactory;
    drawDesc.primType = RenderOperator::PT_TRIANGLELIST;
    drawDesc.debugName = "M21IndirectRed";

    auto drawAndSampleCenter = [&](uint8_t& outR, uint8_t& outG, uint8_t& outB) -> bool {
        RenderPassDesc pass{};
        pass.colorTarget = colorRt.get();
        pass.clearColor = true;
        pass.clearColorValue = Color::BLACK;
        pass.viewportWidth = 32;
        pass.viewportHeight = 32;
        pass.resetBlendState = true;
        {
            ScopedRenderPass scope(device, pass);
            if (!scope)
                return false;
            device.SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
            device.SetDepthStencilState(DepthStencilDesc{false, false, CompareFunc::Always, false});
            if (!instProgram.DrawIndirect(drawDesc, view, material, object))
                return false;
        }
        std::vector<uint8_t> rgba(32u * 32u * 4u, 0u);
        if (!device.ReadTexture2D(*colorRt, rgba.data(), rgba.size()))
            return false;
        const size_t c = (16u * 32u + 16u) * 4u;
        outR = rgba[c + 0]; outG = rgba[c + 1]; outB = rgba[c + 2];
        return true;
    };

    uint8_t r = 0, g = 0, b = 0;
    if (!drawAndSampleCenter(r, g, b) || r < 240 || g > 10 || b > 10)
    {
        std::cerr << "error: DrawIndirect with instanceCount=1 produced ("
                  << int(r) << "," << int(g) << "," << int(b) << "), expected red\n";
        return false;
    }

    // Dispatch gpu-cull-clear to zero instanceCount & stats on GPU, then verify DrawIndirect draws 0 pixels.
    struct ClearCb { uint32 argCount, clearStats, pad0, pad1; };
    const ClearCb clearParams{2u, 1u, 0u, 0u};
    const auto clearCb = device.CreateBuffer({sizeof(ClearCb), 0, GPUBufferUsage::Dynamic, GPU_BUFFER_BIND_CONSTANT}, &clearParams);
    if (!clearCb)
        return false;
    {
        const ComputeBufferBinding cbs[]{{0, clearCb.get()}};
        const ComputeRWBufferBinding uavs[]{{0, argsBuf.get()}, {1, statsBuf.get()}};
        ComputeDispatchDesc d{};
        d.shader = clearCs.get();
        d.constantBuffers = cbs; d.constantCount = 1;
        d.uavBuffers = uavs; d.uavBufferCount = 2;
        d.groupCountX = 1; d.groupCountY = 1; d.groupCountZ = 1;
        d.recordInFrame = true;
        d.debugName = "M21GpuCullClear";
        if (!device.DispatchCompute(d))
        {
            std::cerr << "error: gpu-cull-clear compute dispatch failed\n";
            return false;
        }
    }

    if (!drawAndSampleCenter(r, g, b) || r > 2 || g > 2 || b > 2)
    {
        std::cerr << "error: DrawIndirect after gpu-cull-clear produced ("
                  << int(r) << "," << int(g) << "," << int(b) << "), expected black\n";
        return false;
    }

    std::array<DrawIndexedIndirectArgs, 2> clearedArgs{};
    std::array<uint32, 16> clearedStats{};
    if (!device.ReadBuffer(*argsBuf, clearedArgs.data(), sizeof(clearedArgs)) ||
        !device.ReadBuffer(*statsBuf, clearedStats.data(), sizeof(clearedStats)) ||
        clearedArgs[0].instanceCount != 0u || clearedArgs[1].instanceCount != 0u ||
        clearedArgs[1].indexCountPerInstance != 3u || clearedStats[0] != 0u || clearedStats[15] != 0u)
    {
        std::cerr << "error: gpu-cull-clear readback mismatch\n";
        return false;
    }

    // 3. M2.3 Full GPU Driven Pipeline Test:
    //    Odd-dimension Hi-Z (1003x617) with near occluder wall + 100,000 instances (80k behind wall, 10k off-frustum, 10k visible)
    {
        HiZPass hizPass;
        GpuDrivenScene gpuScene;
        const auto depthAsset = library->Load(DirectionalShadowPass::CasterShaderId, error);
        if (!hizPass.Initialize(*library, error) || !gpuScene.Initialize(*library, error) || !depthAsset)
        {
            std::cerr << "error: M2.3 HiZPass / GpuDrivenScene init failed: " << error << '\n';
            return false;
        }

        // Build a simple near-camera occluder wall covering the view in world space (Y = 12, X in [-30, 30], Z in [-10, 20]).
        CVertexFactory wallVf;
        wallVf.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0, 0, 0});
        wallVf.mStride = 3 * sizeof(float);
        CGeometry wallGeom(4, 2);
        const float wallPos[] = {
            -30.0f, 12.0f, -10.0f,
             30.0f, 12.0f, -10.0f,
             30.0f, 12.0f,  20.0f,
            -30.0f, 12.0f,  20.0f,
        };
        const uint32 wallIdx[] = {0, 1, 2, 0, 2, 3};
        std::memcpy(wallGeom.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), wallPos, sizeof(wallPos));
        std::memcpy(wallGeom.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), wallIdx, sizeof(wallIdx));
        const auto wallBuf = device.CreateGeometryBuffer(&wallGeom, &wallVf, GeometryBufferDesc{true, false});
        ShaderProgram wallProg;
        if (!wallBuf || !wallProg.Create(depthAsset, error) || !wallProg.Prepare(wallVf))
        {
            std::cerr << "error: M2.3 occluder wall setup failed: " << error << '\n';
            return false;
        }
        auto wallView = wallProg.MakeParameters(ShaderScope::View);
        auto wallMat = wallProg.MakeParameters(ShaderScope::Material);
        auto wallObj = wallProg.MakeParameters(ShaderScope::Draw);
        const auto pWallVp = wallProg.Find(ShaderScope::View, "ShadowWorldToClip");
        const auto pWallWorld = wallProg.Find(ShaderScope::Draw, "World");

        constexpr uint32 oddW = 1003u;
        constexpr uint32 oddH = 617u;
        const float oddAspect = static_cast<float>(oddW) / static_cast<float>(oddH);
        const Vector3f camEye(0.0f, 0.0f, 2.0f);
        const Matrix4f camView = Matrix4f::LookAtRH(camEye, Vector3f(0.0f, 50.0f, 2.0f), Vector3f::UNIT_Z);
        const Matrix4f camProj = Matrix4f::PerspectiveFovRH(Mathf::PI / 3.0f, oddAspect, 0.2f, 500.0f);
        Matrix4f camVp;
        MatrixMultiply(camVp, camView, camProj);

        if (!hizPass.BeginDepthPrepass(oddW, oddH, error))
        {
            std::cerr << "error: M2.3 BeginDepthPrepass failed: " << error << '\n';
            return false;
        }
        device.SetRasterizerState(RasterizerDesc{false, CullMode::None, FillMode::Solid});
        wallView.Set(pWallVp, camVp);
        wallObj.Set(pWallWorld, Matrix4f::IDENTITY);
        RenderOperator wallOp(wallBuf.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 6, &wallVf);
        if (!wallProg.Draw(wallOp, wallView, wallMat, wallObj))
        {
            hizPass.EndDepthPrepass();
            std::cerr << "error: M2.3 occluder wall depth draw failed\n";
            return false;
        }
        hizPass.EndDepthPrepass();
        if (!hizPass.BuildPyramid(error))
        {
            std::cerr << "error: M2.3 BuildPyramid failed: " << error << '\n';
            return false;
        }

        // Verify odd-dimension Hi-Z pyramid covers occluder wall without underestimating depth.
        std::vector<uint8_t> hizRgba;
        uint32 expW = 0, expH = 0;
        float minD = 1.0f, maxD = 0.0f;
        if (!hizPass.ExportDepthOrMipRgba8(0, hizRgba, expW, expH, minD, maxD, error) ||
            expW != (oddW + 1u) / 2u || expH != (oddH + 1u) / 2u || minD >= 0.99f)
        {
            std::cerr << "error: M2.3 Hi-Z export check failed (minD=" << minD << ", maxD=" << maxD << ")\n";
            return false;
        }

        // Build 100,000 instances:
        //   80,000 behind the occluder wall (Y in [25, 105], X in [-12, 12], Z in [-2, 6])
        //   10,000 behind camera (Y in [-80, -20], guaranteed frustum-culled)
        //   10,000 in front of the wall (Y in [4, 10], X in [-2.5, 2.5], Z in [0, 4], guaranteed visible)
        InstanceComponent instComp;
        std::vector<InstanceRecord> recs;
        recs.reserve(100000u);
        for (uint32 i = 0; i < 80000u; ++i)
        {
            InstanceRecord rec;
            const float fx = static_cast<float>(i % 200u) / 199.0f;
            const float fy = static_cast<float>((i / 200u) % 200u) / 199.0f;
            const float fz = static_cast<float>(i / 40000u);
            rec.position = Vector3f(-10.0f + fx * 20.0f, 30.0f + fy * 70.0f, -1.0f + fz * 5.0f);
            rec.scale = Vector3f(0.35f, 0.35f, 0.35f);
            recs.push_back(rec);
        }
        for (uint32 i = 0; i < 10000u; ++i)
        {
            InstanceRecord rec;
            const float fx = static_cast<float>(i % 100u) / 99.0f;
            const float fy = static_cast<float>(i / 100u) / 99.0f;
            rec.position = Vector3f(-15.0f + fx * 30.0f, -80.0f + fy * 50.0f, 2.0f);
            rec.scale = Vector3f(0.35f, 0.35f, 0.35f);
            recs.push_back(rec);
        }
        for (uint32 i = 0; i < 10000u; ++i)
        {
            InstanceRecord rec;
            const float fx = static_cast<float>(i % 100u) / 99.0f;
            const float fy = static_cast<float>(i / 100u) / 99.0f;
            rec.position = Vector3f(-2.0f + fx * 4.0f, 4.0f + fy * 5.0f, 1.5f);
            rec.scale = Vector3f(0.25f, 0.25f, 0.25f);
            recs.push_back(rec);
        }
        instComp.SetExplicitInstances(std::move(recs));
        instComp.EnsureGenerated(AABB(Vector3f(-0.5f, -0.5f, -0.5f), Vector3f(0.5f, 0.5f, 0.5f)));

        GpuDrivenNodeInput nodeIn{};
        nodeIn.nodeId = 42u;
        nodeIn.world = Matrix4f::IDENTITY;
        nodeIn.instances = &instComp;
        nodeIn.mesh.meshKey = "m23_test_rock";
        nodeIn.mesh.geometry = geom.get();
        nodeIn.mesh.localBoundingSphere = Vector4f(0.0f, 0.0f, 0.0f, 0.87f);
        nodeIn.mesh.subMeshes.push_back(GpuDrivenSubMeshDesc{0, 0u, 3u, -1});
        nodeIn.mesh.lods.push_back(GpuDrivenLodDesc{0u, 1u, 0.25f});

        if (!gpuScene.SyncInputs({nodeIn}, error))
        {
            std::cerr << "error: M2.3 SyncInputs failed: " << error << '\n';
            return false;
        }
        if (!gpuScene.ExecuteCulling(GpuDrivenScene::CullPassKind::MainView,
                camVp, camEye, Mathf::PI / 3.0f, 0.2f,
                hizPass.PyramidTexture(), hizPass.HiZWidth(), hizPass.HiZHeight(), hizPass.MipCount(),
                true, error))
        {
            std::cerr << "error: M2.3 ExecuteCulling (occluded) failed: " << error << '\n';
            return false;
        }
        gpuScene.UpdateStatsReadback(true);
        const auto sOcc = gpuScene.GetLastFrameStats();
        if (sOcc.counters.totalInstances != 100000u ||
            sOcc.counters.instancesCulledFrustum < 9500u ||
            sOcc.counters.instancesCulledHiZ < 70000u ||
            sOcc.counters.visibleTotal < 9500u ||
            sOcc.counters.overflowDropped != 0u)
        {
            std::cerr << "error: M2.3 occluded culling counters unexpected: total=" << sOcc.counters.totalInstances
                      << " frustum=" << sOcc.counters.instancesCulledFrustum
                      << " hiz=" << sOcc.counters.instancesCulledHiZ
                      << " visible=" << sOcc.counters.visibleTotal
                      << " overflow=" << sOcc.counters.overflowDropped << '\n';
            return false;
        }

        // Top-down aerial camera with empty depth prepass -> zero Hi-Z false culls!
        const Vector3f topEye(0.0f, 55.0f, 180.0f);
        const Matrix4f topView = Matrix4f::LookAtRH(topEye, Vector3f(0.0f, 55.0f, 0.0f), Vector3f::UNIT_Y);
        const Matrix4f topProj = Matrix4f::PerspectiveFovRH(Mathf::PI / 2.5f, oddAspect, 1.0f, 600.0f);
        Matrix4f topVp;
        MatrixMultiply(topVp, topView, topProj);

        if (!hizPass.BeginDepthPrepass(oddW, oddH, error))
            return false;
        hizPass.EndDepthPrepass();
        if (!hizPass.BuildPyramid(error))
            return false;
        if (!gpuScene.ExecuteCulling(GpuDrivenScene::CullPassKind::MainView,
                topVp, topEye, Mathf::PI / 2.5f, 1.0f,
                hizPass.PyramidTexture(), hizPass.HiZWidth(), hizPass.HiZHeight(), hizPass.MipCount(),
                true, error))
        {
            std::cerr << "error: M2.3 ExecuteCulling (top-down) failed: " << error << '\n';
            return false;
        }
        gpuScene.UpdateStatsReadback(true);
        const auto sTop = gpuScene.GetLastFrameStats();
        if (sTop.counters.instancesCulledHiZ != 0u || sTop.counters.visibleTotal < 88000u ||
            sTop.counters.overflowDropped != 0u)
        {
            std::cerr << "error: M2.3 top-down culling counters unexpected: hiz=" << sTop.counters.instancesCulledHiZ
                      << " visible=" << sTop.counters.visibleTotal << '\n';
            return false;
        }
        std::cout << "M2.3 GPU culling check passed: occluded_hiz=" << sOcc.counters.instancesCulledHiZ
                  << "/100000, occluded_vis=" << sOcc.counters.visibleTotal
                  << ", topdown_hiz=" << sTop.counters.instancesCulledHiZ
                  << ", topdown_vis=" << sTop.counters.visibleTotal << '\n';
    }

    return true;
}

#if defined(USE_DX11)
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
#endif

bool CheckCompressedTextureMipsUpload(Aurora::IRenderDevice& device)
{
    using namespace Aurora;
    const Surface::Format formats[]{
        Surface::FMT_BC1_UNORM,
        Surface::FMT_BC1_SRGB,
        Surface::FMT_BC4_UNORM,
        Surface::FMT_BC5_UNORM,
        Surface::FMT_BC7_UNORM,
        Surface::FMT_BC7_SRGB,
    };
    for (const auto fmt : formats)
    {
        if (!device.SupportsTextureFormat(fmt))
        {
            std::cerr << "error: GPU backend does not report support for BC format " << static_cast<int>(fmt) << '\n';
            return false;
        }
        std::vector<std::vector<uint8_t>> storage(4);
        std::array<Texture::InitialData, 4> mips{};
        for (uint32_t m = 0; m < 4; ++m)
        {
            const uint32_t dim = (std::max)(1u, 8u >> m);
            const size_t bytes = Surface::ComputeMipSize(fmt, dim, dim);
            storage[m].assign(bytes, 0x55);
            const uint32_t blocksX = (dim + 3u) / 4u;
            mips[m] = {storage[m].data(), bytes, blocksX * Surface::GetBlockBytes(fmt)};
        }
        Texture::Desc desc{};
        desc.nWidth = 8;
        desc.nHeight = 8;
        desc.nDepth = 1;
        desc.nMipLevels = 4;
        desc.nFormat = fmt;
        desc.nUsage = Surface::USAGE_DEFAULT;
        auto tex = device.CreateTexture2DMips(desc, mips.data(), mips.size(), false);
        if (!tex || tex->GetDesc().nMipLevels != 4 || tex->GetDesc().nFormat != fmt)
        {
            std::cerr << "error: CreateTexture2DMips failed for BC format " << static_cast<int>(fmt) << '\n';
            return false;
        }
    }
    // Also verify automatic mipmap generation for uncompressed RGBA8.
    std::vector<uint8_t> rgba(16u * 16u * 4u, 200);
    Texture::Desc desc{};
    desc.nWidth = 16;
    desc.nHeight = 16;
    desc.nDepth = 1;
    desc.nMipLevels = 0;
    desc.nFormat = Surface::FMT_R8G8B8A8_SRGB;
    desc.nUsage = Surface::USAGE_DEFAULT;
    Texture::InitialData init{rgba.data(), rgba.size(), 16u * 4u};
    auto mipped = device.CreateTexture2DMips(desc, &init, 1, true);
    if (!mipped || mipped->GetDesc().nMipLevels != 5)
    {
        std::cerr << "error: CreateTexture2DMips auto-gen failed for RGBA8_SRGB 16x16\n";
        return false;
    }
    return true;
}

bool CheckTerrainCdlodRendering(const std::filesystem::path& shaderRoot)
{
    using namespace Aurora;
    using nlohmann::json;

    if (!GRenderDevice)
        return false;

    std::string error;
    const auto assets = OpenShaderAssets(shaderRoot, {}, error);
    StudioEnvironment environment;
    HdrScene hdrScene;
    TerrainRenderer terrainRenderer;
    DirectionalShadowPass shadowPass(512u);
    if (!assets || !environment.Create(error) || !environment.Radiance() ||
        !hdrScene.Create(*assets, *environment.Radiance(), error) ||
        !terrainRenderer.Initialize(*assets, error))
    {
        std::cerr << "error: terrain GPU test setup failed: " << error << '\n';
        return false;
    }
    const auto shadowCasterShader = assets->Load(DirectionalShadowPass::CasterShaderId, error);
    if (!shadowCasterShader)
    {
        std::cerr << "error: terrain GPU test missing shadow caster shader: " << error << '\n';
        return false;
    }

    // Prepare heterogeneous external texture files (32-bit TGA + pre-compressed BC7_SRGB KTX2)
    const auto tempRoot = std::filesystem::temp_directory_path() /
        ("aurora-terrain-gpu-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    std::filesystem::create_directories(tempRoot, ec);
    struct TempGuard
    {
        std::filesystem::path dir;
        ~TempGuard()
        {
            std::error_code cleanupEc;
            std::filesystem::remove_all(dir, cleanupEc);
        }
    } guard{tempRoot};

    const auto tgaPath = tempRoot / "ext_soil_albedo.tga";
    {
        constexpr uint16_t w = 64u, h = 64u;
        std::vector<uint8_t> tga(18u + size_t(w) * h * 4u, 0u);
        tga[2] = 2u; // uncompressed true-color
        tga[12] = static_cast<uint8_t>(w & 0xFF);
        tga[13] = static_cast<uint8_t>((w >> 8) & 0xFF);
        tga[14] = static_cast<uint8_t>(h & 0xFF);
        tga[15] = static_cast<uint8_t>((h >> 8) & 0xFF);
        tga[16] = 32u;
        tga[17] = 0x28u; // top-left origin, 8-bit alpha
        for (uint32 y = 0; y < h; ++y)
        {
            for (uint32 x = 0; x < w; ++x)
            {
                const size_t o = 18u + (size_t(y) * w + x) * 4u;
                const uint8_t n = static_cast<uint8_t>(((x ^ y) & 15u) * 3u);
                tga[o + 0] = static_cast<uint8_t>(52u + n / 2u); // B
                tga[o + 1] = static_cast<uint8_t>(84u + n / 2u); // G
                tga[o + 2] = static_cast<uint8_t>(118u + n);     // R
                tga[o + 3] = 255u;                               // A
            }
        }
        std::ofstream f(tgaPath, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(tga.data()), static_cast<std::streamsize>(tga.size()));
    }

    const auto ktx2Path = tempRoot / "ext_gravel_bc7.ktx2";
    {
        TextureMipPayload raw;
        raw.width = 64u;
        raw.height = 64u;
        raw.format = Surface::FMT_R8G8B8A8_SRGB;
        std::vector<uint8_t> rgba(64u * 64u * 4u);
        for (uint32 y = 0; y < 64u; ++y)
        {
            for (uint32 x = 0; x < 64u; ++x)
            {
                const size_t o = (size_t(y) * 64u + x) * 4u;
                const uint8_t v = static_cast<uint8_t>(110u + (((x * 13u + y * 29u) & 31u)));
                rgba[o + 0] = v;
                rgba[o + 1] = static_cast<uint8_t>(v - 6u);
                rgba[o + 2] = static_cast<uint8_t>(v - 14u);
                rgba[o + 3] = 255u;
            }
        }
        BuildRgba8MipChain(std::move(rgba), 64u, 64u, true, false, false, raw.mips);
        raw.mipLevels = static_cast<uint32>(raw.mips.size());

        TextureMipPayload bc7;
        std::string compErr;
        if (!AsyncBlockCompressor::CompressPayloadSync(raw, Surface::FMT_BC7_SRGB, bc7, nullptr, compErr))
        {
            std::cerr << "error: BC7 KTX2 fixture compression failed: " << compErr << '\n';
            return false;
        }
        std::vector<uint8_t> out(80u + size_t(bc7.mipLevels) * 24u, 0u);
        const uint8_t id[12]{0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
        std::memcpy(out.data(), id, 12u);
        const auto put32 = [&](size_t off, uint32_t v) { std::memcpy(out.data() + off, &v, 4u); };
        const auto put64 = [&](size_t off, uint64_t v) { std::memcpy(out.data() + off, &v, 8u); };
        put32(12, 146u); // VK_FORMAT_BC7_SRGB_BLOCK
        put32(16, 1u);
        put32(20, bc7.width);
        put32(24, bc7.height);
        put32(28, 0u);
        put32(32, 0u);
        put32(36, 1u);
        put32(40, bc7.mipLevels);
        put32(44, 0u);
        std::vector<uint64_t> offsets(bc7.mipLevels, 0u);
        for (int m = static_cast<int>(bc7.mipLevels) - 1; m >= 0; --m)
        {
            while ((out.size() & 15u) != 0u)
                out.push_back(0u);
            offsets[static_cast<size_t>(m)] = static_cast<uint64_t>(out.size());
            const auto& bytes = bc7.mips[static_cast<size_t>(m)];
            out.insert(out.end(), bytes.begin(), bytes.end());
        }
        for (uint32 m = 0; m < bc7.mipLevels; ++m)
        {
            const size_t idxOff = 80u + size_t(m) * 24u;
            const uint64_t sz = static_cast<uint64_t>(bc7.mips[m].size());
            put64(idxOff + 0, offsets[m]);
            put64(idxOff + 8, sz);
            put64(idxOff + 16, sz);
        }
        std::ofstream f(ktx2Path, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    }

    Scene scene;
    SceneNode& camNode = scene.CreateNode("MainCamera");
    auto& cam = camNode.AddComponent<CameraComponent>();
    cam.isPrimary_ = true;
    cam.fovDeg_ = 60.0f;
    cam.nearPlane_ = 0.5f;
    cam.farPlane_ = 1200.0f;
    cam.rigMode_ = CameraRigMode::Orbit;
    cam.orbitTarget_ = cam.orbitGoalTarget_ = Vector3f(0.0f, 15.0f, 12.0f);
    cam.orbitDistance_ = cam.orbitTargetDistance_ = 115.0f;
    cam.orbitYaw_ = cam.orbitGoalYaw_ = -Mathf::HALF_PI;
    cam.orbitPitch_ = cam.orbitGoalPitch_ = 0.36f;
    cam.SyncNodeFromRig();

    SceneNode& sunNode = scene.CreateNode("SunLight");
    auto& sun = sunNode.AddComponent<LightComponent>();
    sun.lightType_ = LightType::Directional;
    sun.intensity_ = 2.8f;
    sun.color_ = Vector3f(1.0f, 0.96f, 0.90f);
    sun.castShadows_ = true;
    sun.SetDirectionToLight(Vector3f(0.55f, -0.45f, 0.70f), error);

    SceneNode& envNode = scene.CreateNode("Environment");
    auto& env = envNode.AddComponent<EnvironmentComponent>();
    env.showSky_ = true;
    env.infiniteGroundEnabled_ = false;

    SceneNode& terrNode = scene.CreateNode("NordicTerrain");
    auto& terr = terrNode.AddComponent<TerrainComponent>();
    terr.worldSizeXY_ = Vector2f(256.0f, 256.0f);
    terr.minHeight_ = -15.0f;
    terr.maxHeight_ = 75.0f;
    terr.heightmapResolution_ = 256u;
    terr.splatmapResolution_ = 256u;
    terr.layerTextureResolution_ = 64u;
    terr.patchGridSize_ = 16u;
    terr.preset_ = "nordic_hills";
    terr.seed_ = 9001ull;
    // Heterogeneous 4 layers: procedural grass, external TGA soil, pre-compressed KTX2 gravel, procedural triplanar cliff
    terr.layers_ = TerrainComponent::MakeDefaultLayers();
    terr.layers_[1]["textures"] = json{{"albedo", json{{"kind", "file"}, {"path", tgaPath.u8string()}}}};
    terr.layers_[2]["textures"] = json{{"albedo", json{{"kind", "file"}, {"path", ktx2Path.u8string()}}}};
    terr.MarkTerrainDirty();

    auto& device = *GRenderDevice;
    uint fbW = 0, fbH = 0;
    device.GetFrameBufferSize(fbW, fbH);
    const float aspect = fbH ? static_cast<float>(fbW) / static_cast<float>(fbH) : 1.333f;

    ExtractedRenderScene extracted = ExtractRenderScene(scene, aspect);
    if (extracted.terrains.size() != 1u)
    {
        std::cerr << "error: ExtractRenderScene did not collect TerrainComponent\n";
        return false;
    }
    if (!terrainRenderer.Prepare(extracted, true, error))
    {
        std::cerr << "error: TerrainRenderer::Prepare failed: " << error << '\n';
        return false;
    }
    const auto prepStats = terrainRenderer.GetLastFrameStats();
    if (prepStats.buildState != "ready" || prepStats.buildProgress < 0.99f)
    {
        std::cerr << "error: TerrainRenderer did not reach ready state: " << prepStats.buildState << '\n';
        return false;
    }
    if (prepStats.vramBytes == 0 || prepStats.vramBytes * 10u > prepStats.uncompressedEquivalentBytes * 3u)
    {
        std::cerr << "error: Terrain VRAM compression ratio below 70% target (vram="
                  << prepStats.vramBytes << ", raw=" << prepStats.uncompressedEquivalentBytes << ")\n";
        return false;
    }

    // 1. DirectionalShadowPass with terrain extraCasters
    AABB shadowBounds(Vector3f(-80.0f, -80.0f, -20.0f), Vector3f(80.0f, 80.0f, 80.0f));
    std::string extraShadowErr;
    const DirectionalShadowFrame shadowFrame = shadowPass.Render(shadowCasterShader, shadowBounds,
        extracted.primaryLight.directionToLight, nullptr, 0, error, true, nullptr,
        [&](const Matrix4f& lightWorldToClip) {
            return terrainRenderer.DrawShadow(extracted, lightWorldToClip, extraShadowErr);
        });
    if (!shadowFrame || !extracted.terrains[0].shadowCaster)
    {
        std::cerr << "error: Terrain directional shadow pass failed: hasFrame=" << bool(shadowFrame)
                  << " shadowCaster=" << extracted.terrains[0].shadowCaster
                  << " err='" << error << "' extraErr='" << extraShadowErr << "'\n";
        return false;
    }
    std::vector<float> shadowDepth;
    if (!ReadShadowDepth(*shadowFrame.depth, shadowDepth) || shadowDepth.empty())
    {
        std::cerr << "error: Failed to read terrain shadow depth map\n";
        return false;
    }
    bool hasShadowOccluder = false;
    for (float d : shadowDepth)
    {
        if (d < 0.999f)
        {
            hasShadowOccluder = true;
            break;
        }
    }
    if (!hasShadowOccluder)
    {
        std::cerr << "error: Terrain shadow map appears completely empty (all 1.0)\n";
        return false;
    }

    // 2. Render Lit, WalkableSlope and TerrainLod views and verify distinct non-blank pixels
    const auto renderMode = [&](RenderVisualizationMode vizMode, FramePixels& outFrame) -> bool {
        device.SetViewport(0, 0, fbW, fbH);
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, Color::BLACK);
        BloomSettings bloom{};
        bloom.enabled = false;
        FogSettings fog{};
        std::string drawErr;
        const bool ok = hdrScene.Draw(fbW, fbH, &extracted.camera.clipToSky, -0.2f, bloom, vizMode, [&] {
            if (!terrainRenderer.DrawOpaque(extracted, environment, &shadowFrame, &fog,
                    nullptr, nullptr, vizMode, drawErr))
            {
                error = drawErr;
            }
        }, drawErr);
        if (!ok || !error.empty())
        {
            std::cerr << "error: Terrain DrawOpaque failed (mode=" << int(vizMode) << "): "
                      << (error.empty() ? drawErr : error) << '\n';
            return false;
        }
        return ReadRenderFrame(outFrame) && !outFrame.rgba.empty();
    };

    FramePixels litFrame, slopeFrame, lodFrame;
    if (!renderMode(RenderVisualizationMode::Lit, litFrame) ||
        !renderMode(RenderVisualizationMode::WalkableSlope, slopeFrame) ||
        !renderMode(RenderVisualizationMode::TerrainLod, lodFrame))
    {
        return false;
    }

    const auto drawStats = terrainRenderer.GetLastFrameStats();
    if (drawStats.visiblePatches == 0 || drawStats.renderedTriangles == 0)
    {
        std::cerr << "error: TerrainRenderer reported zero visible patches/triangles\n";
        return false;
    }

    // Focus on lower 60% of the viewport where terrain sits
    const uint32 yStart = (litFrame.height * 4u) / 10u;
    size_t nonBlack = 0;
    uint8_t minLuma = 255u, maxLuma = 0u;
    size_t greenSlopePixels = 0;
    size_t diffLitVsSlope = 0;
    size_t diffLitVsLod = 0;
    for (uint32 y = yStart; y < litFrame.height; ++y)
    {
        for (uint32 x = 0; x < litFrame.width; ++x)
        {
            const size_t o = (size_t(y) * litFrame.width + x) * 4u;
            const uint8_t r = litFrame.rgba[o + 0];
            const uint8_t g = litFrame.rgba[o + 1];
            const uint8_t b = litFrame.rgba[o + 2];
            const uint8_t luma = static_cast<uint8_t>((int(r) * 77 + int(g) * 150 + int(b) * 29) >> 8);
            if (luma > 8u)
                ++nonBlack;
            minLuma = (std::min)(minLuma, luma);
            maxLuma = (std::max)(maxLuma, luma);

            const uint8_t sr = slopeFrame.rgba[o + 0];
            const uint8_t sg = slopeFrame.rgba[o + 1];
            const uint8_t sb = slopeFrame.rgba[o + 2];
            if (sg > 110u && sg > sr + 25u && sg > sb + 25u)
                ++greenSlopePixels;
            if (std::abs(int(r) - int(sr)) + std::abs(int(g) - int(sg)) + std::abs(int(b) - int(sb)) > 24)
                ++diffLitVsSlope;

            const uint8_t lr = lodFrame.rgba[o + 0];
            const uint8_t lg = lodFrame.rgba[o + 1];
            const uint8_t lb = lodFrame.rgba[o + 2];
            if (std::abs(int(r) - int(lr)) + std::abs(int(g) - int(lg)) + std::abs(int(b) - int(lb)) > 24)
                ++diffLitVsLod;
        }
    }
    const size_t terrainRegionPixels = size_t(litFrame.height - yStart) * litFrame.width;
    if (nonBlack < terrainRegionPixels / 3u || maxLuma <= minLuma + 12u)
    {
        std::cerr << "error: Lit terrain frame is blank or flat (nonBlack=" << nonBlack
                  << ", minLuma=" << int(minLuma) << ", maxLuma=" << int(maxLuma) << ")\n";
        return false;
    }
    if (greenSlopePixels < terrainRegionPixels / 20u || diffLitVsSlope < terrainRegionPixels / 5u)
    {
        std::cerr << "error: WalkableSlope visualization did not render expected green slopes (green="
                  << greenSlopePixels << ", diff=" << diffLitVsSlope << ")\n";
        return false;
    }
    if (diffLitVsLod < terrainRegionPixels / 5u)
    {
        std::cerr << "error: TerrainLod visualization did not differ from Lit view (diff="
                  << diffLitVsLod << ")\n";
        return false;
    }

    // A non-square field exercises the two patch extents. Poll the windowed build path
    // and inspect the very first published snapshot, before waiting for material uploads.
    terr.preset_ = "flat";
    terr.worldSizeXY_ = Vector2f(32.0f, 64.0f);
    terr.heightmapResolution_ = terr.splatmapResolution_ = 64u;
    terr.MarkTerrainDirty();
    cam.rigMode_ = CameraRigMode::Free;
    cam.projection_ = CameraProjection::Orthographic;
    cam.orthoWidth_ = cam.orthoHeight_ = 80.0f;
    camNode.SetWorldPosition(Vector3f(0.0f, 0.0f, 32.0f));
    camNode.LookAt(Vector3f::ZERO, Vector3f::UNIT_Y);
    extracted = ExtractRenderScene(scene, aspect);
    std::shared_ptr<const TerrainCpuField> published;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    do
    {
        if (!terrainRenderer.Prepare(extracted, false, error) || terr.buildState_ == "failed")
        {
            std::cerr << "error: Asynchronous terrain build failed: " << error << '\n';
            return false;
        }
        published = terrainRenderer.GetCpuField(terrNode);
        if (published)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    if (!published || !published->IsValid() || published->resolution != 64u ||
        published->splatResolution != 64u || published->splatRgba8.size() != 64u * 64u * 4u)
    {
        std::cerr << "error: Terrain CPU field was not published with complete height and weight data\n";
        return false;
    }
    if (!terrainRenderer.FlushAll(error) || terrainRenderer.GetCpuField(terrNode) != published)
    {
        std::cerr << "error: Terrain flush failed or replaced the published CPU snapshot: " << error << '\n';
        return false;
    }
    FramePixels rectangle;
    if (!renderMode(RenderVisualizationMode::TerrainLod, rectangle))
        return false;
    // The projected 32 x 64 m rectangle in an 80 x 80 m orthographic view covers 32%.
    size_t covered = 0;
    for (size_t i = 0; i < rectangle.rgba.size(); i += 4)
    {
        if (rectangle.rgba[i] > 64 || rectangle.rgba[i + 1] > 64 || rectangle.rgba[i + 2] > 64)
            ++covered;
    }
    const size_t pixels = size_t(rectangle.width) * rectangle.height;
    if (covered * 100u < pixels * 30u || covered * 100u > pixels * 34u)
    {
        std::cerr << "error: Wrong rectangular CDLOD coverage: " << covered << "/" << pixels << '\n';
        return false;
    }

    // Reusing the same recipe revision after eviction must rebuild the CPU field too.
    ExtractedRenderScene empty;
    for (int i = 0; i < 121; ++i)
        if (!terrainRenderer.Prepare(empty, false, error))
            return false;
    if (terrainRenderer.GetCpuField(terrNode) || !terrainRenderer.Prepare(extracted, true, error) ||
        !terrainRenderer.GetCpuField(terrNode))
    {
        std::cerr << "error: Terrain cache eviction or reactivation failed: " << error << '\n';
        return false;
    }

    terrainRenderer.Reset();
    shadowPass.Reset();
    hdrScene.Reset();
    environment.Reset();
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

    // RGBA16F color target creation, rendering, and ReadTexture2D readback.
    if (!CheckCompressedTextureMipsUpload(device))
        return false;
    const auto hdrTarget = device.CreateColorTarget(32, 32, Surface::FMT_A16B16G16R16F);
    if (!hdrTarget)
    {
        std::cerr << "error: Vulkan RGBA16F CreateColorTarget failed\n";
        return false;
    }
    {
        RenderPassDesc hdrPass{};
        hdrPass.colorTarget = hdrTarget.get();
        hdrPass.viewportWidth = 32;
        hdrPass.viewportHeight = 32;
        hdrPass.clearColor = true;
        hdrPass.clearColorValue = Color::BLACK;
        const ScopedRenderPass pass(device, hdrPass);
        if (!pass || !object.Set(world, Matrix4f::IDENTITY) || !material.SetTexture(texture, red.get()) ||
            !program.Draw(draw, view, material, object))
        {
            std::cerr << "error: Vulkan RGBA16F pass draw failed\n";
            return false;
        }
    }
    std::vector<uint16_t> hdrPixels(32u * 32u * 4u);
    if (!device.ReadTexture2D(*hdrTarget, hdrPixels.data(), hdrPixels.size() * sizeof(uint16_t)))
    {
        std::cerr << "error: Vulkan RGBA16F ReadTexture2D failed\n";
        return false;
    }
    const size_t hdrCenter = (16u * 32u + 16u) * 4u;
    if (hdrPixels[0] != 0 || hdrPixels[1] != 0 || hdrPixels[2] != 0 ||
        hdrPixels[hdrCenter] == 0 || hdrPixels[hdrCenter + 1] != 0 || hdrPixels[hdrCenter + 2] != 0)
    {
        std::cerr << "error: Vulkan RGBA16F pixel mismatch\n";
        return false;
    }

    // Depth-only pass (colorTarget == nullptr) + ReadTexture2D depth readback.
    {
        RenderPassDesc depthOnly{};
        depthOnly.depthTarget = depthTarget.get();
        depthOnly.viewportWidth = 64;
        depthOnly.viewportHeight = 48;
        depthOnly.clearDepth = true;
        const ScopedRenderPass pass(device, depthOnly);
        if (!pass || !object.Set(world, scale) || !material.SetTexture(texture, red.get()) ||
            !program.Draw(draw, view, material, object))
        {
            std::cerr << "error: Vulkan depth-only pass draw failed\n";
            return false;
        }
    }
    std::vector<float> depthPixels;
    if (!ReadShadowDepth(*depthTarget, depthPixels) || depthPixels.size() != 64u * 48u ||
        depthPixels[0] != 1.0f || !(depthPixels[24u * 64u + 32u] < 1.0f))
    {
        std::cerr << "error: Vulkan depth-only readback mismatch\n";
        return false;
    }

    // Constant-factor blending, CaptureOutputState state preservation, and resetBlendState.
    device.SetViewport(0, 0, 128, 96);
    device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLUE);
    const BlendDesc factorBlend{true, BlendFactor::BlendFactor, BlendFactor::InvBlendFactor, BlendOp::Add, 0x0F, false};
    if (!device.SetBlendState(factorBlend, Color(0.5f, 0.5f, 0.5f, 1.0f)) ||
        !object.Set(world, Matrix4f::IDENTITY) || !material.SetTexture(texture, red.get()) ||
        !program.Draw(composite, view, material, object) || !ReadRenderFrame(frame))
    {
        std::cerr << "error: Vulkan alpha blend draw failed\n";
        return false;
    }
    const size_t midOffset = (size_t(frame.height / 2) * frame.width + frame.width / 2) * 4u;
    if (frame.rgba[midOffset] < 60 || frame.rgba[midOffset] > 210 ||
        frame.rgba[midOffset + 1] > 4 || frame.rgba[midOffset + 2] < 60 || frame.rgba[midOffset + 2] > 210)
    {
        std::cerr << "error: Vulkan alpha blend pixel mismatch rgba=" << int(frame.rgba[midOffset])
                  << "," << int(frame.rgba[midOffset + 1]) << "," << int(frame.rgba[midOffset + 2]) << "\n";
        return false;
    }

    const auto beforePass = device.CaptureOutputState();
    {
        RenderPassDesc resetPass{};
        resetPass.colorTarget = colorTarget.get();
        resetPass.depthTarget = depthTarget.get();
        resetPass.viewportWidth = 64;
        resetPass.viewportHeight = 48;
        resetPass.clearColor = resetPass.clearDepth = true;
        resetPass.resetBlendState = true;
        const ScopedRenderPass pass(device, resetPass);
        if (!pass || !object.Set(world, Matrix4f::IDENTITY) || !material.SetTexture(texture, red.get()) ||
            !program.Draw(composite, view, material, object) ||
            !device.SetRasterizerState({true, CullMode::Front, FillMode::WireFrame}) ||
            !device.SetDepthStencilState({false, false, CompareFunc::Always, false}, 5))
        {
            std::cerr << "error: Vulkan resetBlendState pass draw failed\n";
            return false;
        }
    }
    if (!(beforePass == device.CaptureOutputState()))
    {
        std::cerr << "error: Vulkan CaptureOutputState did not restore state\n";
        return false;
    }
    // resetBlendState forced opaque blend inside resetPass despite active alphaBlend & alpha=0.5.
    std::vector<uint8_t> offscreenRgba(64u * 48u * 4u);
    if (!device.ReadTexture2D(*colorTarget, offscreenRgba.data(), offscreenRgba.size()))
    {
        std::cerr << "error: Vulkan offscreen ReadTexture2D failed\n";
        return false;
    }
    const size_t offCenter = (24u * 64u + 32u) * 4u;
    if (offscreenRgba[offCenter] < 250 || offscreenRgba[offCenter + 1] > 2 || offscreenRgba[offCenter + 2] > 2)
    {
        std::cerr << "error: Vulkan resetBlendState pixel mismatch\n";
        return false;
    }

    if (!material.Set(color, Vector4f(1, 1, 1, 1)) || !device.SetBlendState(BlendDesc{}))
        return false;

    // FillMode::WireFrame keeps the triangle interior empty.
    device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLACK);
    if (!device.SetRasterizerState({false, CullMode::None, FillMode::WireFrame}) ||
        !object.Set(world, Matrix4f::IDENTITY) || !material.SetTexture(texture, red.get()) ||
        !program.Draw(draw, view, material, object) || !ReadRenderFrame(frame) ||
        !check(frame.width / 2, frame.height / 2, blackPixel))
    {
        std::cerr << "error: Vulkan wireframe interior check failed\n";
        return false;
    }

    // Non-indexed RenderOperator::PT_LINELIST draw through pixel row 48 (center of 128x96).
    CGeometry line(2, 0);
    const float linePos[]{-0.8f, -1.0f / 96.0f, 0.5f, 0.8f, -1.0f / 96.0f, 0.5f};
    std::memcpy(line.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), linePos, sizeof(linePos));
    std::memset(line.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3), 0, 6 * sizeof(float));
    std::memset(line.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), 0, 4 * sizeof(float));
    std::memset(line.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), 0, 4 * sizeof(float));
    std::memset(line.AddStream(Vertex::USAGE_COLOR, Vertex::TYPE_FLOAT4), 0, 8 * sizeof(float));
    const auto lineGeom = device.CreateGeometryBuffer(&line, &factory, GeometryBufferDesc{false, false});
    if (!lineGeom)
        return false;
    device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLACK);
    if (!device.SetRasterizerState({false, CullMode::None, FillMode::Solid}) ||
        !program.Draw(RenderOperator(lineGeom.get(), RenderOperator::PT_LINELIST, 0, 0, 2, &factory),
            view, material, object) ||
        !ReadRenderFrame(frame) || !check(0, 0, blackPixel) ||
        !(check(frame.width / 2, frame.height / 2, redPixel) ||
          check(frame.width / 2, frame.height / 2 - 1, redPixel)))
    {
        std::cerr << "error: Vulkan PT_LINELIST center check failed\n";
        return false;
    }

    return true;
}

bool CheckVulkanHdrAndFxaa(const std::filesystem::path& spirvRoot)
{
    using namespace Aurora;
    std::string error;
    const auto assets = OpenShaderAssets(spirvRoot, {}, error);
    StudioEnvironment environment;
    HdrScene hdrScene;
    PostProcess postProcess;
    if (!assets || !environment.Create(error) || !environment.Radiance() ||
        environment.Radiance()->GetDesc().nMipLevels != 7 ||
        !hdrScene.Create(*assets, *environment.Radiance(), error) ||
        !postProcess.Create(*assets, error))
    {
        std::cerr << "error: Vulkan HDR/FXAA setup failed: " << error << '\n';
        return false;
    }

    CVertexFactory factory;
    const auto triangle = CreateUnlitTestTriangle(factory);
    const auto fullscreen = CreateUnlitTestTriangle(factory, true);
    ShaderProgram unlit;
    if (!triangle || !fullscreen || !unlit.Create(assets->Load("preview-unlit", error), error) ||
        !unlit.Prepare(factory))
    {
        std::cerr << "error: Vulkan HDR/FXAA triangle setup failed: " << error << '\n';
        return false;
    }

    auto& device = *GRenderDevice;
    auto view = unlit.MakeParameters(ShaderScope::View);
    auto material = unlit.MakeParameters(ShaderScope::Material);
    auto object = unlit.MakeParameters(ShaderScope::Draw);
    Texture::Desc desc{};
    desc.nWidth = desc.nHeight = desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_R8G8B8A8_SRGB;
    const uint8 redPixel[]{255, 0, 0, 255};
    const auto red = device.CreateTexture2D(desc, {redPixel, sizeof(redPixel), sizeof(redPixel)});
    const SamplerDesc point{TextureFilter::Point};
    if (!red || !view.Set(unlit.Find(ShaderScope::View, "ViewProjection"), Matrix4f::IDENTITY) ||
        !object.Set(unlit.Find(ShaderScope::Draw, "World"), Matrix4f::IDENTITY) ||
        !object.Set(unlit.Find(ShaderScope::Draw, "NormalTransform"), Matrix4f::IDENTITY) ||
        !material.Set(unlit.Find(ShaderScope::Material, "BaseColor"), Vector4f(1, 1, 1, 1)) ||
        !material.Set(unlit.Find(ShaderScope::Material, "DisplayPattern"), 1.0f) ||
        !material.SetTexture(unlit.FindShaderResource(ShaderValueType::Texture2D, "BaseTexture"), red.get()) ||
        !material.SetSampler(unlit.FindShaderResource(ShaderValueType::Sampler, "BaseSampler"), &point))
        return false;

    uint width = 0, height = 0;
    device.GetFrameBufferSize(width, height);
    device.SetViewport(0, 0, width, height);
    if (!device.SetRasterizerState({false, CullMode::None, FillMode::Solid}))
        return false;

    const auto cameraView = Matrix4f::LookAtRH({2, -2, 1});
    const auto cameraProjection = Matrix4f::PerspectiveFovRH(0.8f, float(width) / height, 0.1f, 10.0f);
    const Matrix4f clipToSky(
        cameraView._11 / cameraProjection._11, cameraView._21 / cameraProjection._11, cameraView._31 / cameraProjection._11, 0.0f,
        cameraView._12 / cameraProjection._22, cameraView._22 / cameraProjection._22, cameraView._32 / cameraProjection._22, 0.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        -cameraView._13, -cameraView._23, -cameraView._33, 1.0f);
    const RenderOperator op(triangle.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &factory);
    const auto drawHdr = [&](float exposureEv, FramePixels& out) {
        device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLACK);
        return hdrScene.Draw(width, height, &clipToSky, exposureEv,
            [&] { unlit.Draw(op, view, material, object); }, error) &&
            ReadRenderFrame(out);
    };
    FramePixels ev0, ev1;
    if (!drawHdr(0.0f, ev0) || !drawHdr(1.0f, ev1))
        return false;
    const size_t center = (size_t(height / 2) * width + width / 2) * 4u;
    const size_t bottomRight = (size_t(height - 1) * width + (width - 1)) * 4u;
    if ((ev0.rgba[0] == ev0.rgba[bottomRight] && ev0.rgba[1] == ev0.rgba[bottomRight + 1]) ||
        ev1.rgba[0] <= ev0.rgba[0] || ev0.rgba[center] < 100 || ev0.rgba[center + 2] > 20)
        return false;

    const RenderOperator fullOp(fullscreen.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &factory);
    const auto checkSize = [&](uint w, uint h) {
        if (!device.ResizeFrameBuffer(w, h))
            return false;
        const PostProcess::Viewport viewport{11, 7, w - 29, h - 21};
        device.SetViewport(11, 7, viewport.width, viewport.height);
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, Color::BLUE);
        const auto before = device.CaptureOutputState();
        FramePixels frame;
        if (!postProcess.TryDrawFxaa(w, h, viewport, Color::BLACK,
                [&] { unlit.Draw(fullOp, view, material, object); }, error) ||
            !(before == device.CaptureOutputState()) || !ReadRenderFrame(frame))
            return false;
        for (uint y = 0; y < h; ++y)
        {
            for (uint x = 0; x < w; ++x)
            {
                const bool inside = x >= viewport.x && x < viewport.x + viewport.width &&
                    y >= viewport.y && y < viewport.y + viewport.height;
                const auto* pixel = &frame.rgba[(size_t(y) * w + x) * 4u];
                if (pixel[0] != (inside ? 255 : 0) || pixel[1] != 0 || pixel[2] != (inside ? 0 : 255))
                    return false;
            }
        }

        // Verify HdrScene + BloomPass inside the same sub-viewport with zero outside bleed.
        CGeometry smallGeom(3, 1);
        const float smallPos[] = {-0.18f, -0.18f, 0.5f, 0.0f, 0.18f, 0.5f, 0.18f, -0.18f, 0.5f};
        const uint32 smallIdx[] = {0, 1, 2};
        std::memcpy(smallGeom.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), smallPos, sizeof(smallPos));
        std::memset(smallGeom.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3), 0, 9 * sizeof(float));
        std::memset(smallGeom.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), 0, 6 * sizeof(float));
        std::memset(smallGeom.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), 0, 6 * sizeof(float));
        std::memset(smallGeom.AddStream(Vertex::USAGE_COLOR, Vertex::TYPE_FLOAT4), 0, 12 * sizeof(float));
        std::memcpy(smallGeom.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), smallIdx, sizeof(smallIdx));
        const auto smallTri = device.CreateGeometryBuffer(&smallGeom, &factory, GeometryBufferDesc{true, false});
        if (!smallTri)
            return false;
        const RenderOperator smallOp(smallTri.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &factory);

        BloomSettings bloomOff;
        bloomOff.enabled = false;
        BloomSettings bloomOn;
        bloomOn.enabled = true;
        bloomOn.threshold = 0.5f;
        bloomOn.softKnee = 0.5f;
        bloomOn.intensity = 1.0f;
        bloomOn.scatter = 0.7f;

        const auto renderBloomCase = [&](const BloomSettings& bloom, FramePixels& out) {
            device.SetViewport(11, 7, viewport.width, viewport.height);
            device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, Color::BLACK);
            const auto stateBefore = device.CaptureOutputState();
            const bool ok = hdrScene.Draw(w, h, nullptr, 2.0f, bloom,
                [&] { unlit.Draw(smallOp, view, material, object); }, error);
            return ok && (stateBefore == device.CaptureOutputState()) && ReadRenderFrame(out);
        };
        FramePixels noBloomFrame, bloomFrame;
        if (!renderBloomCase(bloomOff, noBloomFrame) || !renderBloomCase(bloomOn, bloomFrame))
            return false;

        int haloPixels = 0;
        for (uint y = 0; y < h; ++y)
        {
            for (uint x = 0; x < w; ++x)
            {
                const bool inside = x >= viewport.x && x < viewport.x + viewport.width &&
                    y >= viewport.y && y < viewport.y + viewport.height;
                const size_t idx = (size_t(y) * w + x) * 4u;
                if (!inside)
                {
                    if (bloomFrame.rgba[idx] != 0 || bloomFrame.rgba[idx + 1] != 0 || bloomFrame.rgba[idx + 2] != 0)
                        return false;
                }
                else if (noBloomFrame.rgba[idx] == 0 && bloomFrame.rgba[idx] > 4)
                {
                    ++haloPixels;
                }
            }
        }
        return haloPixels >= 10;
    };
    return checkSize(96, 72) && checkSize(113, 83) && checkSize(96, 72);
}

bool CheckVulkanShadows(const std::filesystem::path& cubePath, const std::filesystem::path& spirvRoot,
    const std::filesystem::path& uvModelPath)
{
    using namespace Aurora;
    std::string error;
    const auto assets = OpenShaderAssets(spirvRoot, {}, error);
    const auto shader = assets ? assets->Load(DirectionalShadowPass::CasterShaderId, error) : nullptr;
    const auto receiver = shader ? assets->Load("preview-lit", error) : nullptr;
    const auto mask = receiver ? assets->Load("directional-shadow-caster-mask", error) : nullptr;
    if (!mask)
    {
        std::cerr << "error: Vulkan shadow shader load failed: " << error << '\n';
        return false;
    }
    DirectionalShadowPass pass;
    if (!CheckShadowFrames(pass, shader, receiver, cubePath) || !CheckMaskedShadow(pass, mask, uvModelPath))
        return false;
    GRenderDevice->Shutdown();
    if (!IRenderDevice::CreateDevice(RendererType::Vulkan, CPlatform::MainScreen) ||
        !CheckShadowFrames(pass, shader, receiver, cubePath) || !CheckMaskedShadow(pass, mask, uvModelPath))
    {
        std::cerr << "error: DirectionalShadowPass did not recover after Vulkan device recreation\n";
        return false;
    }
    return true;
}

bool CheckVulkanPack(const std::filesystem::path& spirvRoot)
{
    using namespace Aurora;
    struct TempDir
    {
        std::filesystem::path path;
        ~TempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } temp{std::filesystem::temp_directory_path() / "gaengine-vulkan-pack-test"};
    std::error_code ec;
    std::filesystem::remove_all(temp.path, ec);
    std::filesystem::create_directories(temp.path, ec);

    const auto packPath = temp.path / "test.vulkan.shaderpack";
    std::string error;
    if (!PublishShaderPackVulkan(spirvRoot, packPath, error))
    {
        std::cerr << "error: PublishShaderPackVulkan failed: " << error << '\n';
        return false;
    }
    VulkanShaderAssets packed;
    if (!packed.OpenPack(packPath, error))
    {
        std::cerr << "error: VulkanShaderAssets::OpenPack failed: " << error << '\n';
        return false;
    }
    constexpr const char* expectedIds[]{
        "bloom-downsample", "bloom-prefilter", "bloom-upsample",
        "directional-shadow-caster", "directional-shadow-caster-mask", "forward-pbr", "fxaa",
        "preview-directions", "preview-lit", "preview-solid", "preview-unlit",
        "preview-vertex-color", "preview-wire-overlay", "skinning-linear", "studio-sky", "tonemap"
    };
    for (const char* id : expectedIds)
    {
        if (!packed.Contains(id) || !packed.Load(id, error))
        {
            std::cerr << "error: missing or unloadable Vulkan packed shader " << id << ": " << error << '\n';
            return false;
        }
    }

    // Corrupt a byte of the stored index.json payload and confirm PakReader CRC catches it.
    std::ifstream in(packPath, std::ios::binary);
    std::vector<uint8_t> archive((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const std::string_view marker = "\"backend\":\"vulkan\"";
    const auto it = std::search(archive.begin(), archive.end(), marker.begin(), marker.end());
    if (it == archive.end())
        return false;
    *it ^= 1u;
    const auto corruptPack = temp.path / "corrupt.vulkan.shaderpack";
    std::ofstream out(corruptPack, std::ios::binary);
    out.write(reinterpret_cast<const char*>(archive.data()), static_cast<std::streamsize>(archive.size()));
    out.close();
    VulkanShaderAssets damaged;
    if (damaged.OpenPack(corruptPack, error) || error.find("damaged pack entry") == std::string::npos)
    {
        std::cerr << "error: corrupted Vulkan shader pack was not diagnosed: " << error << '\n';
        return false;
    }

    // Inject mismatched VS/PS SPIR-V signatures and verify PublishShaderPackVulkan rejects without overwriting.
    const auto mismatchedDir = temp.path / "mismatched";
    std::filesystem::copy(spirvRoot, mismatchedDir, std::filesystem::copy_options::recursive, ec);
    if (ec)
        return false;
    std::filesystem::copy_file(mismatchedDir / "preview-directions.ps.spv",
        mismatchedDir / "preview-unlit.ps.spv", std::filesystem::copy_options::overwrite_existing, ec);
    if (ec)
        return false;
    const auto packSizeBefore = std::filesystem::file_size(packPath, ec);
    if (PublishShaderPackVulkan(mismatchedDir, packPath, error) ||
        error.find("VS/PS signature mismatch") == std::string::npos ||
        std::filesystem::file_size(packPath, ec) != packSizeBefore)
    {
        std::cerr << "error: VS/PS mismatch was not rejected cleanly: " << error << '\n';
        return false;
    }
    return true;
}

bool CheckVulkanRayTracing(const std::filesystem::path& spirvRoot)
{
    using namespace Aurora;
    if (!GRenderDevice || !GRenderDevice->SupportsRayTracing())
    {
        std::cout << "FBXViewerSwitchTest: Vulkan ray tracing unsupported on this device; skipping.\n";
        return true;
    }

    VulkanShaderAssets assets;
    std::string error;
    if (!assets.OpenDirectory(spirvRoot, error))
    {
        std::cerr << "error: " << error << '\n';
        return false;
    }
    const auto groundAsset = assets.Load(RtaoPass::GroundGBufferShaderId, error);
    if (!groundAsset)
    {
        std::cerr << "error: " << error << '\n';
        return false;
    }

    ShaderProgram gbufProg;
    CVertexFactory posFactory;
    posFactory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    posFactory.mStride = sizeof(Vector3f);
    if (!gbufProg.Create(groundAsset, error) || !gbufProg.Prepare(posFactory))
    {
        std::cerr << "error: " << error << '\n';
        return false;
    }
    auto gbufView = gbufProg.MakeParameters(ShaderScope::View);
    auto gbufMat = gbufProg.MakeParameters(ShaderScope::Material);
    auto gbufObj = gbufProg.MakeParameters(ShaderScope::Draw);
    const auto pViewProj = gbufProg.Find(ShaderScope::View, "ViewProjection");
    const auto pWorld = gbufProg.Find(ShaderScope::Draw, "World");

    // 1. Ground plane at z = 0 spanning [-4, 4] x [-4, 4]
    CGeometry groundGeom(4, 2);
    auto* gPos = reinterpret_cast<Vector3f*>(groundGeom.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3));
    auto* gIdx = reinterpret_cast<uint32*>(groundGeom.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT));
    gPos[0] = {-4.0f, -4.0f, 0.0f};
    gPos[1] = {4.0f, -4.0f, 0.0f};
    gPos[2] = {4.0f, 4.0f, 0.0f};
    gPos[3] = {-4.0f, 4.0f, 0.0f};
    const uint32 gIndices[]{0, 1, 2, 0, 2, 3};
    std::memcpy(gIdx, gIndices, sizeof(gIndices));
    auto groundGpu = GRenderDevice->CreateGeometryBuffer(&groundGeom, &posFactory, GeometryBufferDesc{true, false});

    // 2. Occluding box hovering right above origin: x,y in [-0.6, 0.6], z in [0.05, 1.05]
    const Vector3f bMin(-0.6f, -0.6f, 0.05f);
    const Vector3f bMax(0.6f, 0.6f, 1.05f);
    CGeometry boxGeom(8, 12);
    auto* bPos = reinterpret_cast<Vector3f*>(boxGeom.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3));
    auto* bIdx = reinterpret_cast<uint32*>(boxGeom.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT));
    bPos[0] = {bMin.x, bMin.y, bMin.z};
    bPos[1] = {bMax.x, bMin.y, bMin.z};
    bPos[2] = {bMax.x, bMax.y, bMin.z};
    bPos[3] = {bMin.x, bMax.y, bMin.z};
    bPos[4] = {bMin.x, bMin.y, bMax.z};
    bPos[5] = {bMax.x, bMin.y, bMax.z};
    bPos[6] = {bMax.x, bMax.y, bMax.z};
    bPos[7] = {bMin.x, bMax.y, bMax.z};
    const uint32 bIndices[]{
        0, 2, 1, 0, 3, 2,
        4, 5, 6, 4, 6, 7,
        0, 1, 5, 0, 5, 4,
        2, 3, 7, 2, 7, 6,
        0, 4, 7, 0, 7, 3,
        1, 2, 6, 1, 6, 5,
    };
    std::memcpy(bIdx, bIndices, sizeof(bIndices));
    auto boxGpu = GRenderDevice->CreateGeometryBuffer(&boxGeom, &posFactory, GeometryBufferDesc{true, false});
    if (!groundGpu || !boxGpu)
        return false;

    RayTracingGeometryDesc groundBlasDesc{groundGpu.get(), sizeof(Vector3f), 0, 4, 0, 6, true, false};
    RayTracingGeometryDesc boxBlasDesc{boxGpu.get(), sizeof(Vector3f), 0, 8, 0, 36, true, false};
    auto groundBlas = GRenderDevice->CreateRayTracingBLAS(groundBlasDesc);
    auto boxBlas = GRenderDevice->CreateRayTracingBLAS(boxBlasDesc);
    auto tlas = GRenderDevice->CreateRayTracingTLAS(2);
    if (!groundBlas || !boxBlas || !tlas)
        return false;

    const std::array<RayTracingInstanceDesc, 2> instances{{
        {groundBlas.get(), Matrix4f::IDENTITY, 0, 0xFF, true},
        {boxBlas.get(), Matrix4f::IDENTITY, 1, 0xFF, true},
    }};
    if (!GRenderDevice->UpdateRayTracingTLAS(*tlas, instances.data(), 2, true))
        return false;

    const unsigned w = 128;
    const unsigned h = 128;
    const Matrix4f view = Matrix4f::LookAtRH(Vector3f(0.0f, -3.5f, 3.0f), Vector3f(0.0f, 0.0f, 0.2f), Vector3f::UNIT_Z);
    const Matrix4f proj = Matrix4f::PerspectiveFovRH(Mathf::PI / 3.0f, 1.0f, 0.1f, 20.0f);
    Matrix4f viewProj;
    MatrixMultiply(viewProj, view, proj);
    Matrix4f invViewProj;
    MatrixInverse(invViewProj, viewProj);

    RtaoPass rtaoPass;
    if (!rtaoPass.BeginGBufferPass(w, h, error))
    {
        std::cerr << "error: " << error << '\n';
        return false;
    }
    GRenderDevice->SetRasterizerState(RasterizerDesc{true, CullMode::None, FillMode::Solid});
    gbufView.Set(pViewProj, viewProj);
    gbufObj.Set(pWorld, Matrix4f::IDENTITY);
    RenderOperator groundOp(groundGpu.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 6, &posFactory);
    RenderOperator boxOp(boxGpu.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 36, &posFactory);
    const bool drew = gbufProg.Draw(groundOp, gbufView, gbufMat, gbufObj) &&
        gbufProg.Draw(boxOp, gbufView, gbufMat, gbufObj);
    rtaoPass.EndGBufferPass();
    if (!drew)
        return false;

    RtaoSettings settings{};
    settings.enabled = true;
    settings.radius = 1.25f;
    settings.bias = 0.01f;
    settings.intensity = 1.0f;
    settings.power = 1.0f;
    settings.samplesPerPixel = 8;
    settings.denoiseEnabled = true;
    settings.denoisePasses = 2;

    const auto frame = rtaoPass.Execute(assets, *tlas, invViewProj, w, h, settings, error);
    if (!frame || !GRenderDevice->FinishFrame())
    {
        std::cerr << "error: " << error << '\n';
        return false;
    }

    auto readHalf = [](uint16_t hval) -> float {
        const uint32_t sign = (hval & 0x8000u) << 16;
        const uint32_t exp = (hval >> 10) & 0x1Fu;
        const uint32_t mant = hval & 0x3FFu;
        uint32_t bits = sign;
        if (exp == 0)
            bits = sign;
        else if (exp == 31)
            bits = sign | 0x7F800000u | (mant << 13);
        else
            bits = sign | ((exp + 112u) << 23) | (mant << 13);
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(out));
        return out;
    };

    const bool isR16F = frame.aoTexture->GetDesc().nFormat == Surface::FMT_R16F;
    std::vector<uint8_t> bytes(static_cast<size_t>(w) * h * (isR16F ? 2 : 4));
    if (!GRenderDevice->ReadTexture2D(*frame.aoTexture, bytes.data(), bytes.size()))
        return false;

    auto sampleAo = [&](float wx, float wy) -> float {
        Vector4f clip;
        Vector4Transform(clip, Vector4f(wx, wy, 0.0f, 1.0f), viewProj);
        const float ndcX = clip.x / clip.w;
        const float ndcY = clip.y / clip.w;
        const int px = std::clamp(static_cast<int>((ndcX * 0.5f + 0.5f) * w), 0, static_cast<int>(w) - 1);
        const int py = std::clamp(static_cast<int>((0.5f - ndcY * 0.5f) * h), 0, static_cast<int>(h) - 1);
        const size_t idx = static_cast<size_t>(py) * w + px;
        if (isR16F)
        {
            uint16_t val = 0;
            std::memcpy(&val, bytes.data() + idx * 2, sizeof(val));
            return readHalf(val);
        }
        float val = 0.0f;
        std::memcpy(&val, bytes.data() + idx * 4, sizeof(val));
        return val;
    };

    const float occluded = (sampleAo(0.0f, -0.66f) + sampleAo(0.66f, 0.0f) + sampleAo(-0.66f, 0.0f)) / 3.0f;
    const float openGround = (sampleAo(-2.6f, -2.0f) + sampleAo(2.6f, -2.0f) + sampleAo(2.6f, 1.5f)) / 3.0f;
    std::cout << "VulkanRhiRayTracing: occludedAO=" << occluded << ", openGroundAO=" << openGround << '\n';
    return openGround > 0.90f && occluded < 0.75f && (openGround - occluded) > 0.20f;
}

bool CheckVulkanSkinning(const std::filesystem::path& rigPath, const std::filesystem::path& staticPath,
    const std::filesystem::path& spirvRoot)
{
    using namespace Aurora;
    if (!CheckSkeletalRuntime() || !CheckAnimationPreview(rigPath, staticPath, spirvRoot))
        return false;
    GRenderDevice->Shutdown();
    if (!IRenderDevice::CreateDevice(RendererType::Vulkan, CPlatform::MainScreen) ||
        !CheckAnimationPreview(rigPath, staticPath, spirvRoot))
    {
        std::cerr << "error: compute skinning pass did not recover after Vulkan device recreation\n";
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
    const ComputeBufferBinding srvs[]{{1, input.get()}};
    const ComputeRWBufferBinding uavs[]{{2, output.get()}};
    const ComputeBufferBinding cbuffers[]{{3, constants.get()}};
    ComputeDispatchDesc dispatch{};
    dispatch.shader = shader.get();
    dispatch.constantBuffers = cbuffers;
    dispatch.constantCount = 1;
    dispatch.srvBuffers = srvs;
    dispatch.srvBufferCount = 1;
    dispatch.uavBuffers = uavs;
    dispatch.uavBufferCount = 1;
    dispatch.groupCountX = 3;
    dispatch.groupCountY = 1;
    dispatch.groupCountZ = 1;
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
    invalid.uavBufferCount = 0;
    const std::array<uint32, 4> nextParams{5, 2, params[2], 0};
    return !device.DispatchCompute(invalid) && verify(params) &&
        device.UpdateBuffer(*constants, nextParams.data(), sizeof(nextParams)) && verify(nextParams);
}
#endif

#if defined(USE_DX11)
bool CheckBloomViewport(const std::filesystem::path& shaderRoot)
{
    using namespace Aurora;
    using namespace DirectX::PackedVector;

    if (GRenderDevice && !CheckCompressedTextureMipsUpload(*GRenderDevice))
        return false;

    ShaderAssetsDX11 assets;
    StudioEnvironment environment;
    HdrScene hdrScene;
    BloomPass bloomPass;
    std::string error;
    if (!assets.OpenSources(shaderRoot, error) || !environment.Create(error) ||
        !environment.Radiance() || !hdrScene.Create(assets, *environment.Radiance(), error) ||
        !bloomPass.Create(assets, error))
    {
        std::cerr << "error: bloom setup failed: " << error << '\n';
        return false;
    }

    // Confirm missing bloom shaders fail HdrScene::Create directly without silent fallback.
    {
        const auto tempDir = std::filesystem::temp_directory_path() / "gaengine-bloom-missing-test";
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        std::filesystem::create_directories(tempDir, ec);
        std::filesystem::copy(shaderRoot, tempDir, std::filesystem::copy_options::recursive, ec);
        std::filesystem::remove(tempDir / "bloom-prefilter.shader", ec);
        ShaderAssetsDX11 incompleteAssets;
        HdrScene incompleteHdr;
        std::string missingError;
        const bool loaded = incompleteAssets.OpenSources(tempDir, missingError) &&
            incompleteHdr.Create(incompleteAssets, *environment.Radiance(), missingError);
        std::filesystem::remove_all(tempDir, ec);
        if (loaded || missingError.empty())
        {
            std::cerr << "error: HdrScene::Create unexpectedly succeeded without bloom-prefilter\n";
            return false;
        }
    }

    auto& device = *GRenderDevice;

    // 1. Verify Karis average firefly suppression on an isolated single-pixel HDR spike.
    {
        constexpr unsigned texSize = 32;
        std::vector<uint16_t> hdrPixels(size_t(texSize) * texSize * 4u, 0);
        const uint16_t zeroHalf = XMConvertFloatToHalf(0.0f);
        const uint16_t oneHalf = XMConvertFloatToHalf(1.0f);
        const uint16_t spikeHalf = XMConvertFloatToHalf(40.0f);
        for (size_t i = 0; i < size_t(texSize) * texSize; ++i)
        {
            hdrPixels[i * 4u + 0] = zeroHalf;
            hdrPixels[i * 4u + 1] = zeroHalf;
            hdrPixels[i * 4u + 2] = zeroHalf;
            hdrPixels[i * 4u + 3] = oneHalf;
        }
        const size_t centerIdx = (size_t(texSize / 2) * texSize + (texSize / 2)) * 4u;
        hdrPixels[centerIdx + 0] = spikeHalf;
        hdrPixels[centerIdx + 1] = spikeHalf;
        hdrPixels[centerIdx + 2] = spikeHalf;

        Texture::Desc texDesc{};
        texDesc.nWidth = texSize;
        texDesc.nHeight = texSize;
        texDesc.nDepth = 1;
        texDesc.nMipLevels = 1;
        texDesc.nFormat = Surface::FMT_A16B16G16R16F;
        const auto spikeTex = device.CreateTexture2D(texDesc,
            {hdrPixels.data(), hdrPixels.size() * sizeof(uint16_t), texSize * 8u});
        if (!spikeTex)
            return false;

        const auto measurePeak = [&](bool karis) -> float {
            BloomSettings s;
            s.enabled = true;
            s.threshold = 1.0f;
            s.softKnee = 0.5f;
            s.intensity = 1.0f;
            s.scatter = 0.68f;
            s.clampMax = 64.0f;
            s.karisAverage = karis;
            s.maxMipCount = 3;
            auto* result = bloomPass.Execute(*spikeTex, {0, 0, texSize, texSize}, 0.0f, s, error);
            if (!result)
                return -1.0f;
            const auto& desc = result->GetDesc();
            std::vector<uint16_t> out(size_t(desc.nWidth) * desc.nHeight * 4u);
            if (!device.ReadTexture2D(*result, out.data(), out.size() * sizeof(uint16_t)))
                return -1.0f;
            float maxVal = 0.0f;
            for (size_t i = 0; i < size_t(desc.nWidth) * desc.nHeight; ++i)
                maxVal = (std::max)(maxVal, XMConvertHalfToFloat(out[i * 4u]));
            return maxVal;
        };

        const float peakNoKaris = measurePeak(false);
        const float peakKaris = measurePeak(true);
        if (peakNoKaris <= 0.0f || peakKaris <= 0.0f || peakKaris >= peakNoKaris * 0.5f)
        {
            std::cerr << "error: Karis average did not suppress firefly spike (noKaris="
                      << peakNoKaris << ", karis=" << peakKaris << ")\n";
            return false;
        }
    }

    // 2. Verify HdrScene + Bloom inside a non-zero-origin sub-viewport across resizes.
    const auto solidAsset = assets.Load("preview-solid", error);
    if (!solidAsset)
        return false;
    CVertexFactory factory;
    factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 1});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_COLOR, 0});
    factory.mStride = 14 * sizeof(float);
    CGeometry geom(3, 1);
    const float pos[] = {-0.22f, -0.22f, 0.5f, 0.0f, 0.22f, 0.5f, 0.22f, -0.22f, 0.5f};
    const float nrm[] = {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f};
    const uint32 idx[] = {0, 1, 2};
    std::memcpy(geom.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), pos, sizeof(pos));
    std::memcpy(geom.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3), nrm, sizeof(nrm));
    std::memset(geom.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), 0, 6 * sizeof(float));
    std::memset(geom.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), 0, 6 * sizeof(float));
    std::memset(geom.AddStream(Vertex::USAGE_COLOR, Vertex::TYPE_FLOAT4), 0, 12 * sizeof(float));
    std::memcpy(geom.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), idx, sizeof(idx));
    const auto tri = device.CreateGeometryBuffer(&geom, &factory, GeometryBufferDesc{true, false});
    ShaderProgram solidProgram;
    if (!tri || !solidProgram.Create(solidAsset, error) || !solidProgram.Prepare(factory))
        return false;

    auto view = solidProgram.MakeParameters(ShaderScope::View);
    auto material = solidProgram.MakeParameters(ShaderScope::Material);
    auto object = solidProgram.MakeParameters(ShaderScope::Draw);
    if (!environment.BindLighting(solidProgram, view, material, error) ||
        !view.Set(solidProgram.Find(ShaderScope::View, "ViewProjection"), Matrix4f::IDENTITY) ||
        !view.Set(solidProgram.Find(ShaderScope::View, "LightDirection"), Vector3f(0.0f, 0.0f, 1.0f)) ||
        !view.Set(solidProgram.Find(ShaderScope::View, "LightIntensity"), 40.0f) ||
        !view.Set(solidProgram.Find(ShaderScope::View, "LightColor"), Vector3f(1.0f, 1.0f, 1.0f)) ||
        !object.Set(solidProgram.Find(ShaderScope::Draw, "World"), Matrix4f::IDENTITY) ||
        !object.Set(solidProgram.Find(ShaderScope::Draw, "NormalTransform"), Matrix4f::IDENTITY))
        return false;
    const RenderOperator op(tri.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &factory);

    const auto checkSize = [&](uint width, uint height) {
        if (!device.ResizeFrameBuffer(width, height))
            return false;
        const PostProcess::Viewport viewport{11, 7, width - 29, height - 21};
        const auto runCase = [&](const BloomSettings& bloom, Dx11Frame& frame) {
            device.SetViewport(11, 7, viewport.width, viewport.height);
            if (!device.SetRasterizerState({false, CullMode::None, FillMode::Solid}))
                return false;
            device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, Color::BLUE);
            const auto before = device.CaptureOutputState();
            const bool ok = hdrScene.Draw(width, height, nullptr, 0.0f, bloom,
                [&] { solidProgram.Draw(op, view, material, object); }, error);
            if (!ok)
            {
                std::cerr << "error: hdrScene.Draw failed: " << error << '\n';
                return false;
            }
            if (!(before == device.CaptureOutputState()))
            {
                std::cerr << "error: output state changed after bloom draw\n";
                return false;
            }
            return ReadDx11Frame(frame);
        };

        BloomSettings bloomOff;
        bloomOff.enabled = false;
        BloomSettings bloomOn;
        bloomOn.enabled = true;
        bloomOn.threshold = 0.5f;
        bloomOn.softKnee = 0.5f;
        bloomOn.intensity = 1.0f;
        bloomOn.scatter = 0.7f;

        Dx11Frame offFrame, onFrame;
        if (!runCase(bloomOff, offFrame) || !runCase(bloomOn, onFrame))
            return false;

        int haloPixels = 0;
        for (uint y = 0; y < height; ++y)
        {
            for (uint x = 0; x < width; ++x)
            {
                const bool inside = x >= viewport.x && x < viewport.x + viewport.width &&
                    y >= viewport.y && y < viewport.y + viewport.height;
                const size_t offset = (size_t(y) * width + x) * 4u;
                if (!inside)
                {
                    if (onFrame.rgba[offset] != 0 || onFrame.rgba[offset + 1] != 0 || onFrame.rgba[offset + 2] != 255)
                    {
                        std::cerr << "error: bloom bled outside viewport at " << x << "," << y << '\n';
                        return false;
                    }
                }
                else if (offFrame.rgba[offset] == 0 && offFrame.rgba[offset + 2] == 255 && onFrame.rgba[offset] >= 4)
                {
                    ++haloPixels;
                }
            }
        }
        if (haloPixels < 10)
        {
            std::cerr << "error: insufficient bloom halo pixels (" << haloPixels << ")\n";
            return false;
        }
        return true;
    };

    return checkSize(96, 72) && checkSize(113, 83) && checkSize(96, 72);
}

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
#endif

} // namespace

int wmain(int argc, wchar_t* argv[])
{
#if defined(USE_VULKAN)
    const std::wstring_view arg1 = argc >= 2 ? argv[1] : L"";
    if (argc == 3 && arg1 == L"--vulkan-pack")
    {
        if (!CheckVulkanPack(argv[2]))
        {
            std::cerr << "error: Vulkan shader pack validation failed\n";
            return 1;
        }
        std::cout << "FBXViewerSwitchTest: Vulkan shader pack roundtrip, CRC corruption and signature validation passed\n";
        return 0;
    }
    if ((argc == 3 && (arg1 == L"--vulkan-unlit" || arg1 == L"--vulkan-targets" ||
            arg1 == L"--vulkan-compute" || arg1 == L"--vulkan-texarray" || arg1 == L"--vulkan-indirect" ||
            arg1 == L"--vulkan-terrain" || arg1 == L"--vulkan-hdr" || arg1 == L"--vulkan-raytracing")) ||
        (argc == 5 && (arg1 == L"--vulkan-shadows" || arg1 == L"--vulkan-skinning")))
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
        options.width = (arg1 == L"--vulkan-shadows" || arg1 == L"--vulkan-skinning" || arg1 == L"--vulkan-terrain") ? 256 : 128;
        options.height = (arg1 == L"--vulkan-shadows" || arg1 == L"--vulkan-skinning" || arg1 == L"--vulkan-terrain") ? 256 : 96;
        options.captureFrame = [&]() {
            bool passed = false;
            if (arg1 == L"--vulkan-compute")
                passed = CheckVulkanCompute(argv[2]);
            else if (arg1 == L"--vulkan-texarray")
                passed = CheckTextureArrayAndR16Rhi(argv[2]);
            else if (arg1 == L"--vulkan-indirect")
                passed = CheckIndirectAndComputeMipRhi(argv[2]);
            else if (arg1 == L"--vulkan-terrain")
                passed = CheckTerrainCdlodRendering(argv[2]);
            else if (arg1 == L"--vulkan-hdr")
                passed = CheckVulkanHdrAndFxaa(argv[2]);
            else if (arg1 == L"--vulkan-shadows")
                passed = CheckVulkanShadows(argv[2], argv[3], argv[4]);
            else if (arg1 == L"--vulkan-skinning")
                passed = CheckVulkanSkinning(argv[2], argv[3], argv[4]);
            else if (arg1 == L"--vulkan-raytracing")
                passed = CheckVulkanRayTracing(argv[2]);
            else
                passed = CheckVulkanDrawing(argv[2], arg1 == L"--vulkan-targets");
            if (!passed)
                std::wcerr << L"error: Vulkan RHI test failed: " << arg1 << L'\n';
            else
                std::wcout << L"FBXViewerSwitchTest: Vulkan test passed: " << arg1 << L'\n';
            return passed;
        };
        return RunWindowsApplication("", options);
    }
#endif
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
#if defined(USE_DX11)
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
            RendererType GetPreferredRendererType() const override { return RendererType::DirectX11; }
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
    if (argc == 3 && std::wstring_view(argv[1]) == L"--dx11-texarray")
    {
        TestApp app;
        Aurora::WindowsApplicationOptions options;
        options.captureFrame = [&]()
        {
            if (!CheckTextureArrayAndR16Rhi(argv[2]))
            {
                std::cerr << "error: DX11 Texture2DArray + R16_UNORM RHI validation failed\n";
                return false;
            }
            std::cout << "FBXViewerSwitchTest: DX11 Texture2DArray + R16_UNORM + async BC7 upload passed\n";
            return true;
        };
        return Aurora::RunWindowsApplication("", options);
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--dx11-indirect")
    {
        TestApp app;
        Aurora::WindowsApplicationOptions options;
        options.captureFrame = [&]()
        {
            if (!CheckIndirectAndComputeMipRhi(argv[2]))
            {
                std::cerr << "error: DX11 Indirect Draw + multi-mip R32F compute RHI validation failed\n";
                return false;
            }
            std::cout << "FBXViewerSwitchTest: DX11 Indirect Draw + multi-mip R32F compute RHI passed\n";
            return true;
        };
        return Aurora::RunWindowsApplication("", options);
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--dx11-terrain")
    {
        TestApp app;
        Aurora::WindowsApplicationOptions options;
        options.width = 256;
        options.height = 256;
        options.captureFrame = [&]()
        {
            if (!CheckTerrainCdlodRendering(argv[2]))
            {
                std::cerr << "error: DX11 Terrain CDLOD rendering validation failed\n";
                return false;
            }
            std::cout << "FBXViewerSwitchTest: DX11 Terrain CDLOD, heterogeneous PBR textures, shadow & viz modes passed\n";
            return true;
        };
        return Aurora::RunWindowsApplication("", options);
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--bloom")
    {
        TestApp app;
        Aurora::WindowsApplicationOptions options;
        options.captureFrame = [&]()
        {
            if (!CheckBloomViewport(argv[2]))
            {
                std::cerr << "error: bloom viewport edges, Karis suppression, output state or resize failed\n";
                return false;
            }
            std::cout << "FBXViewerSwitchTest: bloom pyramid, Karis suppression, viewport edges, output state and resize passed\n";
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
#else
    (void)argc;
    (void)argv;
    std::cerr << "error: DX11 tests require building with USE_DX11\n";
    return 2;
#endif
}
