#include "DX11/DX11Internal.h"
#include <d3d11_1.h>
#include <d3d11sdklayers.h>
#include <cstring>

#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "DX11/FrameReadbackDX11.h"
#include "PlatformWin.h"
#include "Render/RHI/RhiDebug.h"

#pragma comment (lib, "d3d11.lib")
#pragma comment (lib, "DXGI.lib")
#pragma comment (lib, "d3dcompiler.lib")
#pragma comment (lib, "DXGUID.lib")

namespace Aurora
{
using Microsoft::WRL::ComPtr;

static RendererDx11 GRendererDx11;

ID3D11Device* D3D11Device = nullptr;
ID3D11DeviceContext* ImmediateContext = nullptr;
DeviceState11 GDeviceState{};
uint64 DeviceGenerationDX11 = 0;

static IDXGISwapChain* SwapChain = nullptr;
static UINT PresentInterval = 1;
static ComPtr<ID3D11RenderTargetView> RenderTargetView;
static ComPtr<ID3D11DepthStencilView> DepthStencilView;
static ComPtr<ID3DUserDefinedAnnotation> Annotation;
static uint FrameBufferWidth = 0;
static uint FrameBufferHeight = 0;

std::uint64_t GetDeviceGenerationDX11()
{
    return DeviceGenerationDX11;
}

static void ReleaseFrameBuffer()
{
    ImmediateContext->OMSetRenderTargets(0, nullptr, nullptr);
    GDeviceState = {};
    DepthStencilView.Reset();
    RenderTargetView.Reset();
    FrameBufferWidth = 0;
    FrameBufferHeight = 0;
}

static bool CreateFrameBuffer(uint width, uint height)
{
    ComPtr<ID3D11Texture2D> backBuffer;
    HRESULT hr = SwapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf()));
    if (FAILED(hr))
    {
        GLog->Error("DX11 GetBuffer failed: 0x%08lX", hr);
        return false;
    }

    ComPtr<ID3D11RenderTargetView> target;
    hr = D3D11Device->CreateRenderTargetView(backBuffer.Get(), nullptr, target.GetAddressOf());
    if (FAILED(hr))
    {
        GLog->Error("DX11 CreateRenderTargetView failed: 0x%08lX", hr);
        return false;
    }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;

    ComPtr<ID3D11Texture2D> depth;
    hr = D3D11Device->CreateTexture2D(&desc, nullptr, depth.GetAddressOf());
    if (FAILED(hr))
    {
        GLog->Error("DX11 depth texture creation failed for %ux%u: 0x%08lX", width, height, hr);
        return false;
    }

    ComPtr<ID3D11DepthStencilView> depthView;
    hr = D3D11Device->CreateDepthStencilView(depth.Get(), nullptr, depthView.GetAddressOf());
    if (FAILED(hr))
    {
        GLog->Error("DX11 CreateDepthStencilView failed: 0x%08lX", hr);
        return false;
    }

    RenderTargetView = std::move(target);
    DepthStencilView = std::move(depthView);
    GDeviceState.rts[0] = RenderTargetView.Get();
    GDeviceState.ds = DepthStencilView.Get();
    ImmediateContext->OMSetRenderTargets(1, GDeviceState.rts, GDeviceState.ds);
    GRendererDx11.SetViewport(0, 0, width, height);
    FrameBufferWidth = width;
    FrameBufferHeight = height;
    return true;
}

bool CreateDX11Device(CScreen* InScreen)
{
    const RectSize size = InScreen->GetSize();
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = 1;
    desc.BufferDesc.Width = size.Width;
    desc.BufferDesc.Height = size.Height;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = GetHWNDFromScreen(InScreen);
    desc.SampleDesc.Count = 1;
    desc.Windowed = TRUE;

    const D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
    };
    const D3D_DRIVER_TYPE drivers[] = {
        D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP, D3D_DRIVER_TYPE_REFERENCE,
    };
    UINT flags = DX11DebugLayerEnabled() ? D3D11_CREATE_DEVICE_DEBUG : 0;

    D3D_FEATURE_LEVEL featureLevel{};
    HRESULT hr = E_FAIL;
    for (const auto driver : drivers)
    {
        ComPtr<IDXGISwapChain> swapChain;
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        auto create = [&](UINT firstFeatureLevel)
        {
            return D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr, flags,
                featureLevels + firstFeatureLevel, ARRAYSIZE(featureLevels) - firstFeatureLevel,
                D3D11_SDK_VERSION, &desc, swapChain.ReleaseAndGetAddressOf(),
                device.ReleaseAndGetAddressOf(), &featureLevel, context.ReleaseAndGetAddressOf());
        };

        const auto createWithSupportedLevels = [&]()
        {
            const auto result = create(0);
            // Older D3D11 runtimes do not accept feature level 11.1.
            return result == E_INVALIDARG ? create(1) : result;
        };
        hr = createWithSupportedLevels();
        if (hr == DXGI_ERROR_SDK_COMPONENT_MISSING && flags != 0)
        {
            GLog->Warning("DX11 debug layer is unavailable. Retrying without it.");
            flags = 0;
            hr = createWithSupportedLevels();
        }

        if (SUCCEEDED(hr))
        {
            SwapChain = swapChain.Detach();
            PresentInterval = PresentVSyncEnabled() ? 1u : 0u;
            if (!PresentInterval && GLog) GLog->Info("Presentation mode: DX11 interval 0");
            D3D11Device = device.Detach();
            ImmediateContext = context.Detach();
            ImmediateContext->QueryInterface(IID_PPV_ARGS(Annotation.ReleaseAndGetAddressOf()));
            if (Annotation && !Annotation->GetStatus() && !GetModuleHandleW(L"renderdoc.dll"))
                Annotation.Reset();
            break;
        }
        GLog->Warning("DX11 device creation failed for driver %d: 0x%08lX", driver, hr);
    }

    if (FAILED(hr))
    {
        GLog->Error("DX11 device and swap chain creation failed: 0x%08lX", hr);
        return false;
    }

    if (!CreateFrameBuffer(size.Width, size.Height))
    {
        GRendererDx11.Shutdown();
        return false;
    }

    GLog->Info("D3D11 device created with feature level %u.%u",
        static_cast<unsigned>(featureLevel) >> 12, (static_cast<unsigned>(featureLevel) >> 8) & 0xf);
    ++DeviceGenerationDX11;
    GRenderDevice = &GRendererDx11;
    GActiveRendererType = RendererType::DirectX11;
    return true;
}

