#pragma once

#include "DigitalHumanComponents.h"
#include "DigitalHumanModel.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/Lighting/LightRig.h"
#include "Render/Pipeline/SceneRenderer.h"
#include "Render/Characters/SkinSssLut.h"
#include "Render/Environment/StudioEnvironment.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"

#include <filesystem>
#include <memory>
#include <string>

namespace DigitalHuman
{

class DigitalHumanRenderer
{
public:
    DigitalHumanRenderer();
    ~DigitalHumanRenderer();

    bool Initialize(std::shared_ptr<Aurora::IShaderAssetLibrary> assets,
        Aurora::Scene& scene, std::string& error, bool enableHeadRig = false);
    // Pose in portrait space, including the pivot. The studio node stays fixed.
    void SetHeadTransform(const Aurora::Matrix4f& world) { headTransform_ = world; }
    void Reset();
    Aurora::SceneRenderer& Renderer() { return renderer_; }

    bool RenderFrame(Aurora::Scene& scene, const Aurora::SceneViewRequest& view,
        const DigitalHumanModel& model,
        const DigitalHumanMaterialComponent& matParams,
        std::string& error);

private:
    struct PassShader
    {
        Aurora::ShaderProgram program;
        Aurora::ShaderProgram::Parameters view;
        Aurora::ShaderProgram::Parameters material;
        Aurora::ShaderProgram::Parameters object;
        Aurora::DirectionalShadowReceiver shadow;

        Aurora::ShaderProgram::Parameter viewProj;
        Aurora::ShaderProgram::Parameter lightDir;
        Aurora::ShaderProgram::Parameter lightIntensity;
        Aurora::ShaderProgram::Parameter lightColor;
        Aurora::ShaderProgram::Parameter camPos;
        Aurora::ShaderProgram::Parameter world;
        Aurora::ShaderProgram::Parameter normalTransform;

        bool Load(Aurora::IShaderAssetLibrary& assets, const char* id, std::string& error);
        void Reset()
        {
            program = Aurora::ShaderProgram{};
            view = {};
            material = {};
            object = {};
            shadow = {};
            viewProj = {};
            lightDir = {};
            lightIntensity = {};
            lightColor = {};
            camPos = {};
            world = {};
            normalTransform = {};
        }
        void BindCommonView(const Aurora::Matrix4f& vp, const Aurora::Vector3f& cam,
            const Aurora::AnalyticLight& keyLight,
            const Aurora::Matrix4f& worldMat = Aurora::Matrix4f::IDENTITY,
            const Aurora::Matrix4f& normalMat = Aurora::Matrix4f::IDENTITY);
    };

    std::shared_ptr<Aurora::IShaderAssetLibrary> assets_;
    Aurora::SceneRenderer renderer_;
    Aurora::SkinSssLut skinSssLut_;

    Aurora::Matrix4f headTransform_ = Aurora::Matrix4f::IDENTITY;
    Aurora::NodeId costumeNode_ = Aurora::InvalidNodeId;
    std::unique_ptr<PortraitCostume> costume_;
    PassShader costumeShader_;

    PassShader skinShader_;
    PassShader teethShader_;
    PassShader eyeInnerShader_;
    PassShader eyeCorneaShader_;
    PassShader eyeWetnessShader_;
    PassShader hairCoreShader_;
    PassShader hairFringeShader_;
};

} // namespace DigitalHuman
