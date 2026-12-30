#include "DX11/DX11Internal.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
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

    ComPtr<ID3D11UnorderedAccessView> writable;
    vector<ComPtr<ID3D11ShaderResourceView>> mipSrvs;
    vector<ComPtr<ID3D11UnorderedAccessView>> mipUavs;
private:
    ComPtr<ID3D11ShaderResourceView> view_;
};

class OwnedRenderTargetDx11 final : public RenderTarget
{
public:
    OwnedRenderTargetDx11(const Desc& desc, ComPtr<ID3D11Texture2D> texture,
        ComPtr<ID3D11ShaderResourceView> srv, ComPtr<ID3D11RenderTargetView> rtv,
        ComPtr<ID3D11DepthStencilView> dsv)
        : RenderTarget(desc), texture_(std::move(texture)), srv_(std::move(srv)),
          rtv_(std::move(rtv)), dsv_(std::move(dsv))
    {
        type_ = Texture::TP_2D;
        HALHandle = srv_.Get();
        bind_.pTexture = texture_.Get();
        if (dsv_)
            bind_.pDSView = dsv_.Get();
        else
            bind_.pRTView = rtv_.Get();
        HALHandleRT = &bind_;
    }

private:
    ComPtr<ID3D11Texture2D> texture_;
    ComPtr<ID3D11ShaderResourceView> srv_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID3D11DepthStencilView> dsv_;
    Dx11TextureBind bind_{};
};

uint BytesPerPixelDX11(DXGI_FORMAT format, Surface::Format engineFormat)
{
    switch (format)
    {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return 16;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
        return 8;
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return 4;
    case DXGI_FORMAT_R8_UNORM: return 1;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_FLOAT:
        return 2;
    default:
        return Surface::GetStride(engineFormat);
    }
}

} // namespace

std::unique_ptr<Texture> RendererDx11::CreateComputeTexture(const Texture::Desc& desc)
{
    if (!SupportsCompute() || !desc.nWidth || !desc.nHeight || desc.nDepth != 1 ||
        desc.nWidth > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        desc.nHeight > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        desc.nUsage != Surface::USAGE_DEFAULT || desc.bDynamic || desc.bMultiSample ||
        (desc.nFormat != Surface::FMT_R8G8B8A8 && desc.nFormat != Surface::FMT_A16B16G16R16F &&
            desc.nFormat != Surface::FMT_R16F && desc.nFormat != Surface::FMT_R32F))
        return {};

    uint maxMips = 1;
    uint maxDim = (std::max)(desc.nWidth, desc.nHeight);
    while (maxDim > 1)
    {
        maxDim >>= 1;
        ++maxMips;
    }
    const uint finalMips = desc.nMipLevels == 0 ? maxMips : desc.nMipLevels;
    if (finalMips == 0 || finalMips > maxMips || finalMips > 16)
        return {};

    const DXGI_FORMAT nativeFormat = FormatEngineToD3D(desc.nFormat);
    D3D11_TEXTURE2D_DESC native{};
    native.Width = desc.nWidth;
    native.Height = desc.nHeight;
    native.MipLevels = finalMips;
    native.ArraySize = 1;
    native.SampleDesc.Count = 1;
    native.Format = nativeFormat;
    native.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

    D3D11_SHADER_RESOURCE_VIEW_DESC fullSrvDesc{};
    fullSrvDesc.Format = nativeFormat;
    fullSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    fullSrvDesc.Texture2D.MostDetailedMip = 0;
    fullSrvDesc.Texture2D.MipLevels = finalMips;

    ComPtr<ID3D11Texture2D> image;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(D3D11Device->CreateTexture2D(&native, nullptr, &image)) ||
        FAILED(D3D11Device->CreateShaderResourceView(image.Get(), &fullSrvDesc, &view)))
        return {};

    Texture::Desc outDesc = desc;
    outDesc.nMipLevels = finalMips;
    auto result = std::make_unique<SampledTextureDx11>(outDesc, Texture::TP_2D, std::move(view));
    result->mipSrvs.resize(finalMips);
    result->mipUavs.resize(finalMips);
    for (uint mip = 0; mip < finalMips; ++mip)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC mipSrvDesc{};
        mipSrvDesc.Format = nativeFormat;
        mipSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        mipSrvDesc.Texture2D.MostDetailedMip = mip;
        mipSrvDesc.Texture2D.MipLevels = 1;
        if (FAILED(D3D11Device->CreateShaderResourceView(image.Get(), &mipSrvDesc, &result->mipSrvs[mip])))
            return {};

        D3D11_UNORDERED_ACCESS_VIEW_DESC mipUavDesc{};
        mipUavDesc.Format = nativeFormat;
        mipUavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        mipUavDesc.Texture2D.MipSlice = mip;
        if (FAILED(D3D11Device->CreateUnorderedAccessView(image.Get(), &mipUavDesc, &result->mipUavs[mip])))
            return {};
    }
    result->writable = result->mipUavs[0];
    return result;
}

