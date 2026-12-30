// Minimal Windows host for a packaged static scene. Both interactive and
// capture paths use the same engine resource scheduler and PBR draw code.
#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "PlatformWin.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/Pipeline/SceneDynamicRenderer.h"
#include "Render/Pipeline/SceneRenderer.h"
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

class ScenePlayer final : public Application, private SceneFrameObserver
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
        RendererConfig config;
        config.hiZ = config.terrain = false;
        config.texturePack = root/(std::string("texturegen")+suffix);
        config.effectDirectory = root/"effects";
        Require(renderer_.Initialize(*assets_,scene_,error,config),error);
        auto* baker=renderer_.Dynamic().ResolveSurfaceBaker();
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
        assets_.reset();
    }

    void OnUpdate(float dt) override
    {
        if (options_.Capture()) return;
        renderer_.Update(scene_, dt);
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
            Require(renderer_.Dynamic().Prepare(frame,error),error);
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
        Require(effectStats_.at("warnings") == 0, "Unresolved particle layer: " + effectStats_.dump());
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
                      {"sets",sets},{"vfx",effectStats_},{"resources",renderer_.Dynamic().SurfaceStats()},{"prepare_ms",elapsed}}.dump(2);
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

    void Publish(const ExtractedRenderScene&, const SceneFrameInfo& info, const ScopedSceneCounters&) override
    {
        effectStats_ = info.effectStats;
    }

    void Draw()
    {
        uint32 width=0,height=0;
        GRenderDevice->GetFrameBufferSize(width,height);
        SceneViewRequest request(width,height);
        request.exactGpuStats = options_.Capture();
        if (options_.Capture()) request.observer = this;
        const auto result = renderer_.Render(scene_,request);
        if (result.status == FrameStatus::Skipped && !options_.Capture()) return;
        Require(bool(result),result.stage + ": " + result.error);
    }

    Options options_;
    json effectStats_;
    Scene scene_;
    SceneNode* camera_=nullptr;
    Transform initial_;
    InputState input_;
    std::unique_ptr<IShaderAssetLibrary> assets_;
    SceneRenderer renderer_;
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
