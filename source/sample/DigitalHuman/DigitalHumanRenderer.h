#pragma once

#include "DigitalHumanComponents.h"
#include "DigitalHumanModel.h"
#include "Render/DirectionalShadow.h"
#include "Render/HdrScene.h"
#include "Render/LightRig.h"
#include "Render/PostProcess.h"
#include "Render/SceneDynamicRenderer.h"
#include "Render/SceneRenderExtractor.h"
#include "Render/SkinSssLut.h"
#include "Render/StudioEnvironment.h"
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
        const std::filesystem::path& hdrPath, std::string& error);
    void Reset();

    bool RebuildEnvironment(Aurora::SceneEnvironmentMode mode,
        const std::filesystem::path& hdrPath, std::string& error);
    bool RenderFrame(unsigned width, unsigned height,
        const DigitalHumanModel& model,
        const DigitalHumanMaterialComponent& matParams,
        Aurora::ExtractedRenderScene& extracted,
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
            const Aurora::AnalyticLight& keyLight, const Aurora::LightRig& rig,
            const Aurora::Matrix4f& worldMat = Aurora::Matrix4f::IDENTITY,
            const Aurora::Matrix4f& normalMat = Aurora::Matrix4f::IDENTITY);
    };

    std::shared_ptr<Aurora::IShaderAssetLibrary> assets_;
    std::shared_ptr<const Aurora::ShaderAsset> shadowCasterShader_;
    std::shared_ptr<const Aurora::ShaderAsset> instancedShadowCasterShader_;

    Aurora::StudioEnvironment environment_;
    Aurora::SkinSssLut skinSssLut_;
    Aurora::DirectionalShadowPass shadowPass_;
    Aurora::HdrScene hdrScene_;
    Aurora::PostProcess postProcess_;
    Aurora::SceneDynamicRenderer dynamicRenderer_;

    PassShader skinShader_;
    PassShader teethShader_;
    PassShader eyeInnerShader_;
    PassShader eyeCorneaShader_;
    PassShader eyeWetnessShader_;
    PassShader hairCoreShader_;
    PassShader hairFringeShader_;

    Aurora::SceneEnvironmentMode currentEnvMode_ = Aurora::SceneEnvironmentMode::Hdri;
    std::filesystem::path currentHdrPath_;
};

} // namespace DigitalHuman
