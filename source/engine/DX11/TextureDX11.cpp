#include "DX11/DX11Internal.h"
#include "Core/Log.h"
#include "DDSTextureLoader.h"
#include "Resource/FileSystem.h"
#include "System/Util.h"
#include "stb/stb_image.h"

#include <limits>

namespace Aurora
{
using Microsoft::WRL::ComPtr;

namespace
{

class SampledTextureDx11 final : public Texture
{
public:
    SampledTextureDx11(const Desc& desc, Type type, ComPtr<ID3D11ShaderResourceView> view)
        : Texture(desc), view_(std::move(view))
    {
        type_ = type;
        HALHandle = view_.Get();
    }

private:
    ComPtr<ID3D11ShaderResourceView> view_;
};

} // namespace

std::unique_ptr<Texture> RendererDx11::CreateTexture2D(const Texture::Desc& desc, const Texture::InitialData& data)
{
    if (!data.pixels || desc.nWidth == 0 || desc.nHeight == 0 ||
        desc.nWidth > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || desc.nHeight > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        desc.nMipLevels != 1 || desc.nDepth != 1 || desc.nUsage != Surface::USAGE_DEFAULT || desc.bDynamic || desc.bMultiSample ||
        (desc.nFormat != Surface::FMT_R8G8B8A8 && desc.nFormat != Surface::FMT_R8G8B8A8_SRGB))
        return {};

    const uint rowBytes = desc.nWidth * Surface::GetStride(desc.nFormat);
    const uint64 requiredSize = uint64(desc.nHeight - 1) * data.rowPitch + rowBytes;
    if (data.rowPitch < rowBytes || data.size < requiredSize)
        return {};

    D3D11_TEXTURE2D_DESC native{};
    native.Width = desc.nWidth;
    native.Height = desc.nHeight;
    native.MipLevels = 1;
    native.ArraySize = 1;
    native.Format = FormatEngineToD3D(desc.nFormat);
    native.SampleDesc.Count = 1;
    native.Usage = D3D11_USAGE_IMMUTABLE;
    native.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA initial{data.pixels, data.rowPitch, 0};

    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(D3D11Device->CreateTexture2D(&native, &initial, texture.GetAddressOf())) ||
        FAILED(D3D11Device->CreateShaderResourceView(texture.Get(), nullptr, view.GetAddressOf())))
        return {};

    return std::make_unique<SampledTextureDx11>(desc, Texture::TP_2D, std::move(view));
}

Texture* RendererDx11::CreateTexture(File* file)
{
    const auto size = file->Size();
    if (!size || size > (std::numeric_limits<int>::max)())
        return nullptr;
    vector<uint8> bytes(size);
    if (!file->Read(bytes.data(), static_cast<int>(size)))
        return nullptr;

    if (Util::GetFileNameExt(file->Pathname()) == "dds")
    {
        ComPtr<ID3D11Resource> resource;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(DirectX::CreateDDSTextureFromMemory(D3D11Device, bytes.data(), bytes.size(),
            resource.GetAddressOf(), view.GetAddressOf(), 0, nullptr)))
        {
            GLog->Error("create texture from %s failed!", file->Pathname().c_str());
            return nullptr;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
        view->GetDesc(&viewDesc);
        if (viewDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D &&
            viewDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURECUBE)
            return nullptr;

        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource.As(&texture)))
            return nullptr;
        D3D11_TEXTURE2D_DESC native{};
        texture->GetDesc(&native);
        Texture::Desc desc{};
        desc.nWidth = native.Width;
        desc.nHeight = native.Height;
        desc.nDepth = 1;
        desc.nMipLevels = native.MipLevels;
        desc.nFormat = FormatD3DToEngine(native.Format);
        desc.bMultiSample = native.SampleDesc.Count > 1;
        desc.bDynamic = native.Usage == D3D11_USAGE_DYNAMIC;
        const auto type = viewDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBE ? Texture::TP_CUBE : Texture::TP_2D;
        return new SampledTextureDx11(desc, type, std::move(view));
    }

    int width = 0, height = 0, channels = 0;
    const std::unique_ptr<uint8, decltype(&stbi_image_free)> pixels(
        stbi_load_from_memory(bytes.data(), static_cast<int>(size), &width, &height, &channels, STBI_rgb_alpha),
        &stbi_image_free);
    std::unique_ptr<Texture> texture;
    if (pixels && width > 0 && height > 0)
    {
        Texture::Desc desc{};
        desc.nWidth = width;
        desc.nHeight = height;
        desc.nDepth = desc.nMipLevels = 1;
        desc.nFormat = Surface::FMT_R8G8B8A8;
        const uint rowPitch = static_cast<uint>(width) * 4;
        texture = CreateTexture2D(desc, {pixels.get(), size_t(rowPitch) * height, rowPitch});
    }
    if (!texture)
        GLog->Error("create texture from %s failed!", file->Pathname().c_str());
    return texture.release();
}

