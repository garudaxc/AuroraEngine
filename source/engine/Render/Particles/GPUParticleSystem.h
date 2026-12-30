#pragma once

#include "Render/RHI/Renderer.h"
#include "Math/Matrix.h"
#include "Shader/ShaderAsset.h"
#include <array>
#include <memory>

namespace Aurora
{
// The simulation shader reads state at t0 and writes state and instances at u0/u1.
// Each invocation owns one particle. The caller supplies the matching constants.
class GPUParticleSystem
{
public:
    static constexpr uint32 InstanceStride = 32;

    bool Create(IRenderDevice& device, const ShaderAsset& simulation, uint32 stateStride,
        uint32 constantsSize, uint32 capacity);
    bool Step(const void* constants, uint32 count, uint32 threadsPerGroup);
    const GPUBuffer* Instances() const { return instances_.get(); }
    bool ReadState(void* output, size_t bytes) const;
    uint64 AllocatedBytes() const;

private:
    IRenderDevice* device_ = nullptr;
    uint64 generation_ = 0;
    std::unique_ptr<GPUShaderObject> compute_;
    std::unique_ptr<GPUBuffer> constants_;
    std::array<std::unique_ptr<GPUBuffer>, 2> states_;
    std::unique_ptr<GPUBuffer> instances_;
    uint32 current_ = 0;
    uint32 capacity_ = 0;
};

struct ParticleCamera
{
    Matrix4f worldToClip;
    Vector4f right;
    Vector4f up;
    Matrix4f localToWorld = Matrix4f::IDENTITY;
};

struct ParticleAtmosphere
{
    Texture* aerial = nullptr;
    Vector4f view{0,0,0,0};
    float inverseFar = 0;
    float slices = 0;
};

class ParticleRenderer
{
public:
    bool Create(IRenderDevice& device, const ShaderAsset& program);
    bool Draw(const GPUBuffer& instances, uint32 first, uint32 count,
        const ParticleCamera& camera, Texture* density, float strength, const ParticleAtmosphere& air = {});

private:
    IRenderDevice* device_ = nullptr;
    uint64 generation_ = 0;
    std::unique_ptr<GPUShaderObject> vertex_;
    std::unique_ptr<GPUShaderObject> pixel_;
    std::unique_ptr<GPUBuffer> camera_;
    std::unique_ptr<GPUBuffer> appearance_;
};
}
