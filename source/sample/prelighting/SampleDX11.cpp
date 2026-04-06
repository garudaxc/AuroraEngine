// GaEngine10.cpp : 定义应用程序的入口点。
//
#include "Core/stdheader.h"
#include <tchar.h>
#include "Core/Application.h"
#include "Scene/Camera.h"
#include "Render/Renderer.h"
#include "Render/DeviceWindow.h"
#include "Scene/Controller.h"
#include "Core/CmdSystem.h"
#include "Resource/FileSystem.h"
#include "Render/SimpleRendering.h"
#include "Scene/Mesh.h"
#include "Scene/Transform.h"
#include "Scene/CGeometry.h"
#include "Render/Renderer.h"
#include "Render/HelperDraw.h"
#include "Render/Gui.h"
#include "System/Platform.h"


using namespace Aurora;


void TestRapidjson()
{
    GFileSys->SetRootPath("E:/develop/GaEngine/res", false);
    Aurora::StringBuffer buffer("test.json");

    Document document;
    document.Parse(buffer.Ptr());

    string s = document["hello"].GetString();
    bool b = document["t"].GetBool();


    //Document document;

    //Value s;
    //s = "rapidjson";
    //
    //Value contact(kObjectType);
    //contact.AddMember("name", "Milo", document.GetAllocator());
    //contact.AddMember("married", true, document.GetAllocator());
    //contact.AddMember("value", s, document.GetAllocator());



    //FILE* fp = fopen("e:\\output.json", "wb"); // non-Windows use "w"

    //char writeBuffer[65536];
    //FileWriteStream os(fp, writeBuffer, sizeof(writeBuffer));
    //Writer<FileWriteStream> writer(os);
    //contact.Accept(writer);
    //fclose(fp);

}


class MyApp : public Application, public KeyEventListener, public MouseEventListener
{
public:
    MyApp():Application("MyApp")
    {
        
    }

    ~MyApp() override;
    
    bool		OnInitApp() override;

    void		OnResizeFrameBuffer(int width, int height) override;
    void		OnUpdate(float dt) override;
    void		OnRender() override;

    void	OnKeyEvent(const KeyEvent& event) override;
    void	OnMouseEvent(const MouseEvent& event) override;


    EditorCameraMover m_CamController;
    CameraControllerUE  cameraControl_;

    Camera camera_;

    CScreen*    mMainScreen = nullptr;

    CGeometry* m_gunGeometry = nullptr;
    CGPUGeometryBuffer* m_gunGpuBuffer = nullptr;
    Transform m_gunTransform;
};


MyApp::~MyApp()
{
    delete m_gunGpuBuffer;
    m_gunGpuBuffer = nullptr;
}

bool MyApp::OnInitApp()
{
    mMainScreen = CPlatform::MainScreen;
    
    cameraControl_.ResetOrbitFromLookAt(Vector3f(0.f, -2.0f, 1.0f), Vector3f(0.0f, 0.0f, 0.0f), Vector3f::UNIT_Z);
    camera_.SetLookAt(Vector3f(0.f, -2.0f, 1.0f), Vector3f(0.0f, 0.0f, 0.0f), Vector3f::UNIT_Z);

    camera_.SetFov(Mathf::PI / 4.0f);

    GSimpleRendering.Initialize();
        
    GEventDisPatcher->AddKeyEventListener(this);
    GEventDisPatcher->AddMouseEventListener(this);
        
    GEventDisPatcher->AddKeyEventListener(&cameraControl_);
    GEventDisPatcher->AddMouseEventListener(&cameraControl_);

    m_gunGeometry = GMeshManager.GetMesh("resource:Model/White_GrenadeLauncher.mesh");
    if (m_gunGeometry != nullptr && GRenderDevice != nullptr)
    {
        m_gunGpuBuffer = GRenderDevice->CreateGeometryBuffer(m_gunGeometry, CVertexFactoryPNTT::Instance);
    }
    m_gunTransform.Rotate(Quaternionf(Vector3f::UNIT_X, Mathf::PI));

    return true;
}



void MyApp::OnResizeFrameBuffer(int width, int height)
{
    camera_.SetAspect(width / (float)height);
}


void MyApp::OnUpdate(float dt)
{
    //m_pCamera->SetTransform(m_CamController.GetTransfrom());

    //if (!m_bMultiThread)
    //{
    //	Update();
    //}

    //camera_.Transform_ = m_CamController.Transform_;
    cameraControl_.Tick(dt);
    cameraControl_.ApplyToCamera(camera_);
}

void DrawGrid()
{
    float sideLength = 1.f;
    int32 gridCount = 10;
    Color color = Color::GRAY;

    for (int i = 0; i < gridCount + 1; i++) {
        float step = -sideLength + (2 * sideLength * i) / gridCount;
        Vector3f a0(step, -sideLength, 0.f);
        Vector3f b0(step, sideLength, 0.f);

        // HelperDraw.AddLine(a0, b0, color, 0.f);

        Vector3f a1(-sideLength, step, 0.f);
        Vector3f b1( sideLength, step, 0.f);
        // HelperDraw.AddLine(a1, b1, color, 0.f);
    }
}

bool show_demo_window = true;
Color  clearColor;

void MyApp::OnRender()
{
    if (mMainScreen != nullptr && m_gunGeometry != nullptr && m_gunGpuBuffer != nullptr)
    {
        const RectSize sz = mMainScreen->GetSize();
        const ViewUniforms view = SimpleRendering::MakeViewUniforms(camera_, sz);
        DrawItem gun{m_gunTransform.GetMatrix(), m_gunGeometry, m_gunGpuBuffer};
        GSimpleRendering.Render(view, &gun, 1, true);
    }
    else if (GRenderDevice != nullptr)
    {
        GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
                             Color(0.15f, 0.15f, 0.2f, 1.f));
    }

    // DrawGrid();

    GuiNewFrame();
    // 2. Show a simple window that we create ourselves. We use a Begin/End pair to created a named window.
    {
        static float f = 0.0f;
        static int counter = 0;

        ImGui::Begin("Hello, world!");                          // Create a window called "Hello, world!" and append into it.

        ImGui::Text("This is some useful text.");               // Display some text (you can use a format strings too)
        ImGui::Checkbox("Demo Window", &show_demo_window);      // Edit bools storing our window open/close state

        ImGui::SliderFloat("float", &f, 0.0f, 1.0f);            // Edit 1 float using a slider from 0.0f to 1.0f
        ImGui::ColorEdit3("clear color", clearColor.Ptr()); // Edit 3 floats representing a color

        if (ImGui::Button("Button"))                            // Buttons return true when clicked (most widgets return true when edited/activated)
            counter++;
        ImGui::SameLine();
        ImGui::Text("counter = %d", counter);

        ImGui::Text("Application average %.3f ms/frame (%.1f FPS)", 1000.0f / ImGui::GetIO().Framerate, ImGui::GetIO().Framerate);
        ImGui::End();
    }


}


void MyApp::OnKeyEvent(const KeyEvent& event) 
{
    if (event.Code == KeyEvent::KEYCODE_1) {
        int a = 0;
        a++;
    }
}


void MyApp::OnMouseEvent(const MouseEvent& event)
{
}

void MyCommand(const Arguments& args)
{
    MessageBox(nullptr, args.Args(1), args.Args(2), MB_OK);
}


MyApp app;