uint64 RendererDx11::GetDeviceGeneration() const
{
    return D3D11Device ? DeviceGenerationDX11 : 0;
}

RenderDeviceCaps RendererDx11::GetCapabilities() const
{
    RenderDeviceCaps caps{};
    if (!D3D11Device)
        return caps;
    const bool fl11 = D3D11Device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0;
    caps.compute = fl11;
    caps.rayTracing = false;
    caps.drawIndirect = fl11;
    caps.drawIndirectFirstInstance = fl11;
    caps.multiDrawIndirect = false;
    caps.textureCompressionBC = true;
    caps.textureCompressionASTC = false;
    caps.fillModeNonSolid = true;
    caps.samplerAnisotropy = true;
    caps.maxSamplerAnisotropy = 16.0f;
    caps.maxTexture2DSize = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (fl11)
    {
        caps.maxComputeWorkGroupCount[0] = D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
        caps.maxComputeWorkGroupCount[1] = D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
        caps.maxComputeWorkGroupCount[2] = D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    }
    return caps;
}

bool RendererDx11::SupportsCompute() const
{
    return D3D11Device && D3D11Device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0;
}

RendererDx11::RendererDx11() = default;
RendererDx11::~RendererDx11(void) = default;

void RendererDx11::SetViewport(int x, int y, uint width, uint height)
{
    D3D11_VIEWPORT vp = {};
    vp.TopLeftX = static_cast<float>(x);
    vp.TopLeftY = static_cast<float>(y);
    vp.Width = static_cast<float>(width);
    vp.Height = static_cast<float>(height);
    vp.MinDepth = 0.f;
    vp.MaxDepth = 1.f;
    ImmediateContext->RSSetViewports(1, &vp);
}

void RendererDx11::Clear(int clearMask, const Color& clearColor, float fDepth, uint8 nStencil)
{
    if (clearMask & IRenderDevice::CLEAR_FRAME_BUFFER)
    {
        for (int i = 0; i < 4; i++)
        {
            if (GDeviceState.rts[i])
                ImmediateContext->ClearRenderTargetView(GDeviceState.rts[i], clearColor.Ptr());
        }
    }

    UINT nFlag = 0;
    if (clearMask & IRenderDevice::CLEAR_DEPTH_BUFFER)
    {
        nFlag |= D3D11_CLEAR_DEPTH;
    }

    if (clearMask & IRenderDevice::CLEAR_STENCIL_BUFFER)
    {
        nFlag |= D3D11_CLEAR_STENCIL;
    }

    if (nFlag != 0)
    {
        if (GDeviceState.ds)
            ImmediateContext->ClearDepthStencilView(GDeviceState.ds, nFlag, fDepth, nStencil);
    }
}

bool RendererDx11::Present()
{
    const HRESULT hr = SwapChain->Present(PresentInterval, 0);
    if (FAILED(hr))
    {
        ++presentation_.skipped;
        GLog->Error("DX11 Present failed: 0x%08lX (device status 0x%08lX)", hr, D3D11Device->GetDeviceRemovedReason());
        return false;
    }
    if (hr == S_OK)
        ++presentation_.queued;
    else
        ++presentation_.skipped;
    return true;
}

bool RendererDx11::ResizeFrameBuffer(uint width, uint height)
{
    if (width == 0 || height == 0 || (width == FrameBufferWidth && height == FrameBufferHeight))
        return true;

    ReleaseFrameBuffer();
    const HRESULT hr = SwapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr))
    {
        GLog->Error("DX11 ResizeBuffers failed for %ux%u: 0x%08lX", width, height, hr);
        return false;
    }
    return CreateFrameBuffer(width, height);
}

