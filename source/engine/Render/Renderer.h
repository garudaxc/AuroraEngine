#ifndef GARENDERER_H
#define GARENDERER_H

#include "Core/Types.h"
#include "Scene/CGeometry.h"
#include "Resource/Texture.h"
#include "Render/GPUBuffer.h"
#include "Render/RayTracing.h"
#include "Render/RenderState.h"
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <string>

namespace Aurora
{

    class BaseShader;
    class ShaderConstTable;
    class Texture;
    class RenderOperator;
    class VertexLayout;
    class RenderTarget;
    class StateValuePair;
    class CShaderParameterContainer;
    class CVertexFactory;
    class CScreen;
    class MaterialBase;

    enum RendererType
    {
        DirectX11,
        OpenGL,
        Vulkan,
    };

    class RenderOperator
    {
    public:
        enum EPrimitiveType : int8
        {
            POINT_LIST = 0,
            PT_LINELIST,
            PT_LINESTRIP,
            PT_TRIANGLELIST,
            PT_TRIANGLESTRIP,
        };

        RenderOperator() = default;

        RenderOperator(CGPUGeometryBuffer* InGeometryBuffer,
                       EPrimitiveType InPrimType, int32 InBaseVertexIndex, uint InStartIndex,
                       int32 InIndexCount, CVertexFactory* InVertexFactory)
        {
            GeometryBuffer = InGeometryBuffer;
            PrimType = InPrimType;
            BaseVertexIndex = InBaseVertexIndex;
            StartIndex = InStartIndex;
            IndexCount = InIndexCount;
            mVertexFactory = InVertexFactory;
        }


        const GPUBuffer* InstanceBuffer = nullptr;
        uint32 InstanceCount = 0;
        uint32 FirstInstance = 0;

        Material* pMaterial = nullptr;
        MaterialInstance* pMtlInst = nullptr;
        CGPUGeometryBuffer* GeometryBuffer = nullptr;
        CVertexFactory* mVertexFactory = nullptr;

        EPrimitiveType PrimType = PT_TRIANGLELIST;

        int32 BaseVertexIndex;
        uint StartIndex;
        int32 IndexCount;
        const char* debugName = nullptr;
    };


    template<class type>
    int32 FindAvailableSlot(vector<type*>& v)
    {
        auto it = std::find(v.begin(), v.end(), nullptr);
        if (it == v.end())
        {
            v.push_back(nullptr);
            return v.size() - 1;
        }

        return std::distance(v.begin(), it);
    }

    template<class type>
    int32 FindAvailableSlot(vector<type>& v)
    {
        for (auto it = v.begin(); it != v.end(); ++it)
        {
            if (!it->Occupied)
            {
                return std::distance(v.begin(), it);
            }
        }

        v.push_back(type());
        return v.size() - 1;
    }


    class File;
    class CShaderParameterBuffer;
    
    class GPUShaderObject
    {
    public:
        virtual ~GPUShaderObject() = default;
    };

    class GPUShaderParameterBuffer
    {
    public:
        
    };

    class RenderStateObject
    {
    public:
        virtual ~RenderStateObject() = default;
    };

    
    struct ShaderCode
    {
        int8 type = 0;
        string name;
        string text;
        vector<string> includes;
        vector<pair<string, string>> defines;
    };

    
    struct ShaderTextureBinding
    {
        string Name;
        Handle handle = -1;
    };

    struct RenderPassDesc
    {
        RenderTarget* colorTarget = nullptr;
        RenderTarget* depthTarget = nullptr;
        bool useActiveColor = false;
        bool useActiveDepth = false;
        bool clearColor = false;
        Color clearColorValue = Color::BLACK;
        bool clearDepth = false;
        float clearDepthValue = 1.0f;
        uint8 clearStencilValue = 0;
        uint viewportWidth = 0;
        uint viewportHeight = 0;
        bool resetBlendState = false;
        bool overrideDepthStencil = false;
        DepthStencilDesc depthStencilDesc{};
        uint32 stencilRef = 0;
        const char* debugName = nullptr;
    };

