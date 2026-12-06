#pragma once

#include "Resource/Texture.h"

#include <array>
#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

namespace Aurora
{

class SampledDepthTargetDX11 final : public Texture
{
public:
    static std::unique_ptr<SampledDepthTargetDX11> Create(unsigned size, std::string& error);

private:
    friend class ScopedDepthPassDX11;
    explicit SampledDepthTargetDX11(const Desc& desc) : Texture(desc) {}

    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sampled_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> state_;
};

// Unbind the target from Shader inputs before writing it again.
// This scope changes native output state. Use draw submission inside the scope,
// and establish shaders and input bindings explicitly for the following pass.
class ScopedDepthPassDX11
{
public:
    explicit ScopedDepthPassDX11(SampledDepthTargetDX11& target);
    ~ScopedDepthPassDX11();
    ScopedDepthPassDX11(const ScopedDepthPassDX11&) = delete;
    ScopedDepthPassDX11& operator=(const ScopedDepthPassDX11&) = delete;

private:
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthState_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_;
    UINT stencilRef_ = 0;
    std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports_;
    UINT viewportCount_ = static_cast<UINT>(viewports_.size());
};

} // namespace Aurora