ID3D11ShaderResourceView* GetDx11TextureSrv(const Texture* texture, uint32 mipLevel)
{
    if (!texture || !texture->HALHandle)
        return nullptr;
    if (mipLevel == TextureView::kAllMips)
        return static_cast<ID3D11ShaderResourceView*>(texture->HALHandle);
    if (const auto* sampled = dynamic_cast<const SampledTextureDx11*>(texture))
    {
        if (mipLevel < sampled->mipSrvs.size())
            return sampled->mipSrvs[mipLevel].Get();
        if (mipLevel == 0 && sampled->GetDesc().nMipLevels <= 1)
            return static_cast<ID3D11ShaderResourceView*>(texture->HALHandle);
        return nullptr;
    }
    if (mipLevel == 0 && texture->GetDesc().nMipLevels <= 1)
        return static_cast<ID3D11ShaderResourceView*>(texture->HALHandle);
    return nullptr;
}

ID3D11UnorderedAccessView* GetDx11TextureUav(Texture* texture, uint32 mipLevel)
{
    auto* sampled = dynamic_cast<SampledTextureDx11*>(texture);
    if (!sampled || mipLevel >= sampled->mipUavs.size())
        return nullptr;
    return sampled->mipUavs[mipLevel].Get();
}

namespace
{
// Only active for explicit profiling. End the disjoint interval even on a bad binding.
struct TextureTimer
{
    ComPtr<ID3D11Query> frequency, start, stop;
    double* elapsed = nullptr;
    explicit TextureTimer(double* ms)
    {
        if (!ms) return;
        D3D11_QUERY_DESC interval{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        D3D11_QUERY_DESC stamp{D3D11_QUERY_TIMESTAMP, 0};
        if (FAILED(D3D11Device->CreateQuery(&interval, &frequency)) ||
            FAILED(D3D11Device->CreateQuery(&stamp, &start)) || FAILED(D3D11Device->CreateQuery(&stamp, &stop)))
            return;
        ImmediateContext->Begin(frequency.Get());
        ImmediateContext->End(start.Get());
        elapsed = ms;
    }
    ~TextureTimer()
    {
        if (!elapsed) return;
        ImmediateContext->End(stop.Get());
        ImmediateContext->End(frequency.Get());
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
        UINT64 a = 0, b = 0;
        const auto deadline = GetTickCount64() + 5000;
        HRESULT status;
        while ((status = ImmediateContext->GetData(frequency.Get(), &clock, sizeof(clock), 0)) == S_FALSE)
        {
            if (GetTickCount64() >= deadline) return;
            SwitchToThread();
        }
        if (status == S_OK && !clock.Disjoint && clock.Frequency &&
            ImmediateContext->GetData(start.Get(), &a, sizeof(a), 0) == S_OK &&
            ImmediateContext->GetData(stop.Get(), &b, sizeof(b), 0) == S_OK)
            *elapsed = double(b - a) * 1000.0 / double(clock.Frequency);
    }
};
} // namespace

bool RendererDx11::DispatchTextures(const TextureDispatch* passes, size_t count, double* elapsed)
{
    if (!passes || !count || !ImmediateContext || !SupportsCompute())
        return false;
    TextureTimer timer(elapsed);
    for (size_t i = 0; i < count; ++i)
    {
        const auto& pass = passes[i];
        const auto* shader = dynamic_cast<const GPUShaderObjectDX11*>(pass.shader);
        const auto* output = dynamic_cast<const SampledTextureDx11*>(pass.output);
        const auto* constants = dynamic_cast<const GPUBufferDX11*>(pass.constants);
        if (!shader || !shader->ComputeShader || !output || !output->writable ||
            !constants || !constants->IsCurrentDevice() || !pass.groupsX || !pass.groupsY)
            return false;

        ComPtr<ID3D11Device> owner;
        output->writable->GetDevice(&owner);
        if (owner.Get() != D3D11Device)
            return false;
        ID3D11ShaderResourceView* inputs[3]{};
        for (size_t j = 0; j < 3; ++j)
        {
            const auto* input = pass.inputs[j];
            if (!input || input == output || input->GetType() != Texture::TP_2D || !input->HALHandle)
                return false;
            inputs[j] = static_cast<ID3D11ShaderResourceView*>(input->HALHandle);
            inputs[j]->GetDevice(owner.ReleaseAndGetAddressOf());
            if (owner.Get() != D3D11Device)
                return false;
        }
        if (!SetShaderSampler(ShaderStage::Compute, 0, &pass.sampler))
            return false;
        auto* cb = constants->Buffer();
        auto* uav = output->writable.Get();
        BeginLabel("TextureGen");
        NameOutput(uav, "TextureGen", "Output");
        ImmediateContext->CSSetShader(shader->ComputeShader, nullptr, 0);
        ImmediateContext->CSSetConstantBuffers(0, 1, &cb);
        ImmediateContext->CSSetShaderResources(0, 3, inputs);
        ImmediateContext->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        ImmediateContext->Dispatch(pass.groupsX, pass.groupsY, 1);
        EndLabel();
        Profiler::Get().RecordComputeDispatch();
        ID3D11ShaderResourceView* empty[3]{};
        uav = nullptr;
        cb = nullptr;
        ID3D11SamplerState* sampler = nullptr;
        ImmediateContext->CSSetShaderResources(0, 3, empty);
        ImmediateContext->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        ImmediateContext->CSSetConstantBuffers(0, 1, &cb);
        ImmediateContext->CSSetSamplers(0, 1, &sampler);
        ImmediateContext->CSSetShader(nullptr, nullptr, 0);
    }
    return true;
}

bool RendererDx11::SupportsTextureFormat(Surface::Format format) const
{
    if (!D3D11Device || format == Surface::FMT_NULL)
        return false;
    const DXGI_FORMAT dxgiFormat = FormatEngineToD3D(format);
    if (dxgiFormat == DXGI_FORMAT_UNKNOWN)
        return false;
    UINT support = 0;
    if (FAILED(D3D11Device->CheckFormatSupport(dxgiFormat, &support)))
        return false;
    constexpr UINT required = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
    return (support & required) == required;
}

std::unique_ptr<Texture> RendererDx11::CreateTexture2DMips(const Texture::Desc& desc,
    const Texture::InitialData* mips, size_t mipCount, bool generateMips)
{
    if (!D3D11Device || !ImmediateContext || !mips || mipCount == 0 ||
        desc.nWidth == 0 || desc.nHeight == 0 ||
        desc.nWidth > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        desc.nHeight > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        desc.nDepth != 1 || desc.nUsage != Surface::USAGE_DEFAULT ||
        desc.bMultiSample)
        return {};
    if (!SupportsTextureFormat(desc.nFormat))
        return {};

    const bool compressed = Surface::IsCompressed(desc.nFormat);
    if (generateMips && (compressed || desc.bDynamic))
        return {};

    const DXGI_FORMAT dxgiFormat = FormatEngineToD3D(desc.nFormat);
    const uint blockExtent = Surface::GetBlockExtent(desc.nFormat);
    const uint blockBytes = Surface::GetBlockBytes(desc.nFormat);

    if (generateMips)
    {
        const auto& base = mips[0];
        const size_t baseRowBytes = static_cast<size_t>(desc.nWidth) * blockBytes;
        const size_t baseRequired = static_cast<size_t>(desc.nHeight - 1) * base.rowPitch + baseRowBytes;
        if (!base.pixels || base.rowPitch < baseRowBytes || base.size < baseRequired)
            return {};

        UINT support = 0;
        const bool canAutoGen = SUCCEEDED(D3D11Device->CheckFormatSupport(dxgiFormat, &support)) &&
            (support & (D3D11_FORMAT_SUPPORT_MIP_AUTOGEN | D3D11_FORMAT_SUPPORT_RENDER_TARGET)) ==
                (D3D11_FORMAT_SUPPORT_MIP_AUTOGEN | D3D11_FORMAT_SUPPORT_RENDER_TARGET);

        uint finalMips = 1;
        if (canAutoGen)
        {
            uint maxDim = (std::max)(desc.nWidth, desc.nHeight);
            while (maxDim > 1)
            {
                maxDim >>= 1;
                ++finalMips;
            }
            if (desc.nMipLevels > 0 && desc.nMipLevels < finalMips)
                finalMips = desc.nMipLevels;
        }

        if (finalMips == 1)
        {
            Texture::Desc singleDesc = desc;
            singleDesc.nMipLevels = 1;
            return CreateTexture2D(singleDesc, base);
        }

        D3D11_TEXTURE2D_DESC native{};
        native.Width = desc.nWidth;
        native.Height = desc.nHeight;
        native.MipLevels = finalMips;
        native.ArraySize = 1;
        native.Format = dxgiFormat;
        native.SampleDesc.Count = 1;
        native.Usage = D3D11_USAGE_DEFAULT;
        native.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        native.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

        D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
        viewDesc.Format = dxgiFormat;
        viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        viewDesc.Texture2D.MostDetailedMip = 0;
        viewDesc.Texture2D.MipLevels = finalMips;

        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(D3D11Device->CreateTexture2D(&native, nullptr, texture.GetAddressOf())) ||
            FAILED(D3D11Device->CreateShaderResourceView(texture.Get(), &viewDesc, view.GetAddressOf())))
            return {};

        ImmediateContext->UpdateSubresource(texture.Get(), 0, nullptr, base.pixels, base.rowPitch, 0);
        ImmediateContext->GenerateMips(view.Get());

        Texture::Desc outDesc = desc;
        outDesc.nMipLevels = finalMips;
        return std::make_unique<SampledTextureDx11>(outDesc, Texture::TP_2D, std::move(view));
    }