Texture* RendererDx11::CreateTexture(Texture::Type, const Texture::Desc&)
{
    return nullptr;
}

RenderTarget* RendererDx11::CreateRenderTarget(const RenderTarget::Desc& desc)
{
    RenderTarget* pRT = new RenderTarget(desc);

    D3D11_TEXTURE2D_DESC rtDesc;
    ZeroMemory(&rtDesc, sizeof(D3D11_TEXTURE2D_DESC));
    rtDesc.ArraySize = 1;
    rtDesc.Usage = D3D11_USAGE_DEFAULT;
    rtDesc.Format = FormatEngineToD3D(desc.nFormat);
    rtDesc.Width = pRT->GetRealWidth();
    rtDesc.Height = pRT->GetRealHeight();
    rtDesc.MipLevels = 1;
    rtDesc.SampleDesc.Count = 1;
    rtDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (desc.nUsage == Surface::USAGE_RENDERTARGET)
    {
        rtDesc.BindFlags |= D3D11_BIND_RENDER_TARGET;
    }
    else if (desc.nUsage == Surface::USAGE_DEPTHSTENCIL)
    {
        rtDesc.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
        if (desc.nFormat == Surface::FMT_D16)
        {
            rtDesc.Format = DXGI_FORMAT_R16_TYPELESS;
        }
    }

    HRESULT hr = S_OK;

    ID3D11Texture2D* pD3DTex = nullptr;
    hr = D3D11Device->CreateTexture2D(&rtDesc, nullptr, &pD3DTex);
    if (FAILED(hr))
    {
        GLog->Error("CreateRenderTarget failed!");
        return nullptr;
    }

    ULONG refCnt = pD3DTex->AddRef();
    refCnt = pD3DTex->Release();

    DXGI_FORMAT fmt = rtDesc.Format;
    if (desc.nFormat == Surface::FMT_D16)
    {
        fmt = DXGI_FORMAT_R16_UNORM;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC DescRV;
    DescRV.Format = fmt;
    DescRV.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    DescRV.Texture2D.MipLevels = 1;
    DescRV.Texture2D.MostDetailedMip = 0;
    ID3D11ShaderResourceView* pShaderResourceView = nullptr;

    hr = D3D11Device->CreateShaderResourceView(pD3DTex, &DescRV, &pShaderResourceView);
    if (FAILED(hr))
    {
        GLog->Error("CreateRenderTarget failed!");
        return nullptr;
    }

    refCnt = pD3DTex->AddRef();
    refCnt = pD3DTex->Release();

    pRT->HALHandle = pShaderResourceView;

    Dx11TextureBind* pBind = new Dx11TextureBind;
    pBind->pTexture = pD3DTex;

    if (desc.nUsage == Surface::USAGE_RENDERTARGET)
    {
        ID3D11RenderTargetView* pRTView = nullptr;
        D3D11_RENDER_TARGET_VIEW_DESC DescRT;
        DescRT.Format = fmt;
        DescRT.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        DescRT.Texture2D.MipSlice = 0;
        hr = D3D11Device->CreateRenderTargetView(pD3DTex, &DescRT, &pRTView);

        if (FAILED(hr))
        {
            GLog->Error("CreateRenderTarget failed!");
            return nullptr;
        }

        pBind->pRTView = pRTView;
    }
    else if (desc.nUsage == Surface::USAGE_DEPTHSTENCIL)
    {
        if (desc.nFormat == Surface::FMT_D16)
        {
            fmt = DXGI_FORMAT_D16_UNORM;
        }
        ID3D11DepthStencilView* pDSView = nullptr;
        D3D11_DEPTH_STENCIL_VIEW_DESC DescRT;
        DescRT.Format = fmt;
        DescRT.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        DescRT.Texture2D.MipSlice = 0;
        hr = D3D11Device->CreateDepthStencilView(pD3DTex, &DescRT, &pDSView);

        if (FAILED(hr))
        {
            GLog->Error("CreateRenderTarget failed!");
            return nullptr;
        }

        pBind->pDSView = pDSView;
    }

    refCnt = pD3DTex->AddRef();
    refCnt = pD3DTex->Release();

    pRT->HALHandleRT = pBind;

    return pRT;
}

} // namespace Aurora
