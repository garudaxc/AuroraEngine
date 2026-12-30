#pragma once

#include "Render/Environment/InfiniteGround.h"
#include "Render/RHI/RayTracing.h"
#include "Render/Lighting/RtaoPass.h"
#include "Render/Lighting/RtShadowPass.h"
#include "Render/Pipeline/SceneFrame.h"
#include "Render/Characters/SkinnedModel.h"
#include "Render/Characters/SkinningPass.h"

namespace Aurora
{
// Standard PBR skinned geometry. Initialized only when a host supplies a pose.
// Ground geometry is part of the acceleration structures, so this pass shares
// the environment/ground lifetime and is rebuilt before the swap.
class SceneSkinnedPass
{
public:
    bool Create(IShaderAssetLibrary& assets, SkinnedModel& model, StudioEnvironment& environment,
        InfiniteGroundPass& ground, std::string& error);
    bool Matches(const SkinnedModel& model) const { return geometry_ == model.GeometryBuffer(); }
    bool RayTracingReady() const { return sceneTlas_ != nullptr; }
    bool Prepare(const SceneSkin& skin, std::string& error);
    void Trace(const SceneSkin& skin, const ExtractedRenderScene& scene, const PostProcessComponent& post,
        unsigned width, unsigned height, RtaoFrame& ao, RtShadowFrame& shadow, FrameResult& result);
    bool Draw(const SceneSkin& skin, const ModelComponent& model, const ExtractedRenderScene& scene,
        const DirectionalShadowFrame& shadow,
        const RtaoFrame& ao, const RtShadowFrame& rtShadow, RenderVisualizationMode viz, std::string& error);

private:
    void TryInitRayTracing(SkinnedModel& model);
    IShaderAssetLibrary* assets_ = nullptr;
    InfiniteGroundPass* ground_ = nullptr;
    const StudioEnvironment* environment_ = nullptr;
    const CGPUGeometryBuffer* geometry_ = nullptr;
    std::string rtError_;
    std::shared_ptr<const ShaderAsset> skinningShader_;
    std::shared_ptr<const ShaderAsset> pbrShader_;
    std::unique_ptr<ShaderProgram> pbrProgram_;
    ShaderProgram::Parameters charView_, charMaterial_, charObject_;
    ShaderProgram::Parameter pViewProj_, pLightDir_, pLightInt_, pLightCol_, pCamPos_, pWorld_, pNormal_;
    PbrMaterialBindingHandles pbrHandles_;
    DirectionalShadowReceiver charShadow_;
    AtmosphereFogReceiver charFog_;
    RtaoReceiver charRtao_;
    RtShadowReceiver charRtShadow_;
    RenderVisualizationReceiver charViz_;
    RtaoPass rtaoPass_;
    RtShadowPass rtShadowPass_;
    std::unique_ptr<RayTracingBLAS> charBlas_;
    std::unique_ptr<RayTracingBLAS> groundBlas_;
    std::unique_ptr<RayTracingTLAS> sceneTlas_;
    std::unique_ptr<ShaderProgram> gbufferProgram_;
    ShaderProgram::Parameters gbufView_, gbufMaterial_, gbufObject_;
    ShaderProgram::Parameter gbufViewProj_, gbufWorld_, gbufNormal_;
    PbrMaterialBindingHandles gbufHandles_;
    std::unique_ptr<ShaderProgram> groundGBufferProgram_;
    ShaderProgram::Parameters groundGbufView_, groundGbufMaterial_, groundGbufObject_;
    ShaderProgram::Parameter groundGbufViewProj_, groundGbufWorld_;
    SkinningPass skinningPass_;
};
} // namespace Aurora
