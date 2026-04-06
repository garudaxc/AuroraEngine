#include "Core/stdheader.h"
#include <tchar.h>
#include <shellapi.h>
#include <time.h>
#include <sstream>
#include "Core/Application.h"
#include "Scene/Camera.h"
#include "Render/Renderer.h"
#include "System/Util.h"
#include "Render/DeviceWindow.h"
#include "Scene/Controller.h"
#include "System/Platform.h"
#include "Core/CmdSystem.h"
#include "Resource/FileSystem.h"
#include "Render/SimpleRendering.h"
#include "Scene/Mesh.h"
#include "Scene/Transform.h"
#include "Scene/CGeometry.h"
#include "Render/Renderer.h"
#include "Render/HelperDraw.h"
#include "Render/Gui.h"



using namespace Aurora;


class MyApp : public Application, public KeyEventListener, public MouseEventListener
{
public:
	~MyApp() override;

	virtual bool		OnInitApp();
	virtual bool		OnCreateDevice(const RectSize& mainView);
	virtual void		OnDestroyDevice();

	virtual void		OnResizeFrameBuffer(int width, int height);
	virtual void		OnUpdate(float dt);
	virtual void		OnRender();

	virtual void	OnKeyEvent(const KeyEvent& event);
	virtual void	OnMouseEvent(const MouseEvent& event);


	EditorCameraMover m_CamController;
	CameraControllerUE  cameraControl_;
	Camera camera_;
	RectSize mainView_;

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
	return true;
}


bool MyApp::OnCreateDevice(const RectSize& mainView)
{
	cameraControl_.ResetOrbitFromLookAt(Vector3f(0.f, -2.0f, 1.0f), Vector3f(0.0f, 0.0f, 0.0f), Vector3f::UNIT_Z);
	camera_.SetLookAt(Vector3f(0.f, -2.0f, 1.0f), Vector3f(0.0f, 0.0f, 0.0f), Vector3f::UNIT_Z);
	camera_.SetFov(Mathf::PI / 4.0f);
	mainView_ = mainView;
	GSimpleRendering.Initialize();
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

		HelperDraw.AddLine(a0, b0, color, 0.f);

		Vector3f a1(-sideLength, step, 0.f);
		Vector3f b1(sideLength, step, 0.f);
		HelperDraw.AddLine(a1, b1, color, 0.f);
	}
}

bool show_demo_window = true;
Color  clearColor;

void MyApp::OnRender()
{
	if (m_gunGeometry != nullptr && m_gunGpuBuffer != nullptr)
	{
		const ViewUniforms view = SimpleRendering::MakeViewUniforms(camera_, mainView_);
		DrawItem gun{m_gunTransform.GetMatrix(), m_gunGeometry, m_gunGpuBuffer};
		GSimpleRendering.Render(view, &gun, 1, true);
	}
	else if (GRenderDevice != nullptr)
	{
		GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
		                     Color(0.15f, 0.15f, 0.2f, 1.f));
	}
	DrawGrid();
	GRenderDevice->Present();
}

void MyApp::OnDestroyDevice()
{
}


void MyApp::OnKeyEvent(const KeyEvent& event)
{
}


void MyApp::OnMouseEvent(const MouseEvent& event)
{
}



int WINAPI _tWinMain(HINSTANCE hInstance,
	HINSTANCE hPrevInstance,
	LPTSTR    lpCmdLine,
	int       nCmdShow)
{
	MyApp app;

	if (!app.Create(L"app", 1200, 800))
		return 1;

	app.Run();

	return 0;
}