    const uint finalMips = static_cast<uint>(mipCount);
    vector<D3D11_SUBRESOURCE_DATA> subresources(finalMips);
    for (uint mip = 0; mip < finalMips; ++mip)
    {
        const uint mw = (std::max)(1u, desc.nWidth >> mip);
        const uint mh = (std::max)(1u, desc.nHeight >> mip);
        const size_t blocksX = (static_cast<size_t>(mw) + blockExtent - 1) / blockExtent;
        const size_t blocksY = (static_cast<size_t>(mh) + blockExtent - 1) / blockExtent;
        const size_t tightRow = blocksX * blockBytes;
        const size_t mipBytes = tightRow * blocksY;
        const auto& sub = mips[mip];
        if (!sub.pixels)
            return {};
        if (compressed)
        {
            if (sub.size < mipBytes)
                return {};
            subresources[mip].pSysMem = sub.pixels;
            subresources[mip].SysMemPitch = static_cast<UINT>(tightRow);
        }
        else
        {
            const size_t required = static_cast<size_t>(mh - 1) * sub.rowPitch + tightRow;
            if (sub.rowPitch < tightRow || sub.size < required)
                return {};
            subresources[mip].pSysMem = sub.pixels;
            subresources[mip].SysMemPitch = sub.rowPitch;
        }
    }