    struct ComputeDispatchDesc
    {
        GPUShaderObject* shader = nullptr;
        const GPUBuffer* const* srvBuffers = nullptr;
        uint32 srvCount = 0;
        GPUBuffer* const* uavBuffers = nullptr;
        uint32 uavCount = 0;
        const GPUBuffer* const* constantBuffers = nullptr;
        uint32 constantCount = 0;
        uint32 groupCountX = 0;
        uint32 groupCountY = 0;
        uint32 groupCountZ = 0;
        // Record before the render pass. The caller keeps the resources alive through submission.
        bool recordInFrame = false;
        const Texture* const* srvTextures = nullptr;
        uint32 srvTextureCount = 0;
        Texture* const* uavTextures = nullptr;
        uint32 uavTextureCount = 0;
        const SamplerDesc* samplers = nullptr;
        uint32 samplerCount = 0;
        const RayTracingTLAS* const* accelerationStructures = nullptr;
        uint32 accelerationStructureCount = 0;
        const char* debugName = nullptr;
    };

    // Each image pass reads up to three SRVs and writes one distinct UAV.
    // All bindings remain alive through submission of the batch.
    struct TextureDispatch
    {
        GPUShaderObject* shader = nullptr;
        const GPUBuffer* constants = nullptr;
        const Texture* inputs[3]{};
        Texture* output = nullptr;
        SamplerDesc sampler{};
        uint32 groupsX = 0, groupsY = 0;
    };

    struct RenderOutputStateSnapshot
    {
        uint64 handles[6]{};
        float viewport[6]{};

        bool operator==(const RenderOutputStateSnapshot& other) const
        {
            return std::memcmp(handles, other.handles, sizeof(handles)) == 0 &&
                std::memcmp(viewport, other.viewport, sizeof(viewport)) == 0;
        }
    };

    

    struct PresentationStats
    {
        uint64 queued = 0;
        uint64 skipped = 0;
    };

    class IRenderDevice
    {
    public:
        enum ClearBufferMask
        {
            CLEAR_DEPTH_BUFFER   = 0x1,
            CLEAR_STENCIL_BUFFER = 0x2,
            CLEAR_FRAME_BUFFER   = 0x4,
        };

        virtual ~IRenderDevice() =default;


        static IRenderDevice* CreateDevice(RendererType InType, CScreen* InScreen);

        static bool Initialized();
        static RendererType GetDefaultType();
        static std::optional<RendererType> GetActiveType();

        virtual GPUShaderObject* CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader) = 0;

        virtual Texture* CreateTexture(File* file) = 0;

        virtual Texture* CreateTexture(Texture::Type type, const Texture::Desc& desc) = 0;

        // Uploads an immutable, single-mip RGBA8 texture. The caller owns the returned texture.
        virtual std::unique_ptr<Texture> CreateTexture2D(const Texture::Desc&, const Texture::InitialData&) { return {}; }
        // Uploads a 2D texture with explicit mip levels or automatic mipmap generation for uncompressed formats.
        virtual std::unique_ptr<Texture> CreateTexture2DMips(const Texture::Desc&, const Texture::InitialData*,
            size_t /*mipCount*/, bool /*generateMips*/ = false) { return {}; }
        virtual bool SupportsTextureFormat(Surface::Format) const { return false; }
        // Uploads an immutable cubemap texture (6 * nMipLevels subresources in mip-major face order).
        virtual std::unique_ptr<Texture> CreateTextureCube(const Texture::Desc&, const Texture::InitialData*, size_t) { return {}; }
        // Uploads an immutable 2D texture array (nDepth * nMipLevels subresources in layer-major mip order:
        // subresource[layer * nMipLevels + mip]). Supports uncompressed and block-compressed formats.
        virtual std::unique_ptr<Texture> CreateTexture2DArray(const Texture::Desc&, const Texture::InitialData*, size_t) { return {}; }
        // Updates a single mip level of a single-layer 2D texture created with bDynamic == 1.
        virtual bool UpdateTexture2D(Texture&, uint /*mipLevel*/, const Texture::InitialData&) { return false; }

        virtual RenderTarget* CreateRenderTarget(const RenderTarget::Desc& desc) = 0;
        virtual std::unique_ptr<RenderTarget> CreateColorTarget(uint /*width*/, uint /*height*/, Surface::Format /*format*/) { return {}; }
        virtual std::unique_ptr<RenderTarget> CreateDepthTarget(uint /*width*/, uint /*height*/, Surface::Format /*format*/) { return {}; }

