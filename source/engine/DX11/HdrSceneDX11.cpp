#include "Core/stdheader.h"
#include "DX11/HdrSceneDX11.h"
#include "DX11/StudioEnvironmentDX11.h"
#include "Render/Renderer.h"
#include "Scene/CGeometry.h"

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cmath>
#include <cstring>

namespace Aurora
{
extern ID3D11Device* D3D11Device;
extern ID3D11DeviceContext* ImmediateContext;

namespace
{
using Microsoft::WRL::ComPtr;

constexpr RasterizerDesc FullscreenRasterizer{false, CullMode::None, FillMode::Solid};

struct FullscreenProgram
{
    ShaderProgramDX11 program;
    ShaderProgramDX11::Parameters view, material, object;

    bool Create(ShaderAssetsDX11& assets, const char* id, const CVertexFactory& factory, std::string& error)
    {
        auto asset = assets.Load(id, error);
        if (!asset)
            return false;
        if (asset->pass != FullscreenPassDX11)
        {
            error = asset->id + ": expected a Fullscreen pass.";
            return false;
        }
        if (!program.Create(std::move(asset), error))
            return false;
        if (!program.Prepare(factory))
        {
            error = std::string(id) + ": incompatible fullscreen vertex layout.";
            return false;
        }
        view = program.MakeParameters(ShaderScopeDX11::View);
        material = program.MakeParameters(ShaderScopeDX11::Material);
        object = program.MakeParameters(ShaderScopeDX11::Draw);
        return true;
    }

    bool Draw(const RenderOperator& triangle) { return program.Draw(triangle, view, material, object); }
};

class HdrTarget final : public Texture
{
public:
    static std::unique_ptr<HdrTarget> Create(unsigned width, unsigned height)
    {
        Desc desc{};
        desc.nWidth = width;
        desc.nHeight = height;
        desc.nDepth = desc.nMipLevels = 1;
        desc.nFormat = Surface::FMT_A16B16G16R16F;
        desc.nUsage = Surface::USAGE_RENDERTARGET;
        auto target = std::unique_ptr<HdrTarget>(new HdrTarget(desc));

        D3D11_TEXTURE2D_DESC native{};
        native.Width = width;
        native.Height = height;
        native.ArraySize = native.MipLevels = native.SampleDesc.Count = 1;
        native.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        native.Usage = D3D11_USAGE_DEFAULT;
        native.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> resource;
        if (FAILED(D3D11Device->CreateTexture2D(&native, nullptr, resource.GetAddressOf())) ||
            FAILED(D3D11Device->CreateRenderTargetView(resource.Get(), nullptr, target->color.GetAddressOf())) ||
            FAILED(D3D11Device->CreateShaderResourceView(resource.Get(), nullptr, target->sampled_.GetAddressOf())))
            return {};
        target->HALHandle = target->sampled_.Get();
        return target;
    }

    ComPtr<ID3D11RenderTargetView> color;

private:
    explicit HdrTarget(const Desc& desc) : Texture(desc) {}
    ComPtr<ID3D11ShaderResourceView> sampled_;
};

class ScopedSceneOutput
{
public:
    ScopedSceneOutput()
    {
        ImmediateContext->OMGetRenderTargets(1, output.GetAddressOf(), depth.GetAddressOf());
        ImmediateContext->OMGetBlendState(blend_.GetAddressOf(), blendFactor_, &sampleMask_);
        ImmediateContext->RSGetState(rasterizer_.GetAddressOf());
    }

    ~ScopedSceneOutput()
    {
        ImmediateContext->OMSetRenderTargets(1, output.GetAddressOf(), depth.Get());
        RestoreDrawState();
    }

    void RestoreDrawState() const
    {
        ImmediateContext->OMSetBlendState(blend_.Get(), blendFactor_, sampleMask_);
        ImmediateContext->RSSetState(rasterizer_.Get());
    }

