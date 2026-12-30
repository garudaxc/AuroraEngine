#pragma once

#include "Render/RHI/Renderer.h"
#include "OpenGL/OpenGLShaderLibrary.h"

namespace Aurora
{

class GLRenderDeviceBase : public IRenderDevice
{
public:
    ~GLRenderDeviceBase() override = default;

    GPUShaderObject* CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader) override;
    Texture* CreateTexture(File* file) override;
    Texture* CreateTexture(Texture::Type type, const Texture::Desc& desc) override;
    RenderTarget* CreateRenderTarget(const RenderTarget::Desc& desc) override;

    void Clear(int clearMask, const Color& clearColor, float fDepth, uint8 nStencil) override;

    RenderTarget* GetFrameBuffer() override;
    RenderTarget* GetDepthStencil() override;

    void SetRenderTarget(uint idx, RenderTarget* pRenderTarget) override;
    void SetDepthStencil(RenderTarget* pDepthStencil) override;
    void SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil) override;

    using IRenderDevice::CreateGeometryBuffer;
    CGPUGeometryBuffer* CreateGeometryBuffer(const CGeometry* InGeometry, CVertexFactory* InVertexFactory) override;
    void ExecuteOperator(const RenderOperator& op) override;

    void SetViewport(int x, int y, uint width, uint height) override;
    void BindGraphicsProgram(uint32 program) override;
    void BindVertexShader(GPUShaderObject* shaderHandle) override;
    void BindPixelShader(GPUShaderObject* shaderHandle) override;

    Handle CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings) override;
    void BindTexture(Handle binding, Texture* texture) override;

protected:
    virtual GLSLBuildOptions GetGLSLBuildOptions() const = 0;
    virtual bool SupportsBaseVertex() const { return false; }
};

} // namespace Aurora