bool ReadDx11Frame(Dx11Frame& frame)
{
    if (!SwapChain)
        return false;

    ComPtr<ID3D11Texture2D> backBuffer;
    HRESULT hr = SwapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf()));
    if (FAILED(hr))
    {
        GLog->Error("DX11 capture GetBuffer failed: 0x%08lX", hr);
        return false;
    }

    D3D11_TEXTURE2D_DESC desc{};
    backBuffer->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || desc.SampleDesc.Count != 1)
    {
        GLog->Error("DX11 capture requires a single-sample RGBA8 back buffer.");
        return false;
    }

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    hr = D3D11Device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf());
    if (FAILED(hr))
    {
        GLog->Error("DX11 capture staging texture failed: 0x%08lX", hr);
        return false;
    }

    Dx11Frame captured;
    captured.width = desc.Width;
    captured.height = desc.Height;
    const size_t rowBytes = static_cast<size_t>(desc.Width) * 4;
    captured.rgba.resize(rowBytes * desc.Height);
    ImmediateContext->CopyResource(staging.Get(), backBuffer.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = ImmediateContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr))
    {
        GLog->Error("DX11 capture Map failed: 0x%08lX", hr);
        return false;
    }
    const auto* source = static_cast<const uint8*>(mapped.pData);
    for (uint y = 0; y < desc.Height; ++y)
        std::memcpy(captured.rgba.data() + y * rowBytes, source + y * mapped.RowPitch, rowBytes);
    ImmediateContext->Unmap(staging.Get(), 0);

    frame = std::move(captured);
    return true;
}

RenderTarget* RendererDx11::GetFrameBuffer()
{
    return nullptr;
}

RenderTarget* RendererDx11::GetDepthStencil()
{
    return nullptr;
}

void RendererDx11::SetRenderTarget(uint, RenderTarget*)
{
}

void RendererDx11::SetDepthStencil(RenderTarget*)
{
}

void RendererDx11::SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil)
{
    ID3D11RenderTargetView* pRTs[] = {nullptr, nullptr, nullptr, nullptr};

    for (uint i = 0; i < nRTs; i++)
    {
        if (pRenderTargets[i])
        {
            auto* pBind = static_cast<Dx11TextureBind*>(pRenderTargets[i]->HALHandleRT);
            pRTs[i] = pBind->pRTView;
        }
    }

    ID3D11DepthStencilView* pDSView = nullptr;
    if (pDepthStencil)
    {
        auto* pDSBind = static_cast<Dx11TextureBind*>(pDepthStencil->HALHandleRT);
        pDSView = pDSBind->pDSView;
    }

    ImmediateContext->OMSetRenderTargets(nRTs, pRTs, pDSView);
    GDeviceState.rts[0] = pRTs[0];
    GDeviceState.rts[1] = pRTs[1];
    GDeviceState.rts[2] = pRTs[2];
    GDeviceState.rts[3] = pRTs[3];
    GDeviceState.ds = pDSView;
}

void RendererDx11::GetFrameBufferSize(uint& nWidth, uint& nHeight)
{
    nWidth = FrameBufferWidth;
    nHeight = FrameBufferHeight;
}

void RendererDx11::ExecuteOperator(const RenderOperator& op)
{
    ExecuteOperator(op, AsDX11Type(op.GeometryBuffer)->mLayout.Get());
}

bool RendererDx11::PrepareShaderLayout(const CVertexFactory& factory, const GPUShaderObject& vertexShader)
{
    const auto& dxShader = static_cast<const GPUShaderObjectDX11&>(vertexShader);
    if (dxShader.Bytecode.empty())
        return false;
    return GetOrCreateVertexLayout(factory.mVertexLayouts, &dxShader.Bytecode) != nullptr;
}

