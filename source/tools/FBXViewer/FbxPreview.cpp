#include "FbxPreview.h"

#include "Core/Application.h"
#include "DX11/FrameReadbackDX11.h"
#include "PlatformWin.h"
#include "Scene/Camera.h"
#include "Scene/Input.h"
#include "Shader/Shader.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>

namespace FbxViewer
{
namespace
{

using namespace Aurora;
using Microsoft::WRL::ComPtr;

constexpr char PreviewVS[] = R"(
float4x4 ViewProjection;

struct VertexOutput
{
    float4 position : SV_POSITION;
    float3 normal : NORMAL;
};

VertexOutput Main(float4 position : SV_POSITION, float3 normal : NORMAL)
{
    VertexOutput output;
    output.position = mul(position, ViewProjection);
    output.normal = normal;
    return output;
}
)";

constexpr char PreviewPS[] = R"(
float4 Main(float4 position : SV_POSITION, float3 normal : NORMAL) : SV_TARGET
{
    float3 n = normal * rsqrt(max(dot(normal, normal), 1e-12));
    float light = saturate(dot(n, normalize(float3(0.5, -0.7, 1.0))));
    float gray = 0.32 + 0.48 * light;
    return float4(gray, gray, gray, 1.0);
}
)";

class PreviewVertexFactory : public CVertexFactory
{
public:
    PreviewVertexFactory()
    {
        AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_POSITION, 0});
        AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_NORMAL, 0});
        mStride = CalcVertexStride();
    }
};

class PreviewVertexShader : public BaseShader
{
public:
    ShaderParameterMatrix viewProjection{"ViewProjection", this};
};

class PreviewApp : public Application, public MouseEventListener, public KeyEventListener
{
public:
    PreviewApp(const Scene& scene, bool wireframe)
        : Application("FBXViewer"), scene_(scene), wireframe_(wireframe)
    {
    }

    bool OnInitApp() override
    {
        if (!vertexShader_.InitFromShaderCode(BaseShader::VERTEX_SHADER, "FBXViewer.vs", PreviewVS))
            return false;
        vertexShaderHandle_.reset(vertexShader_.mDeviceHandle);
        if (!vertexShader_.viewProjection.IsBind())
        {
            std::cerr << "error: vertex shader did not bind ViewProjection\n";
            return false;
        }
        pixelShader_.reset(GRenderDevice->CreateGPUShaderObject(
            {BaseShader::PIXEL_SHADER, "FBXViewer.ps", PreviewPS}, nullptr));
        solidState_.reset(GRenderDevice->CreateRasterizerState(true, CullMode::Back, FillMode::Solid, 0, 0, false));
        wireState_.reset(GRenderDevice->CreateRasterizerState(true, CullMode::Back, FillMode::WireFrame, 0, 0, false));
        if (!pixelShader_ || !solidState_ || !wireState_)
            return false;

        std::array<double, 3> center{};
        std::array<double, 3> halfExtent{};
        for (std::size_t axis = 0; axis < center.size(); ++axis)
        {
            halfExtent[axis] = (scene_.boundsMax[axis] - scene_.boundsMin[axis]) * 0.5;
            center[axis] = (scene_.boundsMin[axis] - scene_.vertexOrigin[axis]) + halfExtent[axis];
        }
        const double radius = std::hypot(halfExtent[0], halfExtent[1], halfExtent[2]);
        if (radius <= 0.0)
        {
            std::cerr << "error: model bounds have no extent\n";
            return false;
        }

        CGeometry geometry(static_cast<uint>(scene_.vertices.size()), static_cast<uint>(scene_.indices.size() / 3));
        auto* positions = geometry.AddStream(Aurora::Vertex::USAGE_POSITION, Aurora::Vertex::TYPE_FLOAT3);
        auto* normals = geometry.AddStream(Aurora::Vertex::USAGE_NORMAL, Aurora::Vertex::TYPE_FLOAT3);
        for (std::size_t i = 0; i < scene_.vertices.size(); ++i)
        {
            std::array<float, 3> position{};
            for (std::size_t axis = 0; axis < position.size(); ++axis)
                position[axis] = static_cast<float>((scene_.vertices[i].position[axis] - center[axis]) / radius);
            std::memcpy(positions + i * sizeof(position), position.data(), sizeof(position));
            std::memcpy(normals + i * sizeof(position), scene_.vertices[i].normal.data(), sizeof(position));
        }
        auto* indices = geometry.AddStream(Aurora::Vertex::USAGE_INDEX, Aurora::Vertex::TYPE_UINT);
        std::memcpy(indices, scene_.indices.data(), scene_.indices.size() * sizeof(scene_.indices[0]));
        geometry_.reset(GRenderDevice->CreateGeometryBuffer(&geometry, &vertexFactory_));
        if (!geometry_)
            return false;

        window_ = GetHWNDFromScreen(CPlatform::MainScreen);
        GEventDisPatcher->AddMouseEventListener(this);
        GEventDisPatcher->AddKeyEventListener(this);
        return true;
    }

