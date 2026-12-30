#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/Particles/GPUParticleSystem.h"
#include "Scene/CGeometry.h"

#include <limits>

namespace Aurora
{
namespace
{
std::unique_ptr<GPUBuffer> Constants(IRenderDevice& device, uint32 bytes)
{
    return device.CreateBuffer({bytes, 0, GPUBufferUsage::Dynamic, GPU_BUFFER_BIND_CONSTANT});
}

std::unique_ptr<GPUShaderObject> Stage(IRenderDevice& device, ShaderStage stage,
    const ShaderAsset& asset, const ShaderStageBinary& binary)
{
    if (binary.bytecode.empty())
        return {};
    return device.CreateShaderStage(stage, asset.id, binary.bytecode.data(), binary.bytecode.size());
}
}

bool GPUParticleSystem::Create(IRenderDevice& device, const ShaderAsset& simulation, uint32 stateStride,
    uint32 constantsSize, uint32 capacity)
{
    const auto bytes = uint64(capacity) * stateStride;
    const auto instanceBytes = uint64(capacity) * InstanceStride;
    const auto max = (std::numeric_limits<uint32>::max)();
    if (&device != GRenderDevice || !device.SupportsCompute() || !capacity || !stateStride || stateStride % 4 ||
        !constantsSize || constantsSize % 16 || bytes > max || instanceBytes > max)
        return false;

    GPUParticleSystem next;
    next.device_ = &device;
    next.generation_ = device.GetDeviceGeneration();
    next.capacity_ = capacity;
    next.compute_ = Stage(device, ShaderStage::Compute, simulation, simulation.compute);
    next.constants_ = Constants(device, constantsSize);
    const GPUBufferDesc stateDesc{static_cast<uint32>(bytes), stateStride, GPUBufferUsage::Default,
        GPU_BUFFER_BIND_SHADER_RESOURCE | GPU_BUFFER_BIND_UNORDERED_ACCESS, GPUBufferViewType::Structured, true};
    for (auto& state : next.states_)
        state = device.CreateBuffer(stateDesc);
    next.instances_ = device.CreateBuffer({static_cast<uint32>(instanceBytes), 0, GPUBufferUsage::Default,
        GPU_BUFFER_BIND_VERTEX | GPU_BUFFER_BIND_UNORDERED_ACCESS, GPUBufferViewType::Raw, true});
    if (!next.compute_ || !next.constants_ || !next.states_[0] || !next.states_[1] || !next.instances_)
        return false;
    *this = std::move(next);
    return true;
}

bool GPUParticleSystem::Step(const void* constants, uint32 count, uint32 threadsPerGroup)
{
    GA_PROFILE_SCOPE_CAT("GPUParticleSystem::Step", ProfileCategory::Render);
    if (device_ != GRenderDevice || !device_ || generation_ != device_->GetDeviceGeneration() ||
        !constants || count > capacity_ || !threadsPerGroup)
        return false;
    if (!count)
        return true;
    if (!device_->UpdateBuffer(*constants_, constants, constants_->GetDesc().byteSize))
        return false;
    const ComputeBufferBinding srvs[]{{0, states_[current_].get()}};
    const ComputeRWBufferBinding uavs[]{{0, states_[current_ ^ 1].get()}, {1, instances_.get()}};
    const ComputeBufferBinding params[]{{0, constants_.get()}};
    ComputeDispatchDesc dispatch{};
    dispatch.shader = compute_.get();
    dispatch.constantBuffers = params;
    dispatch.constantCount = 1;
    dispatch.srvBuffers = srvs;
    dispatch.srvBufferCount = 1;
    dispatch.uavBuffers = uavs;
    dispatch.uavBufferCount = 2;
    dispatch.groupCountX = 1 + (count - 1) / threadsPerGroup;
    dispatch.groupCountY = 1;
    dispatch.groupCountZ = 1;
    dispatch.recordInFrame = true;
    dispatch.debugName = "ParticleCompute";
    if (!device_->DispatchCompute(dispatch))
        return false;
    current_ ^= 1;
    return true;
}

bool GPUParticleSystem::ReadState(void* output, size_t bytes) const
{
    return device_ && device_ == GRenderDevice && generation_ == device_->GetDeviceGeneration() &&
        device_->FinishFrame() && device_->ReadBuffer(*states_[current_], output, bytes);
}

uint64 GPUParticleSystem::AllocatedBytes() const
{
    return instances_ ? uint64(instances_->GetDesc().byteSize) + 2ull * states_[0]->GetDesc().byteSize : 0;
}

bool ParticleRenderer::Create(IRenderDevice& device, const ShaderAsset& program)
{
    static_assert(sizeof(ParticleCamera) == 160);
    if (&device != GRenderDevice)
        return false;
    ParticleRenderer next;
    next.device_ = &device;
    next.generation_ = device.GetDeviceGeneration();
    next.vertex_ = Stage(device, ShaderStage::Vertex, program, program.vertex);
    next.pixel_ = Stage(device, ShaderStage::Pixel, program, program.pixel);
    next.camera_ = Constants(device, sizeof(ParticleCamera));
    next.appearance_ = Constants(device, 2*sizeof(Vector4f));
    if (!next.vertex_ || !next.pixel_ || !next.camera_ || !next.appearance_)
        return false;
    *this = std::move(next);
    return true;
}

bool ParticleRenderer::Draw(const GPUBuffer& instances, uint32 first, uint32 count,
    const ParticleCamera& camera, Texture* density, float strength, const ParticleAtmosphere& air)
{
    GA_PROFILE_SCOPE_CAT("ParticleRenderer::Draw", ProfileCategory::Render);
    if (device_ != GRenderDevice || !device_ || generation_ != device_->GetDeviceGeneration())
        return false;
    if (!count)
        return true;
    const Vector4f appearance[] = {{strength, density ? 1.0f : 0.0f, air.slices, air.inverseFar}, air.view};
    if (!device_->UpdateBuffer(*camera_, &camera, sizeof(camera)) ||
        !device_->UpdateBuffer(*appearance_, &appearance, sizeof(appearance)))
        return false;
    CVertexFactory layout;
    layout.mStride = GPUParticleSystem::InstanceStride;
    layout.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_POSITION, 0});
    layout.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_COLOR, 0});
    constexpr SamplerDesc sampler{TextureFilter::Linear, TextureAddress::Clamp,
        TextureAddress::Clamp, TextureAddress::Clamp};
    DepthStencilDesc depth{};
    depth.depthFunc = CompareFunc::LessEqual;
    depth.depthWrite = false;
    if (!device_->SetRasterizerState({false, CullMode::None}) ||
        !device_->SetDepthStencilState(depth) ||
        !device_->SetBlendState({true, BlendFactor::One, BlendFactor::One, BlendOp::Add, 0x0f, false}))
        return false;

    device_->BindVertexShader(vertex_.get());
    device_->BindPixelShader(pixel_.get());
    device_->BindConstantBuffer(ShaderStage::Vertex, 0, camera_.get());
    device_->BindConstantBuffer(ShaderStage::Pixel, 0, appearance_.get());
    device_->BindShaderTexture(ShaderStage::Pixel, 0, density);
    device_->BindShaderTexture(ShaderStage::Pixel, 1, air.aerial);
    if (!device_->SetShaderSampler(ShaderStage::Pixel, 0, &sampler))
        return false;

    RenderOperator op(nullptr, RenderOperator::PT_TRIANGLESTRIP, 0, 0, 4, &layout);
    op.InstanceBuffer = &instances;
    op.InstanceCount = count;
    op.FirstInstance = first;
    return device_->ExecuteShaderDraw(op, *vertex_);
}
}