bool RendererDx11::ExecuteShaderDraw(const RenderOperator& op, const GPUShaderObject& vertexShader)
{
    if (!op.mVertexFactory)
        return false;
    const auto& dxShader = static_cast<const GPUShaderObjectDX11&>(vertexShader);
    if (dxShader.Bytecode.empty())
        return false;
    if (op.InstanceBuffer && op.GeometryBuffer)
    {
        const auto* geometry = AsDX11Type(op.GeometryBuffer);
        const auto* instances = AsGPUBufferDX11(op.InstanceBuffer);
        const UINT vertexStride = op.mVertexFactory->GetStride();
        const UINT instanceStride = op.mVertexFactory->GetInstanceStride();
        if (!geometry || !geometry->mVertexBuffer || !geometry->mVertexBuffer->IsCurrentDevice() ||
            !instances || !instances->IsCurrentDevice() || !vertexStride || !instanceStride ||
            !(instances->GetDesc().bindFlags & GPU_BUFFER_BIND_VERTEX) ||
            uint64(op.FirstInstance) + op.InstanceCount > instances->GetDesc().byteSize / instanceStride ||
            op.IndexCount <= 0 || op.BaseVertexIndex < 0)
            return false;
        if (!op.InstanceCount)
            return true;
        auto* layout = GetOrCreateVertexLayout(op.mVertexFactory->mVertexLayouts, &dxShader.Bytecode, false);
        if (!layout)
            return false;
        ID3D11Buffer* buffers[2] = {geometry->mVertexBuffer->Buffer(), instances->Buffer()};
        const UINT strides[2] = {vertexStride, instanceStride};
        const UINT offsets[2] = {0, 0};
        ImmediateContext->IASetPrimitiveTopology(D3D11Mapping::PrimitiveTopology(op.PrimType));
        ImmediateContext->IASetVertexBuffers(0, 2, buffers, strides, offsets);
        ImmediateContext->IASetInputLayout(layout);
        if (geometry->mIndexBuffer)
        {
            if (!geometry->mIndexBuffer->IsCurrentDevice())
                return false;
            ImmediateContext->IASetIndexBuffer(geometry->mIndexBuffer->Buffer(), DXGI_FORMAT_R32_UINT, 0);
            ImmediateContext->DrawIndexedInstanced(static_cast<UINT>(op.IndexCount), op.InstanceCount,
                op.StartIndex, op.BaseVertexIndex, op.FirstInstance);
            Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
                static_cast<std::uint32_t>(op.IndexCount), op.InstanceCount, true, true);
        }
        else
        {
            ImmediateContext->DrawInstanced(static_cast<UINT>(op.IndexCount), op.InstanceCount,
                static_cast<UINT>(op.BaseVertexIndex), op.FirstInstance);
            Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
                static_cast<std::uint32_t>(op.IndexCount), op.InstanceCount, false, true);
        }
        RhiDebugTracker::Get().OnDraw(op);
        return true;
    }
    if (op.InstanceBuffer)
    {
        const auto* instances = AsGPUBufferDX11(op.InstanceBuffer);
        const UINT stride = op.mVertexFactory->GetStride();
        if (!instances || !instances->IsCurrentDevice() || !stride ||
            !(instances->GetDesc().bindFlags & GPU_BUFFER_BIND_VERTEX) ||
            uint64(op.FirstInstance) + op.InstanceCount > instances->GetDesc().byteSize / stride ||
            op.IndexCount <= 0 || op.BaseVertexIndex < 0 || op.PrimType != RenderOperator::PT_TRIANGLESTRIP)
            return false;
        if (!op.InstanceCount)
            return true;
        auto* layout = GetOrCreateVertexLayout(op.mVertexFactory->mVertexLayouts, &dxShader.Bytecode, true);
        if (!layout)
            return false;
        ID3D11Buffer* buffer = instances->Buffer();
        constexpr UINT offset = 0;
        ImmediateContext->IASetInputLayout(layout);
        ImmediateContext->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
        ImmediateContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ImmediateContext->DrawInstanced(op.IndexCount, op.InstanceCount, op.BaseVertexIndex, op.FirstInstance);
        Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
            static_cast<std::uint32_t>(op.IndexCount), op.InstanceCount, false, true);
        RhiDebugTracker::Get().OnDraw(op);
        return true;
    }
    auto* layout = GetOrCreateVertexLayout(op.mVertexFactory->mVertexLayouts, &dxShader.Bytecode);
    if (!layout)
        return false;
    ExecuteOperator(op, layout);
    return true;
}

bool RendererDx11::ExecuteShaderDrawIndirect(const IndirectDrawDesc& desc, const GPUShaderObject& vertexShader)
{
    if (!D3D11Device || !ImmediateContext || !GetCapabilities().drawIndirect ||
        !desc.geometryBuffer || !desc.indirectArgsBuffer || !desc.vertexFactory)
        return false;
    const auto& dxShader = static_cast<const GPUShaderObjectDX11&>(vertexShader);
    if (dxShader.Bytecode.empty() ||
        (dxShader.DeviceGeneration != 0 && dxShader.DeviceGeneration != DeviceGenerationDX11))
        return false;

    const auto* geometry = AsDX11Type(desc.geometryBuffer);
    const auto* indirect = AsGPUBufferDX11(desc.indirectArgsBuffer);
    const UINT vertexStride = desc.vertexFactory->GetStride();
    if (!geometry || !geometry->mVertexBuffer || !geometry->mVertexBuffer->IsCurrentDevice() ||
        !geometry->mIndexBuffer || !geometry->mIndexBuffer->IsCurrentDevice() ||
        !indirect || !indirect->IsCurrentDevice() || !indirect->Buffer() ||
        !(indirect->GetDesc().bindFlags & GPU_BUFFER_BIND_INDIRECT_ARGS) ||
        (desc.indirectArgsOffset % 4u) != 0u ||
        uint64(desc.indirectArgsOffset) + sizeof(DrawIndexedIndirectArgs) > indirect->GetDesc().byteSize ||
        !vertexStride)
        return false;

    bool factoryHasInstanceStream = false;
    for (const auto& item : desc.vertexFactory->mVertexLayouts)
    {
        if (item.inputSlot == 1 || item.instanceStepRate > 0)
        {
            factoryHasInstanceStream = true;
            break;
        }
    }
    if (factoryHasInstanceStream && !desc.instanceBuffer)
        return false;

    auto* layout = GetOrCreateVertexLayout(desc.vertexFactory->mVertexLayouts, &dxShader.Bytecode, false);
    if (!layout)
        return false;

    if (desc.instanceBuffer)
    {
        const auto* instances = AsGPUBufferDX11(desc.instanceBuffer);
        const UINT instanceStride = desc.vertexFactory->GetInstanceStride();
        if (!instances || !instances->IsCurrentDevice() || !instances->Buffer() ||
            !(instances->GetDesc().bindFlags & GPU_BUFFER_BIND_VERTEX) ||
            !instanceStride || (desc.instanceBufferByteOffset % 4u) != 0u ||
            uint64(desc.instanceBufferByteOffset) + instanceStride > instances->GetDesc().byteSize)
            return false;
        ID3D11Buffer* buffers[2] = {geometry->mVertexBuffer->Buffer(), instances->Buffer()};
        const UINT strides[2] = {vertexStride, instanceStride};
        const UINT offsets[2] = {0u, desc.instanceBufferByteOffset};
        ImmediateContext->IASetVertexBuffers(0, 2, buffers, strides, offsets);
    }
    else
    {
        ID3D11Buffer* buffers[2] = {geometry->mVertexBuffer->Buffer(), nullptr};
        const UINT strides[2] = {vertexStride, 0u};
        const UINT offsets[2] = {0u, 0u};
        ImmediateContext->IASetVertexBuffers(0, 2, buffers, strides, offsets);
    }

    const DXGI_FORMAT indexFormat = geometry->mIndexBuffer->GetDesc().elementStride == 2
        ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
    ImmediateContext->IASetPrimitiveTopology(D3D11Mapping::PrimitiveTopology(desc.primType));
    ImmediateContext->IASetInputLayout(layout);
    ImmediateContext->IASetIndexBuffer(geometry->mIndexBuffer->Buffer(), indexFormat, 0);
    ImmediateContext->DrawIndexedInstancedIndirect(indirect->Buffer(), desc.indirectArgsOffset);
    Profiler::Get().RecordIndirectDrawCall();
    RhiDebugTracker::Get().OnDrawIndirect(desc);
    return true;
}