    D3D11_TEXTURE2D_DESC native{};
    native.Width = desc.nWidth;
    native.Height = desc.nHeight;
    native.MipLevels = finalMips;
    native.ArraySize = 1;
    native.Format = dxgiFormat;
    native.SampleDesc.Count = 1;
    native.Usage = desc.bDynamic ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE;
    native.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
    viewDesc.Format = dxgiFormat;
    viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    viewDesc.Texture2D.MostDetailedMip = 0;
    viewDesc.Texture2D.MipLevels = finalMips;

    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(D3D11Device->CreateTexture2D(&native, subresources.data(), texture.GetAddressOf())) ||
        FAILED(D3D11Device->CreateShaderResourceView(texture.Get(), &viewDesc, view.GetAddressOf())))
        return {};

    Texture::Desc outDesc = desc;
    outDesc.nMipLevels = finalMips;
    return std::make_unique<SampledTextureDx11>(outDesc, Texture::TP_2D, std::move(view));
}

std::unique_ptr<Texture> RendererDx11::CreateTexture2D(const Texture::Desc& desc, const Texture::InitialData& data)
{
    if (!data.pixels || desc.nWidth == 0 || desc.nHeight == 0 ||
        desc.nWidth > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || desc.nHeight > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        desc.nMipLevels != 1 || desc.nDepth != 1 || desc.nUsage != Surface::USAGE_DEFAULT || desc.bMultiSample ||
        (desc.nFormat != Surface::FMT_R8G8B8A8 && desc.nFormat != Surface::FMT_R8G8B8A8_SRGB &&
            desc.nFormat != Surface::FMT_R16F && desc.nFormat != Surface::FMT_R16_UNORM &&
            desc.nFormat != Surface::FMT_R32F && desc.nFormat != Surface::FMT_A16B16G16R16F))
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
    native.Usage = desc.bDynamic ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE;
    native.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA initial{data.pixels, data.rowPitch, 0};

    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(D3D11Device->CreateTexture2D(&native, &initial, texture.GetAddressOf())) ||
        FAILED(D3D11Device->CreateShaderResourceView(texture.Get(), nullptr, view.GetAddressOf())))
        return {};

    return std::make_unique<SampledTextureDx11>(desc, Texture::TP_2D, std::move(view));
}

