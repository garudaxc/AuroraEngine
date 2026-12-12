#pragma once

#include <cstdint>

namespace Aurora
{

enum class GPUBufferUsage : std::uint8_t
{
    Immutable,
    Default,
    Dynamic,
};

enum GPUBufferBindFlags : std::uint32_t
{
    GPU_BUFFER_BIND_NONE = 0,
    GPU_BUFFER_BIND_VERTEX = 1u << 0,
    GPU_BUFFER_BIND_INDEX = 1u << 1,
    GPU_BUFFER_BIND_CONSTANT = 1u << 2,
    GPU_BUFFER_BIND_SHADER_RESOURCE = 1u << 3,
    GPU_BUFFER_BIND_UNORDERED_ACCESS = 1u << 4,
};

enum class GPUBufferViewType : std::uint8_t
{
    None,
    Structured,
    Raw,
};

struct GPUBufferDesc
{
    std::uint32_t byteSize = 0;
    std::uint32_t elementStride = 0;
    GPUBufferUsage usage = GPUBufferUsage::Immutable;
    std::uint32_t bindFlags = GPU_BUFFER_BIND_NONE;
    GPUBufferViewType viewType = GPUBufferViewType::None;
    // Device-local buffers require Default usage with no initial data and do not support UpdateBuffer.
    bool deviceLocal = false;
};

struct GeometryBufferDesc
{
    bool shaderManagedLayout = false;
    bool writableVertices = false;
};

class GPUBuffer
{
public:
    virtual ~GPUBuffer() = default;
    const GPUBufferDesc& GetDesc() const { return desc_; }

protected:
    explicit GPUBuffer(const GPUBufferDesc& desc) : desc_(desc) {}
    GPUBufferDesc desc_;
};

} // namespace Aurora
