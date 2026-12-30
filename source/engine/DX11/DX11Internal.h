#pragma once

#include "Core/stdheader.h"
#include <Windows.h>
#include <d3d11.h>
#include <d3d11shader.h>
#include <D3Dcompiler.h>
#include <DXGI.h>
#include <array>
#include <wrl/client.h>

#include "DX11/GPUBufferDX11.h"
#include "Render/RHI/RenderState.h"
#include "Render/RHI/Renderer.h"
#include "Shader/Shader.h"

namespace Aurora
{

enum RESOURCE_FLAG : int32
{
    RESOURCE_FLAG_SHADER = 0x01000000,
    RESOURCE_FLAG_BUFFER = 0x02000000,
    RESOURCE_FLAG_TEXTURE = 0x04000000,
    RESOURCE_FLAG_SAMPLER = 0x08000000,
};

enum SHADER_FLAG : int32
{
    SHADER_FLAG_VERTEX = 0x00010000,
    SHADER_FLAG_PIXEL = 0x00020000,
    SHADER_FLAG_GEOMETRY = 0x00040000,
};

struct DeviceState11
{
    ID3D11RenderTargetView* rts[4];
    ID3D11DepthStencilView* ds;
};

struct Dx11TextureBind
{
    ID3D11Resource* pTexture = nullptr;
    ID3D11RenderTargetView* pRTView = nullptr;
    ID3D11DepthStencilView* pDSView = nullptr;
};

class GPUShaderObjectDX11 : public GPUShaderObject
{
public:
    struct SReferenceBufferInfo
    {
        int32 Slot;
        class GPUShaderParameterBufferDX11* Buffer = nullptr;
    };

    ~GPUShaderObjectDX11() override;

    string Name;
    uint64 DeviceGeneration = 0;

    ID3D11VertexShader* VertexShader = nullptr;
    ID3D11PixelShader* PixelShader = nullptr;
    ID3D11ComputeShader* ComputeShader = nullptr;
    ID3D11ShaderReflection* Reflector = nullptr;
    vector<uint8_t> Bytecode;
    vector<int32> constBuffers;

    class GPUShaderParameterBufferDX11* ParameterBuffer = nullptr;

    Array<SReferenceBufferInfo> ReferencedBuffers;
};

class CGPUGeometryBufferDX11 : public CGPUGeometryBuffer
{
public:
    ~CGPUGeometryBufferDX11() override = default;

    GPUBuffer* GetVertexBuffer() override { return mVertexBuffer.get(); }
    const GPUBuffer* GetVertexBuffer() const override { return mVertexBuffer.get(); }

    std::unique_ptr<GPUBufferDX11> mVertexBuffer;
    std::unique_ptr<GPUBufferDX11> mIndexBuffer;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> mLayout;
};

struct ShaderParameterBindInfo
{
    string Name;
    int32 Offset;
    int32 Size;
    void* Source;
};

struct GPUShaderParameterBufferDX11 : public GPUShaderParameterBuffer
{
    ~GPUShaderParameterBufferDX11()
    {
        if (D3DBuffer)
            D3DBuffer->Release();
    }

    string Name;
    int32 Slot = 0;
    int32 Size = 0;
    ID3D11Buffer* D3DBuffer = nullptr;

    vector<ShaderParameterBindInfo> Bindings;

    String HLSLCode;
};

enum class RenderStateFlag : uint8
{
    BLEND = 0x1,
    DEPTH_STENCIL = 0x2,
    RASTERIZER = 0x4,
};

class RenderStateObjectDx11 : public RenderStateObject
{
public:
    int32 Flag = 0;
    Microsoft::WRL::ComPtr<ID3D11BlendState> BlendState;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> RasterizerState;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> DepthStencilState;
};

class RendererDx11 : public IRenderDevice
{
public:
    RendererDx11();
    ~RendererDx11(void) override;

    GPUShaderObject* CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader) override;

    Texture* CreateTexture(File* file) override;
    Texture* CreateTexture(Texture::Type type, const Texture::Desc& desc) override;
    std::unique_ptr<Texture> CreateTexture2D(const Texture::Desc& desc, const Texture::InitialData& data) override;
    std::unique_ptr<Texture> CreateTexture2DMips(const Texture::Desc& desc, const Texture::InitialData* mips,
        size_t mipCount, bool generateMips = false) override;
    bool SupportsTextureFormat(Surface::Format format) const override;
    std::unique_ptr<Texture> CreateTextureCube(const Texture::Desc& desc, const Texture::InitialData* subresources,
        size_t subresourceCount) override;
    std::unique_ptr<Texture> CreateTexture2DArray(const Texture::Desc& desc, const Texture::InitialData* subresources,
        size_t subresourceCount) override;
    std::unique_ptr<Texture> CreateUploadTexture(const Texture::Desc&) override;
    bool UploadTextureRows(Texture&,uint32 mip,uint32 first,uint32 rows,const Texture::InitialData&) override;
    bool UpdateTexture2D(Texture& texture, uint mipLevel, const Texture::InitialData& data) override;
    RenderTarget* CreateRenderTarget(const RenderTarget::Desc& desc) override;
    std::unique_ptr<RenderTarget> CreateColorTarget(uint width, uint height, Surface::Format format) override;
    std::unique_ptr<RenderTarget> CreateDepthTarget(uint width, uint height, Surface::Format format) override;