std::unique_ptr<Texture> RendererDx11::CreateTexture2DArray(const Texture::Desc& desc,
    const Texture::InitialData* subresources, size_t subresourceCount)
{
    if (!D3D11Device || !subresources || desc.nWidth == 0 || desc.nHeight == 0 ||
        desc.nWidth > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        desc.nHeight > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        desc.nDepth == 0 || desc.nDepth > D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION ||
        desc.nMipLevels == 0 || desc.nUsage != Surface::USAGE_DEFAULT ||
        desc.bDynamic || desc.bMultiSample ||
        subresourceCount != static_cast<size_t>(desc.nDepth) * desc.nMipLevels)
        return {};
    if (!SupportsTextureFormat(desc.nFormat))
        return {};

    const DXGI_FORMAT dxgiFormat = FormatEngineToD3D(desc.nFormat);
    const bool compressed = Surface::IsCompressed(desc.nFormat);
    const uint blockExtent = Surface::GetBlockExtent(desc.nFormat);
    const uint blockBytes = Surface::GetBlockBytes(desc.nFormat);

    vector<D3D11_SUBRESOURCE_DATA> initial(subresourceCount);
    for (uint layer = 0; layer < desc.nDepth; ++layer)
    {
        for (uint mip = 0; mip < desc.nMipLevels; ++mip)
        {
            const size_t idx = static_cast<size_t>(layer) * desc.nMipLevels + mip;
            const uint mw = (std::max)(1u, desc.nWidth >> mip);
            const uint mh = (std::max)(1u, desc.nHeight >> mip);
            const size_t blocksX = (static_cast<size_t>(mw) + blockExtent - 1) / blockExtent;
            const size_t blocksY = (static_cast<size_t>(mh) + blockExtent - 1) / blockExtent;
            const size_t tightRow = blocksX * blockBytes;
            const size_t mipBytes = tightRow * blocksY;
            const auto& sub = subresources[idx];
            if (!sub.pixels)
                return {};
            if (compressed)
            {
                if (sub.size < mipBytes)
                    return {};
                initial[idx].pSysMem = sub.pixels;
                initial[idx].SysMemPitch = static_cast<UINT>(tightRow);
            }
            else
            {
                const size_t required = static_cast<size_t>(mh - 1) * sub.rowPitch + tightRow;
                if (sub.rowPitch < tightRow || sub.size < required)
                    return {};
                initial[idx].pSysMem = sub.pixels;
                initial[idx].SysMemPitch = sub.rowPitch;
            }
        }
    }

    D3D11_TEXTURE2D_DESC native{};
    native.Width = desc.nWidth;
    native.Height = desc.nHeight;
    native.MipLevels = desc.nMipLevels;
    native.ArraySize = desc.nDepth;
    native.Format = dxgiFormat;
    native.SampleDesc.Count = 1;
    native.Usage = D3D11_USAGE_IMMUTABLE;
    native.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
    viewDesc.Format = dxgiFormat;
    viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    viewDesc.Texture2DArray.MostDetailedMip = 0;
    viewDesc.Texture2DArray.MipLevels = desc.nMipLevels;
    viewDesc.Texture2DArray.FirstArraySlice = 0;
    viewDesc.Texture2DArray.ArraySize = desc.nDepth;

    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(D3D11Device->CreateTexture2D(&native, initial.data(), texture.GetAddressOf())) ||
        FAILED(D3D11Device->CreateShaderResourceView(texture.Get(), &viewDesc, view.GetAddressOf())))
        return {};

    return std::make_unique<SampledTextureDx11>(desc, Texture::TP_2D_ARRAY, std::move(view));
}

