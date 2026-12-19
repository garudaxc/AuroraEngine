#include "DX11/DX11Internal.h"
#include "Core/Log.h"
#include "Core/Profiler.h"

#include <algorithm>

namespace Aurora
{
using Microsoft::WRL::ComPtr;

RenderStateObject* RendererDx11::CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode,
    FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable)
{
    D3D11_RASTERIZER_DESC desc = { 0 };
    desc.FillMode = MapFillMode(fillMode);
    desc.CullMode = MapCullMode(cullMode);
    desc.FrontCounterClockwise = (BOOL)FrontCounterClockwise;
    desc.DepthBias = DepthBias;
    desc.DepthBiasClamp = 0.0f;
    desc.SlopeScaledDepthBias = SlopeScaledDepthBias * 0.001f;
    desc.DepthClipEnable = TRUE;
    desc.ScissorEnable = FALSE;
    desc.MultisampleEnable = FALSE;
    desc.AntialiasedLineEnable = (BOOL)AntialiasedLineEnable;

    ComPtr<ID3D11RasterizerState> rasterizerState;
    if (FAILED(D3D11Device->CreateRasterizerState(&desc, rasterizerState.GetAddressOf())))
    {
        GLog->Error("create d3d11 Rasterizer state object failed!");
        return nullptr;
    }

    auto obj = std::make_unique<RenderStateObjectDx11>();
    obj->Flag = (int)RenderStateFlag::RASTERIZER;
    obj->RasterizerState = std::move(rasterizerState);

    return obj.release();
}

void RendererDx11::BindRasterizerState(RenderStateObject* handle)
{
    RenderStateObjectDx11* obj = (RenderStateObjectDx11*)handle;
    assert(obj->Flag == (int)RenderStateFlag::RASTERIZER);
    ImmediateContext->RSSetState(obj->RasterizerState.Get());
}

bool RendererDx11::SetRasterizerState(const RasterizerDesc& desc)
{
    const auto cached = std::find_if(rasterizerStates_.begin(), rasterizerStates_.end(),
        [&](const auto& item) { return item.first == desc; });
    if (cached != rasterizerStates_.end())
    {
        BindRasterizerState(cached->second.get());
        Profiler::Get().RecordPipelineStateChange();
        return true;
    }

    std::unique_ptr<RenderStateObject> state(CreateRasterizerState(desc.frontCounterClockwise,
        desc.cullMode, desc.fillMode, desc.depthBias, desc.slopeScaledDepthBias, desc.antialiasedLine));
    if (!state)
        return false;
    rasterizerStates_.emplace_back(desc, std::move(state));
    BindRasterizerState(rasterizerStates_.back().second.get());
    Profiler::Get().RecordPipelineStateChange();
    return true;
}

RenderStateObject* RendererDx11::CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend,
    BlendOp op, uint8 WriteMask, bool AlphaToCoverageEnable)
{
    D3D11_BLEND_DESC desc = { 0 };
    desc.AlphaToCoverageEnable = AlphaToCoverageEnable;
    desc.IndependentBlendEnable = FALSE;
    desc.RenderTarget[0].BlendEnable = (BOOL)BlendEnable;
    desc.RenderTarget[0].SrcBlend = MapBlendFactor(SrcBlend);
    desc.RenderTarget[0].DestBlend = MapBlendFactor(DestBlend);
    desc.RenderTarget[0].BlendOp = MapBlendOp(op);

    // Independent alpha blend is not supported yet.
    desc.RenderTarget[0].SrcBlendAlpha = MapBlendFactor(SrcBlend);
    desc.RenderTarget[0].DestBlendAlpha = MapBlendFactor(DestBlend);
    desc.RenderTarget[0].BlendOpAlpha = MapBlendOp(op);
    desc.RenderTarget[0].RenderTargetWriteMask = WriteMask & D3D11_COLOR_WRITE_ENABLE_ALL;

    ID3D11BlendState* blendState = nullptr;
    if (FAILED(D3D11Device->CreateBlendState(&desc, &blendState)))
    {
        GLog->Error("create d3d11 blend state object failed!");
        return nullptr;
    }

    RenderStateObjectDx11* obj = new RenderStateObjectDx11();
    obj->Flag = (int)RenderStateFlag::BLEND;
    obj->BlendState.Attach(blendState);

    return obj;
}