    void OnRender() override
    {
        uint width = 0, height = 0;
        GRenderDevice->GetFrameBufferSize(width, height);
        const float aspect = static_cast<float>(width) / height;
        const float fov = camera_.GetFov();
        const float halfFov = (std::min)(fov * 0.5f, std::atan(std::tan(fov * 0.5f) * aspect));
        const float distance = 1.1f * zoom_ / std::sin(halfFov);
        const Vector3f eye(distance * std::cos(elevation_) * std::cos(azimuth_),
                           distance * std::cos(elevation_) * std::sin(azimuth_),
                           distance * std::sin(elevation_));
        camera_.SetLookAt(eye, Vector3f::ZERO);
        const auto projection = Matrix4f::PerspectiveFovRH(
            fov, aspect, (std::max)(0.005f, distance - 1.2f), distance + 1.2f);
        vertexShader_.viewProjection = camera_.GetViewMatrix() * projection;
        vertexShader_.CommitShaderParameter();

        GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
                            Color(0.07f, 0.09f, 0.12f, 1.0f));
        GRenderDevice->BindRasterizerState(wireframe_ ? wireState_.get() : solidState_.get());
        vertexShader_.BindShader();
        GRenderDevice->BindPixelShader(pixelShader_.get());
        GRenderDevice->ExecuteOperator(RenderOperator(geometry_.get(), RenderOperator::PT_TRIANGLELIST,
            0, 0, static_cast<int32>(scene_.indices.size()), &vertexFactory_));
    }

    void OnMouseEvent(const MouseEvent& event) override
    {
        if (event.Type == MouseEvent::LButtonDown)
        {
            SetCapture(window_);
            previousMouse_ = {event.xPos, event.yPos};
        }
        else if (event.Type == MouseEvent::LButtonUp && GetCapture() == window_)
        {
            ReleaseCapture();
        }
        else if (event.Type == MouseEvent::MouseMove && GetCapture() == window_ && (event.Param & MouseEvent::PM_LButton))
        {
            azimuth_ -= (event.xPos - previousMouse_.x) * 0.008f;
            elevation_ = std::clamp(elevation_ + (event.yPos - previousMouse_.y) * 0.008f, -1.5f, 1.5f);
            previousMouse_ = {event.xPos, event.yPos};
        }
        else if (event.Type == MouseEvent::MouseWheel)
        {
            zoom_ = std::clamp(zoom_ * std::exp(-0.14f * event.zDelta / WHEEL_DELTA), 0.2f, 20.0f);
        }
    }

    void OnKeyEvent(const KeyEvent& event) override
    {
        if (event.Type != KeyEvent::KeyUp)
            return;
        if (event.Code == KeyEvent::KEYCODE_TAB)
            wireframe_ = !wireframe_;
        else if (event.Code == KeyEvent::KEYCODE_F)
            zoom_ = 1.0f;
    }

    void OnShutdownApp() override
    {
        GEventDisPatcher->RemoveMouseEventListener(this);
        GEventDisPatcher->RemoveKeyEventListener(this);
        if (window_ && GetCapture() == window_)
            ReleaseCapture();
        geometry_.reset();
        wireState_.reset();
        solidState_.reset();
        pixelShader_.reset();
        vertexShaderHandle_.reset();
        vertexShader_.mDeviceHandle = nullptr;
        vertexShader_.mGPUBuffer = nullptr;
    }

private:
    const Scene& scene_;
    bool wireframe_;
    Camera camera_;
    float azimuth_ = -0.9f;
    float elevation_ = 0.55f;
    float zoom_ = 1.0f;
    HWND window_ = nullptr;
    POINT previousMouse_{};
    PreviewVertexFactory vertexFactory_;
    PreviewVertexShader vertexShader_;
    std::unique_ptr<GPUShaderObject> vertexShaderHandle_;
    std::unique_ptr<GPUShaderObject> pixelShader_;
    std::unique_ptr<RenderStateObject> solidState_;
    std::unique_ptr<RenderStateObject> wireState_;
    std::unique_ptr<CGPUGeometryBuffer> geometry_;
};

HRESULT SavePng(Dx11Frame& image, const std::filesystem::path& output)
{
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE)
        return init;
    struct ComScope
    {
        HRESULT result;
        ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); }
    } com{init};

    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(factory.GetAddressOf()));
    if (FAILED(hr)) return hr;
    ComPtr<IWICStream> stream;
    hr = factory->CreateStream(stream.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = stream->InitializeFromFilename(output.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) return hr;

    ComPtr<IWICBitmapEncoder> encoder;
    hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmapFrameEncode> frame;
    hr = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
    if (FAILED(hr)) return hr;
    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) return hr;
    hr = frame->SetSize(image.width, image.height);
    if (FAILED(hr)) return hr;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&format);
    if (FAILED(hr)) return hr;
    if (format != GUID_WICPixelFormat32bppBGRA) return WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;

    for (std::size_t i = 0; i < image.rgba.size(); i += 4)
        std::swap(image.rgba[i], image.rgba[i + 2]);
    hr = frame->WritePixels(image.height, image.width * 4, static_cast<UINT>(image.rgba.size()), image.rgba.data());
    if (FAILED(hr)) return hr;
    hr = frame->Commit();
    if (FAILED(hr)) return hr;
    return encoder->Commit();
}

} // namespace

int RunPreview(const Scene& scene, bool wireframe, const std::filesystem::path& output)
{
    PreviewApp app(scene, wireframe);
    WindowsApplicationOptions options;
    options.title = L"FBXViewer";
    constexpr int renderFailure = 4;
    constexpr int outputFailure = 5;
    int failure = renderFailure;
    if (!output.empty())
    {
        options.width = 1280;
        options.height = 720;
        options.captureFrame = [&]()
        {
            Dx11Frame frame;
            if (!ReadDx11Frame(frame))
            {
                std::cerr << "error: DX11 back buffer readback failed\n";
                return false;
            }
            const HRESULT hr = SavePng(frame, output);
            if (FAILED(hr))
            {
                failure = outputFailure;
                std::cerr << "error: PNG output failed (0x" << std::hex << static_cast<unsigned long>(hr) << ")\n";
                return false;
            }
            return true;
        };
    }

    if (RunWindowsApplication("", options) == 0)
        return 0;
    if (failure == renderFailure)
        std::cerr << "error: DX11 preview failed. See GaEngine.log for backend diagnostics.\n";
    return failure;
}

} // namespace FbxViewer