    ComPtr<ID3D11RenderTargetView> output;
    ComPtr<ID3D11DepthStencilView> depth;

private:
    ComPtr<ID3D11BlendState> blend_;
    float blendFactor_[4]{};
    UINT sampleMask_ = 0;
    ComPtr<ID3D11RasterizerState> rasterizer_;
};
} // namespace

struct HdrSceneDX11::Resources
{
    ComPtr<ID3D11Device> device;
    CVertexFactory factory;
    std::unique_ptr<CGPUGeometryBuffer> geometry;
    std::unique_ptr<HdrTarget> target;
    FullscreenProgram sky, tonemap;
    ShaderProgramDX11::Parameter clipToSky, exposure, sceneColor;
};

HdrSceneDX11::HdrSceneDX11() = default;
HdrSceneDX11::~HdrSceneDX11() = default;

bool HdrSceneDX11::Create(ShaderAssetsDX11& assets, Texture& skyCube, std::string& error)
{
    error.clear();
    if (!D3D11Device || !ImmediateContext)
    {
        error = "The HDR scene pass requires a DX11 device.";
        return false;
    }
    auto next = std::make_unique<Resources>();
    next->device = D3D11Device;
    next->factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    next->factory.mStride = 3 * sizeof(float);
    const float positions[] = {-1, -1, 0, -1, 3, 0, 3, -1, 0};
    const uint32_t indices[] = {0, 1, 2};
    CGeometry triangle(3, 1);
    std::memcpy(triangle.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), positions, sizeof(positions));
    std::memcpy(triangle.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), indices, sizeof(indices));
    next->geometry.reset(CreateShaderGeometryDX11(&triangle, &next->factory));
    if (!next->geometry)
    {
        error = "Could not create the DX11 fullscreen triangle.";
        return false;
    }
    if (!next->sky.Create(assets, SkyShaderId, next->factory, error) ||
        !next->tonemap.Create(assets, TonemapShaderId, next->factory, error))
        return false;

    next->clipToSky = next->sky.program.Find(ShaderScopeDX11::View, "ClipToSky");
    const auto radiance = next->sky.program.FindShaderResource(ShaderValueType::TextureCube, "EnvironmentRadiance");
    const auto sampler = next->sky.program.FindShaderResource(ShaderValueType::Sampler, "EnvironmentSampler");
    next->exposure = next->tonemap.program.Find(ShaderScopeDX11::View, "ExposureEV");
    next->sceneColor = next->tonemap.program.FindShaderResource(ShaderValueType::Texture2D, "SceneColor");
    if (!next->sky.view.Set(next->clipToSky, Matrix4f::IDENTITY) ||
        !next->sky.material.SetTexture(radiance, &skyCube) ||
        !next->sky.material.SetSampler(sampler, &StudioEnvironmentDX11::Sampler) ||
        !next->tonemap.view.Set(next->exposure, 0.0f) || !next->tonemap.material.SetTexture(next->sceneColor, nullptr))
    {
        error = "Invalid DX11 sky or tonemap Shader parameters.";
        return false;
    }
    resources_ = std::move(next);
    return true;
}

void HdrSceneDX11::Reset()
{
    resources_.reset();
}

bool HdrSceneDX11::Draw(unsigned width, unsigned height, const Matrix4f* clipToSky, float exposureEv,
    const std::function<void()>& drawOpaque, std::string& error)
{
    error.clear();
    if (!resources_ || resources_->device.Get() != D3D11Device || !width || !height)
    {
        error = "Invalid device or size for the DX11 HDR scene pass.";
        return false;
    }
    if (!std::isfinite(exposureEv) || exposureEv < -8.0f || exposureEv > 8.0f)
    {
        error = "The DX11 HDR scene exposure must be between -8 and 8 EV.";
        return false;
    }
    auto& data = *resources_;
    if (!data.target || data.target->GetDesc().nWidth != width || data.target->GetDesc().nHeight != height)
    {
        auto target = HdrTarget::Create(width, height);
        if (!target)
        {
            error = "Could not create the DX11 RGBA16F scene target.";
            return false;
        }
        data.target = std::move(target);
    }

    const ScopedSceneOutput previous;
    if (!previous.output)
    {
        error = "The DX11 HDR scene pass requires a bound output target.";
        return false;
    }
    auto* hdrColor = data.target->color.Get();
    const RenderOperator triangle(data.geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &data.factory);
    const float clearColor[] = {0, 0, 0, 0};
    ImmediateContext->ClearRenderTargetView(hdrColor, clearColor);
    if (clipToSky)
    {
        ImmediateContext->OMSetRenderTargets(1, &hdrColor, nullptr);
        ImmediateContext->OMSetBlendState(nullptr, nullptr, ~0u);
        data.sky.view.Set(data.clipToSky, *clipToSky);
        if (!GRenderDevice->SetRasterizerState(FullscreenRasterizer) || !data.sky.Draw(triangle))
        {
            error = "Could not draw the DX11 studio sky.";
            return false;
        }
        previous.RestoreDrawState();
    }
    if (drawOpaque)
    {
        ImmediateContext->OMSetRenderTargets(1, &hdrColor, previous.depth.Get());
        drawOpaque();
    }

    auto* output = previous.output.Get();
    ImmediateContext->OMSetRenderTargets(1, &output, nullptr);
    ImmediateContext->OMSetBlendState(nullptr, nullptr, ~0u);
    data.tonemap.view.Set(data.exposure, exposureEv);
    data.tonemap.material.SetTexture(data.sceneColor, data.target.get());
    const bool drawn = GRenderDevice->SetRasterizerState(FullscreenRasterizer) && data.tonemap.Draw(triangle);
    data.tonemap.material.SetTexture(data.sceneColor, nullptr);
    if (!drawn)
        error = "Could not draw the DX11 tonemap pass.";
    return drawn;
}

} // namespace Aurora
