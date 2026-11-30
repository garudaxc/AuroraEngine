#include "FbxPreviewSession.h"

#include "Core/Application.h"
#include "DX11/FrameReadbackDX11.h"
#include "DX11/ShaderProgramDX11.h"
#include "PlatformWin.h"
#include "Resource/FileSystem.h"
#include "Shader/Shader.h"

#include <cmath>
#include <cstring>
#include <iostream>
#include <thread>

namespace
{

class TestApp : public Aurora::Application
{
public:
    TestApp() : Application("FBXViewerSwitchTest") {}
    bool OnInitApp() override { return true; }
};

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
    return once.Play(still, PlaybackMode::Once) && once.Finished() &&
        loop.Play(still, PlaybackMode::Loop) && loop.Update(1.0e30) && loop.Time() == 0.0;
}

bool CheckAnimationPreview(const std::filesystem::path& rig, const std::filesystem::path& staticModel,
    const std::filesystem::path& shaderRoot)
{
    using namespace Aurora;
    using namespace std::chrono_literals;
    FbxViewer::PreviewSession session;
    std::string error;
    if (!session.OpenModel(rig, error) || !session.Model()->scene.rig)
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
    const auto& range = model.scene.ranges.front();
    const auto lastCorner = range.firstIndex + range.indexCount - 1;
    const auto start = model.DisplayCorner(lastCorner).position;
    auto* geometry = model.geometry.get();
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
    ShaderProgramDX11 program;
    if (!shaders.OpenSources(shaderRoot, error) ||
        !program.Create(shaders.Load("preview-unlit", error), error) || !program.Prepare(session.VertexFactory()))
    {
        std::cerr << "error: animation test shader failed: " << error << '\n';
        return false;
    }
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
    const RenderOperator draw(geometry, RenderOperator::PT_TRIANGLELIST, 0, 0,
        static_cast<int32>(range.indexCount), &session.VertexFactory());
    const auto readFrame = [&](Dx11Frame& frame)
    {
        device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLACK);
        return program.Draw(draw, view, material, object) && ReadDx11Frame(frame);
    };
    Dx11Frame first, later;
    if (!readFrame(first))
        return false;
    session.TogglePlayback();
    session.UpdateAnimation(0.5);
    const auto halfway = model.DisplayCorner(lastCorner).position;
    if (model.geometry.get() != geometry || std::abs(halfway[0] - start[0] - 0.5 / model.radius) > 1e-5 ||
        !readFrame(later) || first.rgba == later.rgba)
    {
        std::cerr << "error: animation did not deform the persistent DX11 mesh as expected\n";
        return false;
    }
    session.TogglePlayback();
    session.UpdateAnimation(0.5);
    if (session.AnimationTime() != 0.5 || session.AnimationPlaying() ||
        session.OpenModel(rig.parent_path() / "missing.fbx", error) || session.AnimationTime() != 0.5)
        return false;
    session.RestartAnimation();
    session.UpdateAnimation(2.0);
    if (session.AnimationTime() != 1.0 || session.AnimationPlaying())
        return false;
    session.SetAnimationLoop(true);
    session.RestartAnimation();
    session.UpdateAnimation(3.25);
    if (session.AnimationTime() != 0.25 || !session.AnimationPlaying())
        return false;
    session.SelectAnimation(1);
    session.UpdateAnimation(0);
    if (!session.OpenModel(staticModel, error))
        return false;
    session.UpdateAnimation(0);
    if (!session.Animations().clips.empty() || session.AnimationReady() || session.SelectedAnimation())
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

bool CheckAssetMaterials(const std::shared_ptr<const Aurora::ShaderAssetDX11>& asset)
{
    using namespace Aurora;
    if (!asset)
        return true;
    CVertexFactory factory;
    factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 1});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_COLOR, 0});
    factory.mStride = 14 * sizeof(float);

    CGeometry triangle(3, 1);
    const float positions[] = {-0.8f, -0.8f, 0.5f, 0.0f, 0.8f, 0.5f, 0.8f, -0.8f, 0.5f};
    const uint32 indices[] = {0, 1, 2};
    std::memcpy(triangle.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), positions, sizeof(positions));
    std::memset(triangle.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3), 0, 9 * sizeof(float));
    std::memset(triangle.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), 0, 6 * sizeof(float));
    std::memset(triangle.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), 0, 6 * sizeof(float));
    std::memset(triangle.AddStream(Vertex::USAGE_COLOR, Vertex::TYPE_FLOAT4), 0, 12 * sizeof(float));
    std::memcpy(triangle.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), indices, sizeof(indices));
    const std::unique_ptr<CGPUGeometryBuffer> geometry(CreateShaderGeometryDX11(&triangle, &factory));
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
    const auto texture = program.FindResource(ShaderValueType::Texture2D, "BaseTexture");
    const auto sampler = program.FindResource(ShaderValueType::Sampler, "BaseSampler");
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