        virtual uint64 GetDeviceGeneration() const { return 0; }
        virtual bool SupportsCompute() const { return false; }
        virtual bool SupportsRayTracing() const { return false; }
        virtual std::unique_ptr<RayTracingBLAS> CreateRayTracingBLAS(const RayTracingGeometryDesc&) { return {}; }
        virtual bool UpdateRayTracingBLAS(RayTracingBLAS&, const RayTracingGeometryDesc&, bool /*recordInFrame*/ = true) { return false; }
        virtual std::unique_ptr<RayTracingTLAS> CreateRayTracingTLAS(uint32 /*maxInstances*/) { return {}; }
        virtual bool UpdateRayTracingTLAS(RayTracingTLAS&, const RayTracingInstanceDesc*, uint32 /*instanceCount*/, bool /*recordInFrame*/ = true) { return false; }


        //////////////////////////////////////////////////////////////////////////

        virtual void Clear(int clearMask, const Color& clearColor = Color::BLUE, float fDepth = 1.0f, uint8 nStencil = 0) = 0;
        virtual bool Present() = 0;
        virtual PresentationStats GetPresentationStats() const { return {}; }
        virtual void MarkFrameStage(uint32) {}
        virtual bool GetFrameStageTimes(std::array<double, 3>&) { return false; }
        virtual bool FinishFrame() { return false; }
        virtual bool ResizeFrameBuffer(uint /*width*/, uint /*height*/) { return false; }
        virtual void PrepareForShutdown() noexcept {}
        virtual void Shutdown() {}

        virtual RenderTarget* GetFrameBuffer() = 0;
        virtual RenderTarget* GetDepthStencil() = 0;
        virtual void GetFrameBufferSize(uint& nWidth, uint& nHeight) = 0;

        virtual void SetRenderTarget(uint idx, RenderTarget* pRenderTarget) = 0;
        virtual void SetDepthStencil(RenderTarget* pDepthStencil) = 0;