void RendererDx11::BindBlendState(RenderStateObject* handle, const Color& BlendFactor)
{
    RenderStateObjectDx11* obj = (RenderStateObjectDx11*)handle;
    assert(obj->Flag == (int)RenderStateFlag::BLEND);
    ImmediateContext->OMSetBlendState(obj->BlendState.Get(), BlendFactor.Ptr(), 0xffffffff);
}

bool RendererDx11::SetDepthStencilState(const DepthStencilDesc& desc, uint32 stencilRef)
{
    if (!D3D11Device || !ImmediateContext)
        return false;

    const auto cached = std::find_if(depthStencilStates_.begin(), depthStencilStates_.end(),
        [&](const auto& item) { return item.first == desc; });
    if (cached != depthStencilStates_.end())
    {
        ImmediateContext->OMSetDepthStencilState(cached->second.Get(), stencilRef);
        Profiler::Get().RecordPipelineStateChange();
        return true;
    }

    D3D11_DEPTH_STENCIL_DESC native{};
    native.DepthEnable = desc.depthEnable ? TRUE : FALSE;
    native.DepthWriteMask = desc.depthWrite ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    native.DepthFunc = MapCmpFunc(desc.depthFunc);
    native.StencilEnable = desc.stencilEnable ? TRUE : FALSE;
    native.StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK;
    native.StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK;
    native.FrontFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP,
        D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS};
    native.BackFace = native.FrontFace;

    ComPtr<ID3D11DepthStencilState> state;
    if (FAILED(D3D11Device->CreateDepthStencilState(&native, state.GetAddressOf())))
    {
        GLog->Error("create d3d11 depth stencil state object failed!");
        return false;
    }

    depthStencilStates_.emplace_back(desc, state);
    ImmediateContext->OMSetDepthStencilState(state.Get(), stencilRef);
    Profiler::Get().RecordPipelineStateChange();
    return true;
}

bool RendererDx11::SetBlendState(const BlendDesc& desc, const Color& blendFactor)
{
    if (!D3D11Device || !ImmediateContext)
        return false;

    const auto cached = std::find_if(blendStates_.begin(), blendStates_.end(),
        [&](const auto& item) { return item.first == desc; });
    if (cached != blendStates_.end())
    {
        ImmediateContext->OMSetBlendState(cached->second.Get(), blendFactor.Ptr(), 0xffffffffu);
        Profiler::Get().RecordPipelineStateChange();
        return true;
    }

    D3D11_BLEND_DESC native{};
    native.AlphaToCoverageEnable = desc.alphaToCoverage ? TRUE : FALSE;
    native.IndependentBlendEnable = FALSE;
    native.RenderTarget[0].BlendEnable = desc.blendEnable ? TRUE : FALSE;
    native.RenderTarget[0].SrcBlend = MapBlendFactor(desc.srcBlend);
    native.RenderTarget[0].DestBlend = MapBlendFactor(desc.destBlend);
    native.RenderTarget[0].BlendOp = MapBlendOp(desc.blendOp);
    native.RenderTarget[0].SrcBlendAlpha = MapBlendFactor(desc.srcBlend);
    native.RenderTarget[0].DestBlendAlpha = MapBlendFactor(desc.destBlend);
    native.RenderTarget[0].BlendOpAlpha = MapBlendOp(desc.blendOp);
    native.RenderTarget[0].RenderTargetWriteMask = desc.writeMask & D3D11_COLOR_WRITE_ENABLE_ALL;

    ComPtr<ID3D11BlendState> state;
    if (FAILED(D3D11Device->CreateBlendState(&native, state.GetAddressOf())))
    {
        GLog->Error("create d3d11 cached blend state object failed!");
        return false;
    }

    blendStates_.emplace_back(desc, state);
    ImmediateContext->OMSetBlendState(state.Get(), blendFactor.Ptr(), 0xffffffffu);
    Profiler::Get().RecordPipelineStateChange();
    return true;
}

} // namespace Aurora