void RendererDx11::MarkFrameStage(uint32 stage)
{
    if (!ImmediateContext || stage > 3)
        return;
    auto& sample = frameQueries_[frameQuery_];
    if (!stage)
    {
        if (timingStage_)
        {
            if (sample.disjoint)
                ImmediateContext->End(sample.disjoint.Get());
            timingStage_ = 0;
        }
        if (sample.pending)
            return;
        if (!sample.disjoint)
        {
            FrameQueries queries;
            D3D11_QUERY_DESC query{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            if (FAILED(D3D11Device->CreateQuery(&query, queries.disjoint.GetAddressOf())))
                return;
            query.Query = D3D11_QUERY_TIMESTAMP;
            for (auto& stamp : queries.stamps)
                if (FAILED(D3D11Device->CreateQuery(&query, stamp.GetAddressOf())))
                    return;
            sample = std::move(queries);
        }
        ImmediateContext->Begin(sample.disjoint.Get());
        ImmediateContext->End(sample.stamps[0].Get());
        timingStage_ = 1;
        return;
    }
    if (stage != timingStage_)
    {
        if (timingStage_)
        {
            if (sample.disjoint)
                ImmediateContext->End(sample.disjoint.Get());
            timingStage_ = 0;
        }
        return;
    }
    ImmediateContext->End(sample.stamps[stage].Get());
    if (stage == 3)
    {
        ImmediateContext->End(sample.disjoint.Get());
        sample.pending = true;
        timingStage_ = 0;
        frameQuery_ = (frameQuery_ + 1) % frameQueries_.size();
    }
    else
        timingStage_ = stage + 1;
}

bool RendererDx11::GetFrameStageTimes(std::array<double, 3>& times)
{
    if (!ImmediateContext)
        return false;
    bool valid = false;
    for (size_t i = 0; i < frameQueries_.size(); ++i)
    {
        auto& sample = frameQueries_[(frameQuery_ + i) % frameQueries_.size()];
        if (!sample.pending)
            continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT frequency{};
        if (ImmediateContext->GetData(sample.disjoint.Get(), &frequency, sizeof(frequency),
            D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;
        std::array<UINT64, 4> ticks{};
        bool ready = true;
        for (size_t s = 0; s < ticks.size(); ++s)
            ready &= ImmediateContext->GetData(sample.stamps[s].Get(), &ticks[s], sizeof(ticks[s]),
                D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        if (!ready)
            continue;
        sample.pending = false;
        if (!frequency.Disjoint && frequency.Frequency)
        {
            valid = true;
            for (size_t s = 0; s < times.size(); ++s)
                times[s] = ticks[s + 1] >= ticks[s] ?
                    (ticks[s + 1] - ticks[s]) * 1000.0 / frequency.Frequency : 0.0;
        }
    }
    return valid;
}

uint64 RendererDx11::BeginGpuInterval()
{
    if (!ImmediateContext || !D3D11Device || timingStage_) return 0;
    auto& query=intervals_[(intervalSerial_+1)%intervals_.size()];
    if (!query.frequency)
    {
        Interval init;
        D3D11_QUERY_DESC desc{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
        if (FAILED(D3D11Device->CreateQuery(&desc,init.frequency.GetAddressOf()))) return 0;
        desc.Query=D3D11_QUERY_TIMESTAMP;
        if (FAILED(D3D11Device->CreateQuery(&desc,init.begin.GetAddressOf())) ||
            FAILED(D3D11Device->CreateQuery(&desc,init.end.GetAddressOf()))) return 0;
        query=std::move(init);
    }
    ImmediateContext->Begin(query.frequency.Get());
    ImmediateContext->End(query.begin.Get());
    return ++intervalSerial_;
}

void RendererDx11::EndGpuInterval(uint64 id)
{
    if (!id || id!=intervalSerial_ || !ImmediateContext) return;
    auto& query=intervals_[id%intervals_.size()];
    ImmediateContext->End(query.end.Get());
    ImmediateContext->End(query.frequency.Get());
}

bool RendererDx11::TryGpuInterval(uint64 id,double& ms)
{
    ms=-1;
    if (!ImmediateContext || !id || intervalSerial_-id>=intervals_.size()) return true;
    auto& query=intervals_[id%intervals_.size()];
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT frequency{};
    UINT64 begin=0,end=0;
    auto read=[&](ID3D11Query* q,auto& value) {
        return ImmediateContext->GetData(q,&value,sizeof(value),D3D11_ASYNC_GETDATA_DONOTFLUSH);
    };
    auto a=read(query.frequency.Get(),frequency),b=read(query.begin.Get(),begin),c=read(query.end.Get(),end);
    if (a==S_FALSE || b==S_FALSE || c==S_FALSE) return false;
    if (a==S_OK && b==S_OK && c==S_OK && !frequency.Disjoint && frequency.Frequency && end>=begin)
        ms=double(end-begin)*1000./frequency.Frequency;
    return true;
}

bool RendererDx11::FinishFrame()
{
    if (!ImmediateContext || !D3D11Device)
        return false;
    if (!frameEventQuery_)
    {
        D3D11_QUERY_DESC desc{D3D11_QUERY_EVENT, 0};
        if (FAILED(D3D11Device->CreateQuery(&desc, frameEventQuery_.GetAddressOf())))
            return false;
    }
    ImmediateContext->End(frameEventQuery_.Get());
    HRESULT status;
    while ((status = ImmediateContext->GetData(frameEventQuery_.Get(), nullptr, 0, 0)) == S_FALSE)
        SwitchToThread();
    return status == S_OK;
}

bool RendererDx11::BeginRenderPass(const RenderPassDesc& desc)
{
    if (!D3D11Device || !ImmediateContext)
        return false;

    SavedRenderPassState saved{};
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rawTargets{};
    ImmediateContext->OMGetRenderTargets(static_cast<UINT>(rawTargets.size()),
        rawTargets.data(), saved.depth.GetAddressOf());
    for (size_t i = 0; i < rawTargets.size(); ++i)
        saved.targets[i].Attach(rawTargets[i]);
    ImmediateContext->OMGetDepthStencilState(saved.depthStencil.GetAddressOf(), &saved.stencilRef);
    ImmediateContext->OMGetBlendState(saved.blend.GetAddressOf(), saved.blendFactor, &saved.sampleMask);
    ImmediateContext->RSGetState(saved.rasterizer.GetAddressOf());
    saved.viewportCount = static_cast<UINT>(saved.viewports.size());
    ImmediateContext->RSGetViewports(&saved.viewportCount, saved.viewports.data());
    saved.activeColorTarget = activeColorTarget_;
    saved.activeDepthTarget = activeDepthTarget_;

    auto queryViewTextureSize = [](ID3D11View* view, UINT& outW, UINT& outH) -> bool {
        if (!view)
            return false;
        ComPtr<ID3D11Device> owner;
        view->GetDevice(owner.GetAddressOf());
        if (owner.Get() != D3D11Device)
            return false;
        ComPtr<ID3D11Resource> res;
        view->GetResource(res.GetAddressOf());
        ComPtr<ID3D11Texture2D> tex2d;
        if (FAILED(res.As(&tex2d)) || !tex2d)
            return false;
        D3D11_TEXTURE2D_DESC td{};
        tex2d->GetDesc(&td);
        outW = td.Width;
        outH = td.Height;
        return true;
    };

    ID3D11RenderTargetView* targetRtv = nullptr;
    RenderTarget* resolvedColorTarget = nullptr;
    if (desc.colorTarget)
    {
        if (desc.colorTarget->GetDesc().nUsage != Surface::USAGE_RENDERTARGET)
            return false;
        auto* bind = static_cast<Dx11TextureBind*>(desc.colorTarget->HALHandleRT);
        targetRtv = bind ? bind->pRTView : nullptr;
        if (!targetRtv)
            return false;
        resolvedColorTarget = desc.colorTarget;
    }
    else if (desc.useActiveColor)
    {
        targetRtv = saved.targets[0].Get();
        if (!targetRtv)
            return false;
        resolvedColorTarget = activeColorTarget_;
    }

    ID3D11DepthStencilView* targetDsv = nullptr;
    RenderTarget* resolvedDepthTarget = nullptr;
    if (desc.depthTarget)
    {
        if (desc.depthTarget->GetDesc().nUsage != Surface::USAGE_DEPTHSTENCIL)
            return false;
        auto* bind = static_cast<Dx11TextureBind*>(desc.depthTarget->HALHandleRT);
        targetDsv = bind ? bind->pDSView : nullptr;
        if (!targetDsv)
            return false;
        resolvedDepthTarget = desc.depthTarget;
    }
    else if (desc.useActiveDepth)
    {
        targetDsv = saved.depth.Get();
        resolvedDepthTarget = activeDepthTarget_;
    }

    if (!targetRtv && !targetDsv)
        return false;

    UINT colorW = 0, colorH = 0, depthW = 0, depthH = 0;
    if (targetRtv && !queryViewTextureSize(targetRtv, colorW, colorH))
        return false;
    if (targetDsv && !queryViewTextureSize(targetDsv, depthW, depthH))
        return false;
    if (targetRtv && targetDsv && (colorW != depthW || colorH != depthH))
        return false;

    renderPassStack_.push_back(std::move(saved));
    activeColorTarget_ = resolvedColorTarget;
    activeDepthTarget_ = resolvedDepthTarget;

    const auto* label = desc.debugName && *desc.debugName ? desc.debugName : "Graphics";
    BeginLabel(label);
    NameOutput(targetRtv, targetRtv == RenderTargetView.Get() ? "MainOutput" : label, "Color");
    NameOutput(targetDsv, targetDsv == DepthStencilView.Get() ? "MainOutput" : label, "Depth");
    ImmediateContext->OMSetRenderTargets(targetRtv ? 1u : 0u, targetRtv ? &targetRtv : nullptr, targetDsv);
    GDeviceState = {};
    GDeviceState.rts[0] = targetRtv;
    GDeviceState.ds = targetDsv;

    if (desc.resetBlendState)
        ImmediateContext->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    if (desc.overrideDepthStencil)
        SetDepthStencilState(desc.depthStencilDesc, desc.stencilRef);
    if (desc.viewportWidth > 0 && desc.viewportHeight > 0)
        SetViewport(0, 0, desc.viewportWidth, desc.viewportHeight);
    if (desc.clearColor && targetRtv)
        ImmediateContext->ClearRenderTargetView(targetRtv, desc.clearColorValue.Ptr());
    if (desc.clearDepth && targetDsv)
        ImmediateContext->ClearDepthStencilView(targetDsv, D3D11_CLEAR_DEPTH, desc.clearDepthValue, desc.clearStencilValue);

    Profiler::Get().RecordRenderPass();
    uint activeW = desc.viewportWidth;
    uint activeH = desc.viewportHeight;
    if (activeW == 0 || activeH == 0)
    {
        if (targetRtv)
        {
            activeW = colorW;
            activeH = colorH;
        }
        else if (targetDsv)
        {
            activeW = depthW;
            activeH = depthH;
        }
        else if (GRenderDevice)
        {
            GetFrameBufferSize(activeW, activeH);
        }
    }
    RhiDebugTracker::Get().OnBeginRenderPass(desc, resolvedColorTarget, resolvedDepthTarget, activeW, activeH);
    return true;
}

void RendererDx11::EndRenderPass()
{
    if (renderPassStack_.empty() || !ImmediateContext)
        return;

    SavedRenderPassState saved = std::move(renderPassStack_.back());
    renderPassStack_.pop_back();
    activeColorTarget_ = saved.activeColorTarget;
    activeDepthTarget_ = saved.activeDepthTarget;

    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets{};
    UINT count = 0;
    GDeviceState = {};
    for (UINT i = 0; i < targets.size(); ++i)
    {
        targets[i] = saved.targets[i].Get();
        if (i < ARRAYSIZE(GDeviceState.rts))
            GDeviceState.rts[i] = targets[i];
        if (targets[i])
            count = i + 1;
    }
    GDeviceState.ds = saved.depth.Get();

    ImmediateContext->OMSetRenderTargets(count, count ? targets.data() : nullptr, saved.depth.Get());
    ImmediateContext->OMSetDepthStencilState(saved.depthStencil.Get(), saved.stencilRef);
    ImmediateContext->OMSetBlendState(saved.blend.Get(), saved.blendFactor, saved.sampleMask);
    ImmediateContext->RSSetState(saved.rasterizer.Get());
    ImmediateContext->RSSetViewports(saved.viewportCount, saved.viewports.data());
    EndLabel();
    RhiDebugTracker::Get().OnEndRenderPass(*this);
}

void RendererDx11::BeginLabel(const char* name)
{
    if (!Annotation) return;
    wchar_t wide[256];
    const bool valid = name && *name && MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, ARRAYSIZE(wide));
    Annotation->BeginEvent(valid ? wide : L"Aurora");
}

void RendererDx11::EndLabel()
{
    if (Annotation) Annotation->EndEvent();
}

void RendererDx11::NameOutput(ID3D11View* view, const char* pass, const char* role, uint32 slot)
{
    if (!Annotation || !view) return;
    ComPtr<ID3D11Resource> resource;
    view->GetResource(resource.GetAddressOf());
    UINT length = 0;
    if (!resource || SUCCEEDED(resource->GetPrivateData(WKPDID_D3DDebugObjectName, &length, nullptr)))
        return;
    std::string name = std::string(pass) + "." + role;
    if (slot) name += std::to_string(slot);
    resource->SetPrivateData(WKPDID_D3DDebugObjectName, static_cast<UINT>(name.size()), name.data());
}

void RendererDx11::PushDebugGroup(const char* name)
{
    RhiDebugTracker::Get().OnPushDebugGroup(name);
    BeginLabel(name);
}

void RendererDx11::PopDebugGroup()
{
    EndLabel();
    RhiDebugTracker::Get().OnPopDebugGroup();
}

RenderOutputStateSnapshot RendererDx11::CaptureOutputState() const
{
    RenderOutputStateSnapshot snapshot{};
    if (!ImmediateContext)
        return snapshot;

    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11DepthStencilState> dss;
    ComPtr<ID3D11RasterizerState> rs;
    ComPtr<ID3D11BlendState> blend;
    UINT stencil = 0;
    float factor[4]{};
    UINT mask = 0;
    D3D11_VIEWPORT vp{};
    UINT count = 1;

    ImmediateContext->OMGetRenderTargets(1, rtv.GetAddressOf(), dsv.GetAddressOf());
    ImmediateContext->OMGetDepthStencilState(dss.GetAddressOf(), &stencil);
    ImmediateContext->RSGetState(rs.GetAddressOf());
    ImmediateContext->OMGetBlendState(blend.GetAddressOf(), factor, &mask);
    ImmediateContext->RSGetViewports(&count, &vp);

    snapshot.handles[0] = reinterpret_cast<uint64>(rtv.Get());
    snapshot.handles[1] = reinterpret_cast<uint64>(dsv.Get());
    snapshot.handles[2] = reinterpret_cast<uint64>(dss.Get());
    snapshot.handles[3] = reinterpret_cast<uint64>(rs.Get());
    snapshot.handles[4] = reinterpret_cast<uint64>(blend.Get());
    snapshot.handles[5] = static_cast<uint64>(stencil);
    if (count > 0)
    {
        snapshot.viewport[0] = vp.TopLeftX;
        snapshot.viewport[1] = vp.TopLeftY;
        snapshot.viewport[2] = vp.Width;
        snapshot.viewport[3] = vp.Height;
        snapshot.viewport[4] = vp.MinDepth;
        snapshot.viewport[5] = vp.MaxDepth;
    }
    return snapshot;
}

void RendererDx11::ExecuteOperator(const RenderOperator& op, ID3D11InputLayout* layout)
{
    const auto* buffer = AsDX11Type(op.GeometryBuffer);
    if (!buffer || !buffer->mVertexBuffer || !buffer->mVertexBuffer->IsCurrentDevice())
        return;
    ID3D11Buffer* vertex = buffer->mVertexBuffer->Buffer();
    const UINT stride = op.mVertexFactory->GetStride();
    const UINT offset = 0;

    ImmediateContext->IASetPrimitiveTopology(D3D11Mapping::PrimitiveTopology(op.PrimType));
    ImmediateContext->IASetVertexBuffers(0, 1, &vertex, &stride, &offset);
    ImmediateContext->IASetInputLayout(layout);
    if (buffer->mIndexBuffer)
    {
        if (!buffer->mIndexBuffer->IsCurrentDevice())
            return;
        ID3D11Buffer* index = buffer->mIndexBuffer->Buffer();
        ImmediateContext->IASetIndexBuffer(index, DXGI_FORMAT_R32_UINT, 0);
        ImmediateContext->DrawIndexed(op.IndexCount, op.StartIndex, op.BaseVertexIndex);
        Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
            static_cast<std::uint32_t>(op.IndexCount > 0 ? op.IndexCount : 0), 1u, true, false);
        RhiDebugTracker::Get().OnDraw(op);
    }
    else
    {
        ImmediateContext->Draw(op.IndexCount, op.BaseVertexIndex);
        Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
            static_cast<std::uint32_t>(op.IndexCount > 0 ? op.IndexCount : 0), 1u, false, false);
        RhiDebugTracker::Get().OnDraw(op);
    }
}

void RendererDx11::Shutdown()
{
    presentation_ = {};
    frameQueries_ = {};
    intervals_ = {};
    intervalSerial_=0;
    frameQuery_ = 0;
    timingStage_ = 0;
    frameEventQuery_.Reset();
    if (!D3D11Device)
        return;

    ImmediateContext->ClearState();
    renderPassStack_.clear();
    samplerStates_.clear();
    blendStates_.clear();
    depthStencilStates_.clear();
    rasterizerStates_.clear();
    ReleaseFrameBuffer();
    ReleaseDX11VertexLayoutCache();
    ReleaseDX11GeometryBufferCache();
    ++DeviceGenerationDX11;

    SwapChain->Release();
    SwapChain = nullptr;
    Annotation.Reset();
    ImmediateContext->Flush();
    ImmediateContext->Release();
    ImmediateContext = nullptr;

#ifdef _DEBUG
    ComPtr<ID3D11Debug> debug;
    if (SUCCEEDED(D3D11Device->QueryInterface(IID_PPV_ARGS(debug.GetAddressOf()))))
    {
        debug->ReportLiveDeviceObjects(static_cast<D3D11_RLDO_FLAGS>(D3D11_RLDO_DETAIL | D3D11_RLDO_IGNORE_INTERNAL));
    }
#endif
    D3D11Device->Release();
    D3D11Device = nullptr;
}

} // namespace Aurora