bool CheckSwitching(const std::filesystem::path& first, const std::filesystem::path& second,
                    const std::filesystem::path& invalid, const std::filesystem::path& textured)
{
    FbxViewer::PreviewSession session;
    std::string error;
    if (session.Model() || !session.OpenModel(first, error) ||
        session.Model()->path != first || session.Model()->scene.indices.size() != 36)
    {
        std::cerr << "error: first model did not become active: " << error << '\n';
        return false;
    }
    session.orbit.zoom = 2.5f;
    session.selectedNode = session.Model()->scene.nodes.front().id;
    if (!session.OpenModel(second, error) || session.Model()->path != second ||
        session.Model()->scene.meshInstanceCount != 2 || session.selectedNode ||
        session.orbit.zoom != 1.0f)
    {
        std::cerr << "error: switching did not publish the second model and reset its view: " << error << '\n';
        return false;
    }

    const auto* active = session.Model();
    const auto* geometry = active->geometry.get();
    const auto selection = active->scene.nodes.back().id;
    session.selectedNode = selection;
    session.orbit = {0.3f, 0.8f, 2.0f};
    if (session.OpenModel(invalid, error) || error.empty() || session.Model() != active ||
        session.Model()->geometry.get() != geometry || session.selectedNode != selection ||
        session.orbit.azimuth != 0.3f || session.orbit.elevation != 0.8f || session.orbit.zoom != 2.0f)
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
    const auto* linear = material ? model.DataTexture(material->metallic.texture, range.metallicUv) : nullptr;
    if (!color || !linear || color == linear || image != material->metallic.texture.image ||
        color->GetDesc().nFormat != Surface::FMT_R8G8B8A8_SRGB || linear->GetDesc().nFormat != Surface::FMT_R8G8B8A8 ||
        !model.DataTexture(material->normalMap, range.normalUv) || !model.DataTexture(material->roughness.texture, range.roughnessUv))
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
    const auto* initialGeometry = model.geometry.get();
    const auto originalCount = model.textures.size();
    if (!session.SetMaterialTexture(0, 0, MaterialMap::BaseColor, tga, error) ||
        model.scene.nodes[0].materialSlots[0] == original || model.scene.nodes[1].materialSlots[1] != original ||
        model.geometry.get() != initialGeometry || session.selectedNode != model.scene.nodes[0].id || session.orbit.zoom != 2.0f)
        return false;
    const auto* base = model.textures.back().get();
    if (!base || base->GetDesc().nFormat != Surface::FMT_R8G8B8A8_SRGB || base->GetDesc().nWidth != 16 ||
        base->GetDesc().nHeight != 16 || model.MaterialFor(ranges[0])->texture.resolved != tga)
        return false;
    for (const auto map : {MaterialMap::Normal, MaterialMap::Metallic, MaterialMap::Roughness})
    {
        const auto* previousGeometry = model.geometry.get();
        if (!session.SetMaterialTexture(0, 0, map, tga, error) ||
            model.geometry.get() == previousGeometry ||
            !model.dataTextures.back() || model.dataTextures.back()->GetDesc().nFormat != Surface::FMT_R8G8B8A8)
            return false;
    }
    const auto* edited = model.MaterialFor(ranges[0]);
    if (model.textures.size() != originalCount + 4 ||
        ranges[0].normalUv.index != 0 || ranges[0].metallicUv.index != 0 || ranges[0].roughnessUv.index != 0 ||
        !model.DataTexture(edited->normalMap, ranges[0].normalUv) ||
        !model.DataTexture(edited->metallic.texture, ranges[0].metallicUv) ||
        !model.DataTexture(edited->roughness.texture, ranges[0].roughnessUv))
        return false;

    const auto* beforeFailure = model.geometry.get();
    if (session.SetMaterialTexture(0, 0, MaterialMap::BaseColor, truncated, error) ||
        error.find("decode_failed") == std::string::npos || model.geometry.get() != beforeFailure ||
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
            if (!CheckAnimationPreview(argv[2], argv[3], argv[4]))
            {
                std::cerr << "error: animation preview validation failed\n";
                return false;
            }
            std::cout << "FBXViewerSwitchTest: skeletal playback, directory matching and DX11 deformation passed\n";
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