std::unique_ptr<Texture> RendererDx11::CreateUploadTexture(const Texture::Desc& desc)
{
    if (!D3D11Device || !desc.nWidth || !desc.nHeight || !desc.nMipLevels || desc.nDepth!=1 ||
        desc.bMultiSample || !desc.bDynamic || desc.nUsage!=Surface::USAGE_DEFAULT ||
        (desc.nFormat!=Surface::FMT_R8G8B8A8 && desc.nFormat!=Surface::FMT_A16B16G16R16F &&
         desc.nFormat!=Surface::FMT_A32B32G32R32F))
        return {};
    D3D11_TEXTURE2D_DESC native{};
    native.Width=desc.nWidth;
    native.Height=desc.nHeight;
    native.MipLevels=desc.nMipLevels;
    native.ArraySize=1;
    native.Format=FormatEngineToD3D(desc.nFormat);
    native.SampleDesc.Count=1;
    native.Usage=D3D11_USAGE_DEFAULT;
    native.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(D3D11Device->CreateTexture2D(&native,nullptr,texture.GetAddressOf())) ||
        FAILED(D3D11Device->CreateShaderResourceView(texture.Get(),nullptr,view.GetAddressOf())))
        return {};
    return std::make_unique<SampledTextureDx11>(desc,Texture::TP_2D,std::move(view));
}

bool RendererDx11::UploadTextureRows(Texture& texture,uint32 mip,uint32 first,uint32 rows,
                                      const Texture::InitialData& data)
{
    const auto& desc=texture.GetDesc();
    if (!D3D11Device || !ImmediateContext || !texture.HALHandle || !desc.bDynamic ||
        texture.GetType()!=Texture::TP_2D || mip>=desc.nMipLevels || !data.pixels || !rows ||
        Surface::IsCompressed(desc.nFormat)) return false;
    const uint32 w=(std::max)(1u,desc.nWidth>>mip), h=(std::max)(1u,desc.nHeight>>mip);
    if (first>=h || rows>h-first || data.rowPitch!=w*Surface::GetStride(desc.nFormat) ||
        data.size!=size_t(rows)*data.rowPitch) return false;
    auto* srv=static_cast<ID3D11ShaderResourceView*>(texture.HALHandle);
    ComPtr<ID3D11Device> owner;
    srv->GetDevice(owner.GetAddressOf());
    if (owner.Get()!=D3D11Device) return false;
    ComPtr<ID3D11Resource> resource;
    srv->GetResource(resource.GetAddressOf());
    const D3D11_BOX box{0,first,0,w,first+rows,1};
    ImmediateContext->UpdateSubresource(resource.Get(),mip,&box,data.pixels,data.rowPitch,0);
    return true;
}

bool RendererDx11::UpdateTexture2D(Texture& texture, uint mipLevel, const Texture::InitialData& data)
{
    const Texture::Desc& desc = texture.GetDesc();
    if (!D3D11Device || !ImmediateContext || !data.pixels || !texture.HALHandle ||
        texture.GetType() != Texture::TP_2D || !desc.bDynamic || mipLevel >= desc.nMipLevels)
        return false;

    auto* srv = static_cast<ID3D11ShaderResourceView*>(texture.HALHandle);
    ComPtr<ID3D11Device> owner;
    srv->GetDevice(owner.GetAddressOf());
    if (owner.Get() != D3D11Device)
        return false;

    ComPtr<ID3D11Resource> baseResource;
    srv->GetResource(baseResource.GetAddressOf());
    ComPtr<ID3D11Texture2D> nativeTex;
    if (FAILED(baseResource.As(&nativeTex)))
        return false;

    D3D11_TEXTURE2D_DESC nativeDesc{};
    nativeTex->GetDesc(&nativeDesc);
    if (nativeDesc.Usage != D3D11_USAGE_DEFAULT || nativeDesc.ArraySize != 1 || mipLevel >= nativeDesc.MipLevels)
        return false;

    const bool compressed = Surface::IsCompressed(desc.nFormat);
    const uint blockExtent = Surface::GetBlockExtent(desc.nFormat);
    const uint blockBytes = Surface::GetBlockBytes(desc.nFormat);
    const uint mw = (std::max)(1u, desc.nWidth >> mipLevel);
    const uint mh = (std::max)(1u, desc.nHeight >> mipLevel);
    const size_t blocksX = (static_cast<size_t>(mw) + blockExtent - 1) / blockExtent;
    const size_t blocksY = (static_cast<size_t>(mh) + blockExtent - 1) / blockExtent;
    const size_t tightRow = blocksX * blockBytes;
    const size_t mipBytes = tightRow * blocksY;
    UINT srcRowPitch = 0;
    if (compressed)
    {
        if (data.size < mipBytes)
            return false;
        srcRowPitch = static_cast<UINT>(tightRow);
    }
    else
    {
        const size_t required = static_cast<size_t>(mh - 1) * data.rowPitch + tightRow;
        if (data.rowPitch < tightRow || data.size < required)
            return false;
        srcRowPitch = data.rowPitch;
    }

    ImmediateContext->UpdateSubresource(nativeTex.Get(), mipLevel, nullptr, data.pixels, srcRowPitch, 0);
    return true;
}