    uint64 GetDeviceGeneration() const override;
    RenderDeviceCaps GetCapabilities() const override;
    bool SupportsCompute() const override;

    void Clear(int clearMask, const Color& clearColor = Color::BLUE, float fDepth = 1.0f, uint8 nStencil = 0) override;
    bool Present() override;
    bool ResizeFrameBuffer(uint width, uint height) override;
    void Shutdown() override;

    RenderTarget* GetFrameBuffer() override;
    RenderTarget* GetDepthStencil() override;

    void SetRenderTarget(uint idx, RenderTarget* pRenderTarget) override;
    void SetDepthStencil(RenderTarget* pDepthStencil) override;
    void SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil) override;

    void ExecuteOperator(const RenderOperator& op) override;
    void GetFrameBufferSize(uint& nWidth, uint& nHeight) override;
    void SetViewport(int x, int y, uint width, uint height) override;
    void BindGraphicsProgram(uint32 program) override;

    void BindVertexShader(GPUShaderObject* shaderHandle) override;
    void BindPixelShader(GPUShaderObject* shaderHandle) override;

    Handle CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings) override;
    void BindTexture(Handle binding, Texture* texture) override;
    Handle CreateShaderSamplerBinding(GPUShaderObject* shaderHandle, const char* name) override;
    bool SetSampler(Handle binding, const SamplerDesc* desc) override;

    ID3D11InputLayout* GetOrCreateVertexLayout(const vector<VertexLayoutItem>& layoutItems,
        const vector<uint8_t>* bytecode = nullptr, bool perInstance = false);
    void ExecuteOperator(const RenderOperator& op, ID3D11InputLayout* layout);

    Handle CreateVertexBufferHandle(const void* data, int32 size);
    Handle CreateIndexBufferHandle(const void* data, int32 size);

    CGPUGeometryBuffer* CreateGeometryBuffer(const CGeometry* InGeometry, CVertexFactory* InVertexFactory) override;
    std::unique_ptr<CGPUGeometryBuffer> CreateGeometryBuffer(const CGeometry* geometry, CVertexFactory* vertexFactory,
        const GeometryBufferDesc& desc) override;
    std::unique_ptr<GPUBuffer> CreateBuffer(const GPUBufferDesc& desc, const void* initialData = nullptr) override;
    bool UpdateBuffer(GPUBuffer& buffer, const void* data, size_t byteSize) override;
    bool ReadBuffer(const GPUBuffer& buffer, void* destination, size_t byteSize) override;

    GPUShaderParameterBuffer* CreateShaderParameterBuffer(CShaderParameterBuffer* InBuffer) override;
    void UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer* InBuffer, const Array<int8>& InData) override;

    RenderStateObject* CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend, BlendOp op,
        uint8 WriteMask, bool AlphaToCoverageEnable) override;
    void BindBlendState(RenderStateObject* handle, const Color& BlendFactor) override;

    RenderStateObject* CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode, FillMode fillMode,
        int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable) override;
    void BindRasterizerState(RenderStateObject* handle) override;
    bool SetRasterizerState(const RasterizerDesc& desc) override;
    bool SetDepthStencilState(const DepthStencilDesc& desc, uint32 stencilRef = 0) override;
    bool SetBlendState(const BlendDesc& desc, const Color& blendFactor = Color::BLACK) override;

    bool BeginRenderPass(const RenderPassDesc& desc) override;
    void EndRenderPass() override;

    std::unique_ptr<GPUShaderObject> CreateShaderStage(ShaderStage stage, const std::string& name,
        const void* bytecode, size_t bytecodeSize) override;
    void BindConstantBuffer(ShaderStage stage, uint32 slot, const GPUBuffer* buffer) override;
    void BindShaderTexture(ShaderStage stage, uint32 slot, Texture* texture) override;
    bool SetShaderSampler(ShaderStage stage, uint32 slot, const SamplerDesc* desc) override;
    void MarkFrameStage(uint32 stage) override;
    bool GetFrameStageTimes(std::array<double, 3>& times) override;
    uint64 BeginGpuInterval() override;
    void EndGpuInterval(uint64 id) override;
    bool TryGpuInterval(uint64 id,double& ms) override;
    bool FinishFrame() override;

    bool PrepareShaderLayout(const CVertexFactory& factory, const GPUShaderObject& vertexShader) override;
    bool ExecuteShaderDraw(const RenderOperator& op, const GPUShaderObject& vertexShader) override;
    bool ExecuteShaderDrawIndirect(const IndirectDrawDesc& desc, const GPUShaderObject& vertexShader) override;
    std::unique_ptr<Texture> CreateComputeTexture(const Texture::Desc&) override;
    bool DispatchTextures(const TextureDispatch*, size_t, double*) override;
    bool DispatchCompute(const ComputeDispatchDesc& desc) override;
    bool ReadTextureMip(const Texture&, uint32, void*, size_t) override;
    RenderOutputStateSnapshot CaptureOutputState() const override;
    void PushDebugGroup(const char* name) override;
    void PopDebugGroup() override;
    PresentationStats GetPresentationStats() const override { return presentation_; }

