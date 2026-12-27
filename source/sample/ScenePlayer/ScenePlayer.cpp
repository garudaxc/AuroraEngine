// Minimal Windows host for a packaged static scene. Both interactive and
// capture paths use the same engine resource scheduler and PBR draw code.
#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "PlatformWin.h"
#include "Render/DirectionalShadow.h"
#include "Render/FrameReadback.h"
#include "Render/HdrScene.h"
#include "Render/InfiniteGround.h"
#include "Render/PostProcess.h"
#include "Render/RenderVisualization.h"
#include "Render/SceneDynamicRenderer.h"
#include "Render/SceneRenderExtractor.h"
#include "Render/StudioEnvironment.h"
#include "Render/TextureGen/MaterialTextureStatus.h"
#include "Resource/AssetCatalog.h"
#include "Scene/InputState.h"
#include "Shader/ShaderAsset.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <set>

namespace
{
using namespace Aurora;
using nlohmann::json;
namespace fs=std::filesystem;

struct Options
{
    fs::path root=GetExecutableDirectory(),png,report,cache;
    uint32 width=1440,height=900;
    bool Capture() const {return !png.empty() || !report.empty();}
};

void Require(bool ok,const std::string& message)
{
    if (!ok) throw std::runtime_error(message.empty()?"Scene playback failed":message);
}

class ScenePlayer final : public Application
{
public:
    explicit ScenePlayer(const Options& opts):Application("ScenePlayer"),options_(opts) {}
    void OnConfigureStartup() override
    {
        if (std::getenv("GA_TEST_VK_VALIDATION"))
            GetCommandSystem().SetCVarText("r.Vulkan.ValidationLayer","true",CVarSource::Code);
    }

    bool OnInitApp() override
    try
    {
        const auto root=options_.root;
        std::ifstream in(root/"scene-package.json");
        json doc;
        Require(bool(in>>doc),"Cannot open scene-package.json");
        const bool vk=GActiveRendererType==RendererType::Vulkan;
        Require(doc.at("schema")=="aurora.scene-package/1" && doc.at("backend")== (vk?"vulkan":"dx11"),
                "Package does not match the player backend");
        std::string error;
        if (fs::exists(root/"library"))
            Require(AssetCatalog::Global().MountLibrary(root/"library",error),error);
        Require(scene_.LoadFromFile((root/"scene.json").u8string(),error),error);
        auto frame=ExtractRenderScene(scene_,Aspect(),{false});
        Require(frame.hasCamera && frame.hasPrimaryLight && frame.postProcess && frame.environment,
                "Expected a camera, directional light, environment and post processing");
        Require(frame.terrains.empty() && frame.externalModels.empty(),"Expected a static scene package");
        const auto suffix=vk?".vulkan.shaderpack":".shaderpack";
        assets_=OpenShaderAssets({},root/(std::string("fbxviewer")+suffix),error);
        Require(bool(assets_),error);
        auto settings=frame.environment->settings_;
        settings.sunDirection=frame.primaryLight.directionToLight;
        settings.sunDirection.Normalize();
        Require(environment_.Create(settings,error),error);
        Require(hdr_.Create(*assets_,environment_.Radiance(),error),error);
        Require(ground_.Create(*assets_,environment_,error),error);
        Require(post_.Create(*assets_,error),error);
        caster_=assets_->Load(DirectionalShadowPass::CasterShaderId,error);
        instances_=assets_->Load(DirectionalShadowPass::InstancedCasterShaderId,error);
        Require(caster_ && instances_,error);
        Require(renderer_.Initialize(*assets_,error),error);
        renderer_.SetTexturePackPath(root/(std::string("texturegen")+suffix));
        auto* baker=renderer_.ResolveSurfaceBaker();
        Require(baker!=nullptr,"Unavailable texture generator");
        auto budget=baker->Settings();
        if (doc.at("prebaked").size()) budget.storage.library=root/"surfaces";
        budget.storage.cache=options_.cache;
        baker->Configure(budget,false,false);
        auto* camera=scene_.FindByPath("/MainCamera");
        Require(camera && camera->Id()==frame.camera.nodeId,"Expected a primary /MainCamera");
        camera_=camera;
        initial_=camera_->WorldTransform();
        if (!options_.Capture()) input_.Attach(GEventDisPatcher);
        return true;
    }
    catch (const std::exception& e) {return Fail(e.what());}

    void OnShutdownApp() override
    {
        input_.Detach();
        renderer_.Reset();
        shadow_.Reset();
        post_.Reset();
        ground_.Reset();
        hdr_.Reset();
        environment_.Reset();
        caster_.reset();
        instances_.reset();
        assets_.reset();
    }