std::unique_ptr<Texture> RendererDx11::CreateTextureCube(const Texture::Desc& desc,
    const Texture::InitialData* subresources, size_t subresourceCount)
{
    if (!D3D11Device || !subresources || desc.nWidth == 0 || desc.nWidth != desc.nHeight ||
        desc.nWidth > D3D11_REQ_TEXTURECUBE_DIMENSION || desc.nMipLevels == 0 ||
        subresourceCount != static_cast<size_t>(6) * desc.nMipLevels)
        return {};

    const DXGI_FORMAT nativeFormat = FormatEngineToD3D(desc.nFormat);
    if (nativeFormat == DXGI_FORMAT_UNKNOWN)
        return {};

    vector<D3D11_SUBRESOURCE_DATA> initial(subresourceCount);
    for (size_t i = 0; i < subresourceCount; ++i)
    {
        if (!subresources[i].pixels || subresources[i].rowPitch == 0)
            return {};
        initial[i].pSysMem = subresources[i].pixels;
        initial[i].SysMemPitch = subresources[i].rowPitch;
    }

    D3D11_TEXTURE2D_DESC native{};
    native.Width = desc.nWidth;
    native.Height = desc.nHeight;
    native.MipLevels = desc.nMipLevels;
    native.ArraySize = 6;
    native.Format = nativeFormat;
    native.SampleDesc.Count = 1;
    native.Usage = D3D11_USAGE_IMMUTABLE;
    native.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    native.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;

    D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
    viewDesc.Format = nativeFormat;
    viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
    viewDesc.TextureCube.MipLevels = desc.nMipLevels;

    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(D3D11Device->CreateTexture2D(&native, initial.data(), texture.GetAddressOf())) ||
        FAILED(D3D11Device->CreateShaderResourceView(texture.Get(), &viewDesc, view.GetAddressOf())))
        return {};

    return std::make_unique<SampledTextureDx11>(desc, Texture::TP_CUBE, std::move(view));
}

std::unique_ptr<RenderTarget> RendererDx11::CreateColorTarget(uint width, uint height, Surface::Format format)
{
    if (!D3D11Device || width == 0 || height == 0 ||
        width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        return {};

    const DXGI_FORMAT dxgiFormat = FormatEngineToD3D(format);
    if (dxgiFormat == DXGI_FORMAT_UNKNOWN)
        return {};

    Texture::Desc desc{};
    desc.nWidth = width;
    desc.nHeight = height;
    desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = format;
    desc.nUsage = Surface::USAGE_RENDERTARGET;

    D3D11_TEXTURE2D_DESC native{};
    native.Width = width;
    native.Height = height;
    native.ArraySize = native.MipLevels = native.SampleDesc.Count = 1;
    native.Format = dxgiFormat;
    native.Usage = D3D11_USAGE_DEFAULT;
    native.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    ComPtr<ID3D11Texture2D> resource;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(D3D11Device->CreateTexture2D(&native, nullptr, resource.GetAddressOf())) ||
        FAILED(D3D11Device->CreateRenderTargetView(resource.Get(), nullptr, rtv.GetAddressOf())) ||
        FAILED(D3D11Device->CreateShaderResourceView(resource.Get(), nullptr, srv.GetAddressOf())))
        return {};

    return std::make_unique<OwnedRenderTargetDx11>(desc, std::move(resource), std::move(srv), std::move(rtv), nullptr);
}

