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

} // namespace

int wmain(int argc, wchar_t* argv[])
{
    if (argc < 4 || argc > 6)
    {
        std::cerr << "Usage: FBXViewerSwitchTest <cube.fbx> <transforms.fbx> <invalid.fbx> [textured.fbx [shader-pack]]\n";
        return 2;
    }
    if (!CheckLocalFile(argv[1]))
    {
        std::cerr << "error: local file failed exact-read or size-limit checks\n";
        return 1;
    }

    std::shared_ptr<const Aurora::ShaderAssetDX11> asset;
    if (argc == 6)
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
            !CheckDeviceResources() || !CheckAssetMaterials(asset))
            return false;
        GRenderDevice->Shutdown();
        if (!IRenderDevice::CreateDevice(RendererType::DirectX11, CPlatform::MainScreen))
        {
            std::cerr << "error: DX11 device recreation failed\n";
            return false;
        }
        if (!CheckDeviceResources() || !CheckAssetMaterials(asset))
            return false;
        std::cout << "FBXViewerSwitchTest: texture and state readback passed before and after DX11 device recreation\n";
        if (asset)
            std::cout << "FBXViewerSwitchTest: asset material readback passed before and after DX11 device recreation\n";
        return true;
    };
    return Aurora::RunWindowsApplication("", options);
}