    void OnUpdate(float dt) override
    {
        if (options_.Capture()) return;
        if (input_.WasKeyPressed(KeyEvent::KEYCODE_ESCAPE)) PostQuitMessage(0);
        if (input_.WasKeyPressed(KeyEvent::KEYCODE_R)) camera_->SetWorldTransform(initial_);
        auto forward=camera_->WorldForward();
        const auto right=camera_->WorldRight();
        if (input_.IsMouseButtonDown(InputState::MouseButton::Right))
        {
            const float yaw=std::atan2(forward.y,forward.x)-input_.MoveDeltaX()*.004f;
            const float pitch=std::clamp(std::asin(std::clamp(forward.z,-1.f,1.f))-input_.MoveDeltaY()*.004f,-1.55f,1.55f);
            forward={std::cos(yaw)*std::cos(pitch),std::sin(yaw)*std::cos(pitch),std::sin(pitch)};
            camera_->LookAt(camera_->WorldPosition()+forward);
        }
        const auto move=forward*float(input_.IsKeyDown(KeyEvent::KEYCODE_W)-input_.IsKeyDown(KeyEvent::KEYCODE_S))+
            right*float(input_.IsKeyDown(KeyEvent::KEYCODE_D)-input_.IsKeyDown(KeyEvent::KEYCODE_A))+
            Vector3f::UNIT_Z*float(input_.IsKeyDown(KeyEvent::KEYCODE_E)-input_.IsKeyDown(KeyEvent::KEYCODE_Q));
        if (move.LengthSQ()>0)
            camera_->SetWorldPosition(camera_->WorldPosition()+move*std::clamp(dt,0.f,.1f)*
                (input_.IsKeyDown(KeyEvent::KEYCODE_SHIFT)?16.f:3.f));
        input_.BeginNextFrame();
    }

    void OnRender() override
    {
        if (options_.Capture()) return;
        try {Draw();}
        catch (const std::exception& e) {Fail(e.what()); PostQuitMessage(EXIT_FAILURE);}
    }

    bool Capture()
    try
    {
        using Clock=std::chrono::steady_clock;
        const auto start=Clock::now();
        std::string error;
        size_t frames=0;
        bool ready=false;
        json sets;
        while (!ready)
        {
            Require(++frames<=4096 && Clock::now()-start<std::chrono::seconds(120),"Material preparation timed out");
            auto frame=ExtractRenderScene(scene_,Aspect(),{false});
            Require(renderer_.Prepare(frame,error),error);
            ready=true;
            sets=json::object();
            for (const auto& draw:frame.dynamicModels)
            {
                Require(draw.meshReady,"Missing model: "+draw.node->Path());
                if (!draw.textureStatus) continue;
                Require(draw.textureStatus->firstError.empty(),draw.textureStatus->firstError);
                for (const auto& slot:draw.textureStatus->slots)
                {
                    if (!slot.contains("surface")) continue;
                    const auto& surface=slot.at("surface");
                    if (surface.at("quality")!="target") ready=false;
                    sets[surface.at("target").get<std::string>()]=surface;
                }
            }
            Require(GRenderDevice->FinishFrame(),"Frame submission failed");
        }
        const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        Draw();
        Require(GRenderDevice->FinishFrame(),"Final frame submission failed");
        if (!options_.png.empty())
        {
            FramePixels pixels;
            Require(ReadRenderFrame(pixels),"Cannot read the rendered frame");
            Require(SaveFramePixelsPng(pixels,options_.png,error),error);
        }
        if (!options_.report.empty())
        {
            std::ofstream out(options_.report);
            out<<json{{"agent_enabled",bool(GA_ENABLE_AGENT_RUNTIME)},{"ready",true},{"frames",frames},
                      {"sets",sets},{"resources",renderer_.SurfaceStats()},{"prepare_ms",elapsed}}.dump(2);
            out.close();
            Require(bool(out),"Cannot write the preparation report");
        }
        return true;
    }
    catch (const std::exception& e) {return Fail(e.what());}

private:
    bool Fail(const std::string& message)
    {
        std::cerr<<message<<'\n';
        if (GLog) GLog->Error("ScenePlayer: %s",message.c_str());
        if (!options_.report.empty())
            std::ofstream(options_.report)<<json{{"ready",false},{"error",message}}.dump(2);
        return false;
    }
    float Aspect() const
    {
        uint32 width=0,height=0;
        GRenderDevice->GetFrameBufferSize(width,height);
        return float(width)/float((std::max)(1u,height));
    }

