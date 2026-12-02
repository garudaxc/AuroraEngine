#include "Core/stdheader.h"
#include "DX11/DepthPassDX11.h"

namespace Aurora
{
extern ID3D11Device* D3D11Device;
extern ID3D11DeviceContext* ImmediateContext;

std::unique_ptr<SampledDepthTargetDX11> SampledDepthTargetDX11::Create(unsigned size, std::string& error)
{
    if (!D3D11Device || !size || size > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
    {
        error = "Invalid DX11 sampled depth target size or device.";
        return {};
    }

    Desc desc{};
    desc.nWidth = desc.nHeight = size;
    desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_R32_TYPELESS;
    desc.nUsage = Surface::USAGE_DEPTHSTENCIL;
    auto result = std::unique_ptr<SampledDepthTargetDX11>(new SampledDepthTargetDX11(desc));
    D3D11_TEXTURE2D_DESC texture{};
    texture.Width = texture.Height = size;
    texture.ArraySize = texture.MipLevels = texture.SampleDesc.Count = 1;
    texture.Format = DXGI_FORMAT_R32_TYPELESS;
    texture.Usage = D3D11_USAGE_DEFAULT;
    texture.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> resource;
    if (FAILED(D3D11Device->CreateTexture2D(&texture, nullptr, resource.GetAddressOf())))
    {
        error = "Could not create the DX11 depth texture.";
        return {};
    }

    D3D11_DEPTH_STENCIL_VIEW_DESC depth{};
    depth.Format = DXGI_FORMAT_D32_FLOAT;
    depth.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC sampled{};
    sampled.Format = DXGI_FORMAT_R32_FLOAT;
    sampled.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sampled.Texture2D.MipLevels = 1;
    D3D11_DEPTH_STENCIL_DESC state{};
    state.DepthEnable = TRUE;
    state.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    state.DepthFunc = D3D11_COMPARISON_LESS;
    state.StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK;
    state.StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK;
    state.FrontFace = state.BackFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP,
        D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS};
    if (FAILED(D3D11Device->CreateDepthStencilView(resource.Get(), &depth, result->depth_.GetAddressOf())) ||
        FAILED(D3D11Device->CreateShaderResourceView(resource.Get(), &sampled, result->sampled_.GetAddressOf())) ||
        FAILED(D3D11Device->CreateDepthStencilState(&state, result->state_.GetAddressOf())))
    {
        error = "Could not create the DX11 depth views or depth state.";
        return {};
    }

    result->HALHandle = result->sampled_.Get();
    return result;
}

ScopedDepthPassDX11::ScopedDepthPassDX11(SampledDepthTargetDX11& target) : context_(ImmediateContext)
{
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets{};
    context_->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), depth_.GetAddressOf());
    for (size_t i = 0; i < targets.size(); ++i)
        targets_[i].Attach(targets[i]);
    context_->OMGetDepthStencilState(depthState_.GetAddressOf(), &stencilRef_);
    context_->RSGetState(rasterizer_.GetAddressOf());
    context_->RSGetViewports(&viewportCount_, viewports_.data());

    const auto& desc = target.GetDesc();
    const D3D11_VIEWPORT viewport{0, 0, float(desc.nWidth), float(desc.nHeight), 0, 1};
    context_->OMSetRenderTargets(0, nullptr, target.depth_.Get());
    context_->OMSetDepthStencilState(target.state_.Get(), 0);
    context_->RSSetViewports(1, &viewport);
    context_->ClearDepthStencilView(target.depth_.Get(), D3D11_CLEAR_DEPTH, 1, 0);
}

ScopedDepthPassDX11::~ScopedDepthPassDX11()
{
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets{};
    UINT count = 0;
    for (UINT i = 0; i < targets.size(); ++i)
    {
        targets[i] = targets_[i].Get();
        if (targets[i])
            count = i + 1;
    }
    context_->OMSetRenderTargets(count, count ? targets.data() : nullptr, depth_.Get());
    context_->OMSetDepthStencilState(depthState_.Get(), stencilRef_);
    context_->RSSetState(rasterizer_.Get());
    context_->RSSetViewports(viewportCount_, viewports_.data());
}

} // namespace Aurora