std::unique_ptr<RenderTarget> RendererDx11::CreateDepthTarget(uint width, uint height, Surface::Format format)
{
    if (!D3D11Device || width == 0 || height == 0 ||
        width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        return {};

    DXGI_FORMAT resourceFormat = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT dsvFormat = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT srvFormat = DXGI_FORMAT_UNKNOWN;
    if (format == Surface::FMT_D32F || format == Surface::FMT_R32_TYPELESS)
    {
        resourceFormat = DXGI_FORMAT_R32_TYPELESS;
        dsvFormat = DXGI_FORMAT_D32_FLOAT;
        srvFormat = DXGI_FORMAT_R32_FLOAT;
    }
    else if (format == Surface::FMT_D16)
    {
        resourceFormat = DXGI_FORMAT_R16_TYPELESS;
        dsvFormat = DXGI_FORMAT_D16_UNORM;
        srvFormat = DXGI_FORMAT_R16_UNORM;
    }
    else
    {
        return {};
    }

    Texture::Desc desc{};
    desc.nWidth = width;
    desc.nHeight = height;
    desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = format;
    desc.nUsage = Surface::USAGE_DEPTHSTENCIL;

    D3D11_TEXTURE2D_DESC native{};
    native.Width = width;
    native.Height = height;
    native.ArraySize = native.MipLevels = native.SampleDesc.Count = 1;
    native.Format = resourceFormat;
    native.Usage = D3D11_USAGE_DEFAULT;
    native.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;

    D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = dsvFormat;
    dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = srvFormat;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;

    ComPtr<ID3D11Texture2D> resource;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(D3D11Device->CreateTexture2D(&native, nullptr, resource.GetAddressOf())) ||
        FAILED(D3D11Device->CreateDepthStencilView(resource.Get(), &dsvDesc, dsv.GetAddressOf())) ||
        FAILED(D3D11Device->CreateShaderResourceView(resource.Get(), &srvDesc, srv.GetAddressOf())))
        return {};

    return std::make_unique<OwnedRenderTargetDx11>(desc, std::move(resource), std::move(srv), nullptr, std::move(dsv));
}

bool RendererDx11::ReadTextureMip(const Texture& texture, uint32 mip, void* destination, size_t byteSize)
{
    if (!D3D11Device || !ImmediateContext || !destination || byteSize == 0 || !texture.HALHandle)
        return false;

    auto* srv = static_cast<ID3D11ShaderResourceView*>(texture.HALHandle);
    ComPtr<ID3D11Resource> baseResource;
    srv->GetResource(baseResource.GetAddressOf());
    ComPtr<ID3D11Texture2D> sourceTexture;
    if (FAILED(baseResource.As(&sourceTexture)))
        return false;

    D3D11_TEXTURE2D_DESC native{};
    sourceTexture->GetDesc(&native);
    if (native.SampleDesc.Count != 1 || mip >= native.MipLevels)
        return false;

    native.Width = (std::max)(1u, native.Width >> mip);
    native.Height = (std::max)(1u, native.Height >> mip);
    const uint pixelBytes = BytesPerPixelDX11(native.Format, texture.GetDesc().nFormat);
    if (pixelBytes == 0)
        return false;

    const size_t rowBytes = static_cast<size_t>(native.Width) * pixelBytes;
    const size_t totalBytes = rowBytes * native.Height;
    if (byteSize < totalBytes)
        return false;

    D3D11_TEXTURE2D_DESC stagingDesc = native;
    stagingDesc.MipLevels = 1;
    stagingDesc.ArraySize = 1;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;

    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(D3D11Device->CreateTexture2D(&stagingDesc, nullptr, staging.GetAddressOf())))
        return false;

    ImmediateContext->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, sourceTexture.Get(), mip, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ImmediateContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return false;

    auto* dst = static_cast<uint8*>(destination);
    const auto* src = static_cast<const uint8*>(mapped.pData);
    for (UINT y = 0; y < native.Height; ++y)
        std::memcpy(dst + size_t(y) * rowBytes, src + size_t(y) * mapped.RowPitch, rowBytes);

    ImmediateContext->Unmap(staging.Get(), 0);
    return true;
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

    Dx11TextureBind* pBind = new Dx11TextureBind{};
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