    void Draw()
    {
        std::string error;
        uint32 width=0,height=0;
        auto& device=*GRenderDevice;
        device.GetFrameBufferSize(width,height);
        if (!width || !height) return;
        auto frame=ExtractRenderScene(scene_,Aspect());
        Require(renderer_.Prepare(frame,error),error);
        const auto& cam=frame.camera;
        const auto& sun=frame.primaryLight;
        const auto& pp=*frame.postProcess;
        const auto& env=*frame.environment;
        using Pass=GpuDrivenScene::CullPassKind;
        const bool gpu=renderer_.HasGpuDrivenBatches();
        auto cull=[&](Pass pass,const Matrix4f& vp){
            return renderer_.ExecuteGpuCulling(pass,vp,cam.eye,cam.fovRadians,cam.nearPlane,nullptr,0,0,0,false,error);
        };

        DirectionalShadowFrame shadows;
        if (pp.shadowMode_==SceneShadowMode::ShadowMap && frame.primaryLightCastsShadow)
        {
            const auto bounds=frame.DirectionalShadowBounds();
            const auto offscreen=ExtractShadowOnlyModels(scene_,bounds,frame);
            auto casters=renderer_.CollectShadowCasters(frame,&offscreen);
            const bool indirect=gpu && renderer_.GpuDriven().HasShadowBatches();
            if (indirect || !casters.empty())
            {
                shadows=shadow_.Render(caster_,bounds,sun.directionToLight,casters.data(),casters.size(),error,
                    frame.shadowTexelSnapping,instances_,
                    [&](const Matrix4f& vp){return !indirect || renderer_.DrawGpuShadowCasters(vp,error);},
                    [&](const Matrix4f& vp){return !indirect || cull(Pass::ShadowPass,vp);});
                Require(bool(shadows),error);
                shadows.normalBias=frame.shadowNormalBias;
                shadows.depthBias=frame.shadowDepthBias;
            }
        }
        if (gpu) Require(cull(Pass::MainView,cam.viewProj),error);
        device.SetViewport(0,0,width,height);
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER|IRenderDevice::CLEAR_DEPTH_BUFFER,Color::BLACK);
        bool ok=true;
        auto draw=[&]{
            const bool drawn=hdr_.Draw(width,height,env.showSky_?&cam.clipToSky:nullptr,pp.exposureEv_,pp.bloom_,
                RenderVisualizationMode::Lit,[&] {
                    device.SetRasterizerState({true,CullMode::Back,FillMode::Solid});
                    if (env.infiniteGroundEnabled_)
                        ok=ground_.Draw(env.ground_,cam.viewProj,cam.eye,sun.directionToLight,sun.color,sun.intensity,
                                        shadows,env.fog_,error);
                    if (ok) ok=renderer_.DrawOpaque(frame,environment_,&shadows,&env.fog_,RenderVisualizationMode::Lit,error);
                },error);
            ok=ok && drawn;
        };
        if (!pp.fxaaEnabled_ || !post_.TryDrawFxaa(width,height,{0,0,width,height},Color::BLACK,draw,error))
            draw();
        Require(ok,error);
    }

    Options options_;
    Scene scene_;
    SceneNode* camera_=nullptr;
    Transform initial_;
    InputState input_;
    SceneDynamicRenderer renderer_;
    StudioEnvironment environment_;
    HdrScene hdr_;
    InfiniteGroundPass ground_;
    PostProcess post_;
    DirectionalShadowPass shadow_;
    std::unique_ptr<IShaderAssetLibrary> assets_;
    std::shared_ptr<const ShaderAsset> caster_,instances_;
};
} // namespace

int wmain(int argc,wchar_t** argv)
try
{
    Options options;
    for (int i=1;i<argc;++i)
    {
        std::wstring key=argv[i];
        Require(++i<argc,"Expected a value for the option");
        const std::wstring value=argv[i];
        if (key==L"--png") options.png=fs::absolute(value);
        else if (key==L"--report") options.report=fs::absolute(value);
        else if (key==L"--surface-cache") options.cache=fs::absolute(value);
        else if (key==L"--width" || key==L"--height")
        {
            unsigned n=std::stoul(value);
            Require(n>=64 && n<=4096,"Invalid window size");
            (key==L"--width"?options.width:options.height)=n;
        }
        else throw std::invalid_argument("Expected --png, --report, --width, --height or --surface-cache");
    }
    ScenePlayer player(options);
    WindowsApplicationOptions window;
    window.title=L"Aurora  |  Scene Player";
    window.width=options.width;
    window.height=options.height;
    window.rendererOverride=IRenderDevice::GetDefaultType();
    window.headless=options.Capture();
    if (options.Capture()) window.captureFrame=[&]{return player.Capture();};
    return RunWindowsApplication("",window);
}
catch (const std::exception& e)
{
    std::cerr<<e.what()<<'\n';
    return EXIT_FAILURE;
}