        virtual void SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil) = 0;

        virtual void ExecuteOperator(const RenderOperator& op) = 0;

        virtual void SetViewport(int x, int y, uint width, uint height) = 0;

        /// Opaque graphics program handle; on OpenGL this is a `GLuint` program name. Zero unbinds.
        virtual void BindGraphicsProgram(uint32 /*program*/) {}

        /// High-level material bind entry. Backends can keep this as a no-op if unused.
        virtual void BindMaterial(const MaterialBase* /*material*/) {}

        virtual void BindVertexShader(GPUShaderObject* shaderHandle) = 0;
        virtual void BindPixelShader(GPUShaderObject* shaderHandle) = 0;

        virtual Handle CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings) = 0;
        // A null texture clears the reflected shader slot.
        virtual void BindTexture(Handle binding, Texture* texture) = 0;
        virtual Handle CreateShaderSamplerBinding(GPUShaderObject*, const char*) { return -1; }
        // A null descriptor unbinds the sampler. Native states are owned by the device.
        virtual bool SetSampler(Handle, const SamplerDesc*) { return false; }

        virtual CGPUGeometryBuffer* CreateGeometryBuffer(const CGeometry* /*InGeometry*/, CVertexFactory* /*InVertexFactory*/) { return nullptr; }
        virtual std::unique_ptr<CGPUGeometryBuffer> CreateGeometryBuffer(const CGeometry*, CVertexFactory*,
            const GeometryBufferDesc&) { return {}; }
        virtual std::unique_ptr<GPUBuffer> CreateBuffer(const GPUBufferDesc&, const void* /*initialData*/ = nullptr) { return {}; }
        virtual bool UpdateBuffer(GPUBuffer&, const void*, size_t) { return false; }
        virtual bool ReadBuffer(const GPUBuffer&, void*, size_t) { return false; }

        virtual GPUShaderParameterBuffer*   CreateShaderParameterBuffer(CShaderParameterBuffer* /*InBuffer*/) { return nullptr; }

        virtual void UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer* /*InBuffer*/, const Array<int8>& /*InData*/) {}

        
        virtual RenderStateObject*	CreateBlendState(bool /*BlendEnable*/, BlendFactor /*SrcBlend*/, BlendFactor /*DestBlend*/,
            BlendOp /*op*/, uint8 /*WriteMask*/, bool /*AlphaToCoverageEnable*/)   { return nullptr; }

        virtual void BindBlendState(RenderStateObject* /*handle*/, const Color& /*BlendFactor*/) {}


        virtual RenderStateObject*	CreateRasterizerState(bool /*FrontCounterClockwise*/, CullMode /*cullMode*/,
            FillMode /*fillMode*/, int /*DepthBias*/, int /*SlopeScaledDepthBias*/, bool /*AntialiasedLineEnable*/)     { return nullptr; }

        virtual void BindRasterizerState(RenderStateObject* /*handle*/)     {}
        // Binds the described state using a device-owned cache.
        virtual bool SetRasterizerState(const RasterizerDesc&) { return false; }
        virtual bool SetDepthStencilState(const DepthStencilDesc&, uint32 /*stencilRef*/ = 0) { return false; }
        virtual bool SetBlendState(const BlendDesc&, const Color& /*blendFactor*/ = Color::BLACK) { return false; }

        virtual bool BeginRenderPass(const RenderPassDesc&) { return false; }
        virtual void EndRenderPass() {}

        virtual std::unique_ptr<GPUShaderObject> CreateShaderStage(ShaderStage, const std::string&, const void*, size_t) { return {}; }
        virtual void BindConstantBuffer(ShaderStage, uint32 /*slot*/, const GPUBuffer*) {}
        virtual void BindShaderTexture(ShaderStage, uint32 /*slot*/, Texture*) {}
        virtual bool SetShaderSampler(ShaderStage, uint32 /*slot*/, const SamplerDesc*) { return false; }
        virtual bool PrepareShaderLayout(const CVertexFactory&, const GPUShaderObject&) { return false; }
        virtual bool ExecuteShaderDraw(const RenderOperator&, const GPUShaderObject&) { return false; }
        virtual std::unique_ptr<Texture> CreateComputeTexture(const Texture::Desc&) { return {}; }
        virtual bool DispatchTextures(const TextureDispatch*, size_t, double*) { return false; }
        virtual bool DispatchCompute(const ComputeDispatchDesc&) { return false; }
        virtual bool ReadTexture2D(const Texture&, void*, size_t) { return false; }
        virtual RenderOutputStateSnapshot CaptureOutputState() const { return {}; }
        virtual void PushDebugGroup(const char* /*name*/) {}
        virtual void PopDebugGroup() {}
    };

    class ScopedDebugGroup
    {
    public:
        ScopedDebugGroup(IRenderDevice* device, const char* name)
            : device_(device)
        {
            if (device_ && name)
                device_->PushDebugGroup(name);
            else
                device_ = nullptr;
        }
        ~ScopedDebugGroup()
        {
            if (device_)
                device_->PopDebugGroup();
        }
        ScopedDebugGroup(const ScopedDebugGroup&) = delete;
        ScopedDebugGroup& operator=(const ScopedDebugGroup&) = delete;

    private:
        IRenderDevice* device_ = nullptr;
    };

    class ScopedRenderPass
    {
    public:
        ScopedRenderPass(IRenderDevice& device, const RenderPassDesc& desc)
            : device_(device), active_(device_.BeginRenderPass(desc))
        {
        }
        ~ScopedRenderPass()
        {
            if (active_)
                device_.EndRenderPass();
        }
        ScopedRenderPass(const ScopedRenderPass&) = delete;
        ScopedRenderPass& operator=(const ScopedRenderPass&) = delete;

        explicit operator bool() const { return active_; }

    private:
        IRenderDevice& device_;
        bool active_ = false;
    };

    extern RendererType GActiveRendererType;

    extern IRenderDevice* GRenderDevice;

    class ResourceBufferMapper
    {
    public:
        ResourceBufferMapper(Handle handle);
        ~ResourceBufferMapper();

        void* Ptr();

    private:
        void* pointer = nullptr;
        Handle handle_ = -1;
    };




}

#include "Render/RenderStateBlendRaster.h"

#endif