private:
    static void BeginLabel(const char* name);
    static void EndLabel();
    static void NameOutput(ID3D11View* view, const char* pass, const char* role, uint32 slot = 0);
    PresentationStats presentation_;
    struct FrameQueries
    {
        Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
        std::array<Microsoft::WRL::ComPtr<ID3D11Query>, 4> stamps;
        bool pending = false;
    };
    std::array<FrameQueries, 6> frameQueries_;
    struct Interval
    {
        Microsoft::WRL::ComPtr<ID3D11Query> frequency,begin,end;
    };
    std::array<Interval,32> intervals_;
    uint64 intervalSerial_=0;
    std::size_t frameQuery_ = 0;
    uint32 timingStage_ = 0;
    Microsoft::WRL::ComPtr<ID3D11Query> frameEventQuery_;

    struct SavedRenderPassState
    {
        std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthStencil;
        UINT stencilRef = 0;
        Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
        float blendFactor[4]{};
        UINT sampleMask = 0xffffffffu;
        Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer;
        std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports{};
        UINT viewportCount = 0;
        RenderTarget* activeColorTarget = nullptr;
        RenderTarget* activeDepthTarget = nullptr;
    };

    vector<pair<RasterizerDesc, std::unique_ptr<RenderStateObject>>> rasterizerStates_;
    vector<pair<DepthStencilDesc, Microsoft::WRL::ComPtr<ID3D11DepthStencilState>>> depthStencilStates_;
    vector<pair<BlendDesc, Microsoft::WRL::ComPtr<ID3D11BlendState>>> blendStates_;
    vector<pair<SamplerDesc, Microsoft::WRL::ComPtr<ID3D11SamplerState>>> samplerStates_;
    vector<SavedRenderPassState> renderPassStack_;
    RenderTarget* activeColorTarget_ = nullptr;
    RenderTarget* activeDepthTarget_ = nullptr;
};

extern ID3D11Device* D3D11Device;
extern ID3D11DeviceContext* ImmediateContext;
extern DeviceState11 GDeviceState;
extern uint64 DeviceGenerationDX11;

inline ID3D11Device* GetDX11Device() { return D3D11Device; }
inline ID3D11DeviceContext* GetDX11ImmediateContext() { return ImmediateContext; }

inline CGPUGeometryBufferDX11* AsDX11Type(CGPUGeometryBuffer* InBase)
{
    return static_cast<CGPUGeometryBufferDX11*>(InBase);
}

inline GPUShaderObjectDX11* AsDX11Type(GPUShaderObject* InBase)
{
    return static_cast<GPUShaderObjectDX11*>(InBase);
}

class D3D11Mapping
{
public:
    static D3D11_PRIMITIVE_TOPOLOGY PrimitiveTopology(RenderOperator::EPrimitiveType priType);
};

Surface::Format FormatD3DToEngine(uint fmt);
DXGI_FORMAT FormatEngineToD3D(Surface::Format fmt);
const char* MapDX11SemanticName(Vertex::ElemUsage usage);
DXGI_FORMAT MapDX11VertexElemType(Vertex::ElemType type);
D3D11_BLEND MapBlendFactor(BlendFactor factor);
D3D11_BLEND_OP MapBlendOp(BlendOp op);
D3D11_CULL_MODE MapCullMode(CullMode mode);
D3D11_COMPARISON_FUNC MapCmpFunc(CompareFunc fuc);
D3D11_FILL_MODE MapFillMode(FillMode mode);
D3D11_STENCIL_OP MapStencilOp(StencilOp op);

void ReleaseDX11GeometryBufferCache();
void ReleaseDX11VertexLayoutCache();
ID3D11ShaderResourceView* GetDx11TextureSrv(const Texture* texture, uint32 mipLevel);
ID3D11UnorderedAccessView* GetDx11TextureUav(Texture* texture, uint32 mipLevel);

} // namespace Aurora
