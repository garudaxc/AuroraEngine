#pragma once

#include "Render/RHI/GPUBuffer.h"

#include <cstdint>
#include <d3d11.h>
#include <wrl/client.h>

namespace Aurora
{

std::uint64_t GetDeviceGenerationDX11();

class GPUBufferDX11 final : public GPUBuffer
{
public:
    GPUBufferDX11(const GPUBufferDesc& desc, std::uint64_t deviceGeneration,
        Microsoft::WRL::ComPtr<ID3D11Buffer> buffer,
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv,
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav)
        : GPUBuffer(desc),
          deviceGeneration_(deviceGeneration),
          buffer_(std::move(buffer)),
          srv_(std::move(srv)),
          uav_(std::move(uav))
    {
    }

    ID3D11Buffer* Buffer() const { return buffer_.Get(); }
    ID3D11ShaderResourceView* SRV() const { return srv_.Get(); }
    ID3D11UnorderedAccessView* UAV() const { return uav_.Get(); }
    std::uint64_t DeviceGeneration() const { return deviceGeneration_; }
    bool IsCurrentDevice() const { return deviceGeneration_ == GetDeviceGenerationDX11(); }

private:
    std::uint64_t deviceGeneration_ = 0;
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav_;
};

inline GPUBufferDX11* AsGPUBufferDX11(GPUBuffer* buffer)
{
    return dynamic_cast<GPUBufferDX11*>(buffer);
}

inline const GPUBufferDX11* AsGPUBufferDX11(const GPUBuffer* buffer)
{
    return dynamic_cast<const GPUBufferDX11*>(buffer);
}

} // namespace Aurora
