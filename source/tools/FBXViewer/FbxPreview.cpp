#include "FbxPreview.h"
#include "FbxPreviewSession.h"

#include "Core/Application.h"
#include "DX11/FrameReadbackDX11.h"
#include "DX11/GuiDX11.h"
#include "Render/Gui.h"
#include "PlatformWin.h"
#include "Scene/Camera.h"
#include "Scene/Input.h"
#include "Shader/Shader.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <iostream>
#include <memory>

namespace FbxViewer
{
namespace
{

using namespace Aurora;
using Microsoft::WRL::ComPtr;

constexpr char PreviewVS[] = R"(
float4x4 ViewProjection;

struct VertexOutput
{
    float4 position : SV_POSITION;
    float3 normal : NORMAL;
};

VertexOutput Main(float4 position : SV_POSITION, float3 normal : NORMAL)
{
    VertexOutput output;
    output.position = mul(position, ViewProjection);
    output.normal = normal;
    return output;
}
)";

constexpr char PreviewPS[] = R"(
float4 Main(float4 position : SV_POSITION, float3 normal : NORMAL) : SV_TARGET
{
    float3 n = normal * rsqrt(max(dot(normal, normal), 1e-12));
    float light = saturate(dot(n, normalize(float3(0.5, -0.7, 1.0))));
    float gray = 0.32 + 0.48 * light;
    return float4(gray, gray, gray, 1.0);
}
)";

class PreviewVertexShader : public BaseShader
{
public:
    ShaderParameterMatrix viewProjection{"ViewProjection", this};
};

HRESULT PickFbxFile(HWND window, std::filesystem::path& path)
{
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE)
        return apartment;
    struct Cleanup
    {
        HRESULT result;
        ~Cleanup() { if (SUCCEEDED(result)) CoUninitialize(); }
    } cleanup{apartment};

    ComPtr<IFileOpenDialog> dialog;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(dialog.GetAddressOf()));
    if (FAILED(hr))
        return hr;
    FILEOPENDIALOGOPTIONS flags{};
    hr = dialog->GetOptions(&flags);
    if (FAILED(hr))
        return hr;
    hr = dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    if (FAILED(hr))
        return hr;
    const COMDLG_FILTERSPEC filter{L"FBX files", L"*.fbx"};
    hr = dialog->SetFileTypes(1, &filter);
    if (FAILED(hr))
        return hr;
    hr = dialog->Show(window);
    if (FAILED(hr))
        return hr;
    ComPtr<IShellItem> item;
    hr = dialog->GetResult(item.GetAddressOf());
    if (FAILED(hr))
        return hr;
    PWSTR filename = nullptr;
    hr = item->GetDisplayName(SIGDN_FILESYSPATH, &filename);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(filename, &CoTaskMemFree);
    if (SUCCEEDED(hr))
        path = owned.get();
    return hr;
}

void LoadInspectorFont()
{
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    const auto count = GetWindowsDirectoryW(nullptr, 0);
    if (!count)
        return;
    std::wstring windows(count, L'\0');
    const auto written = GetWindowsDirectoryW(windows.data(), count);
    if (written == 0 || written >= count)
        return;
    windows.resize(written);
    const auto fonts = std::filesystem::path(windows) / L"Fonts";
    for (const auto* name : {L"msyh.ttc", L"simsun.ttc"})
    {
        const auto path = fonts / name;
        std::error_code error;
        if (std::filesystem::is_regular_file(path, error) &&
            io.Fonts->AddFontFromFileTTF(path.u8string().c_str(), 16.0f, nullptr,
                io.Fonts->GetGlyphRangesChineseSimplifiedCommon()))
            return;
    }
}

const char* NodeName(const SceneNode& node)
{
    return node.name.empty() ? "(unnamed)" : node.name.c_str();
}

void DrawNode(const PreviewModel& model, std::size_t index, std::optional<std::uint32_t>& selection)
{
    const auto& node = model.scene.nodes[index];
    const auto& children = model.children[index];
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (selection == node.id)
        flags |= ImGuiTreeNodeFlags_Selected;
    if (children.empty())
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;

    ImGui::PushID(static_cast<int>(node.id));
    const bool expanded = ImGui::TreeNodeEx("node", flags, "%s", NodeName(node));
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
        selection = node.id;
    if (expanded && !children.empty())
    {
        for (const auto child : children)
            DrawNode(model, child, selection);
        ImGui::TreePop();
    }
    ImGui::PopID();
}

class PreviewApp : public Application, public MouseEventListener, public KeyEventListener
{
public:
    PreviewApp(std::filesystem::path input, bool interactive, bool wireframe, std::optional<Scene> initialScene)
        : Application("FBXViewer"), pendingPath_(std::move(input)), initialScene_(std::move(initialScene)),
          interactive_(interactive), wireframe_(wireframe)
    {
    }

    bool OnInitApp() override
    {
        if (!vertexShader_.InitFromShaderCode(BaseShader::VERTEX_SHADER, "FBXViewer.vs", PreviewVS))
            return false;
        vertexShaderHandle_.reset(vertexShader_.mDeviceHandle);
        if (!vertexShader_.viewProjection.IsBind())
        {
            std::cerr << "error: vertex shader did not bind ViewProjection\n";
            return false;
        }
        pixelShader_.reset(GRenderDevice->CreateGPUShaderObject(
            {BaseShader::PIXEL_SHADER, "FBXViewer.ps", PreviewPS}, nullptr));
        solidState_.reset(GRenderDevice->CreateRasterizerState(true, CullMode::Back, FillMode::Solid, 0, 0, false));
        wireState_.reset(GRenderDevice->CreateRasterizerState(true, CullMode::Back, FillMode::WireFrame, 0, 0, false));
        if (!pixelShader_ || !solidState_ || !wireState_)
            return false;

        if (initialScene_)
        {
            if (!session_.ReplaceModel(pendingPath_, std::move(*initialScene_), error_))
            {
                std::cerr << "error: " << error_ << '\n';
                return false;
            }
            initialScene_.reset();
            pendingPath_.clear();
        }
        if (!interactive_)
            return true;

        window_ = GetHWNDFromScreen(CPlatform::MainScreen);
        if (!EnableDx11Gui(CPlatform::MainScreen))
            return false;
        LoadInspectorFont();
        DragAcceptFiles(window_, TRUE);
        GEventDisPatcher->AddMouseEventListener(this);
        GEventDisPatcher->AddKeyEventListener(this);
        return true;
    }

    bool HandleWindowMessage(HWND, UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message)
        {
        case WM_KEYDOWN:
            if (wParam == 'O' && (GetKeyState(VK_CONTROL) & 0x8000))
            {
                if (!(lParam & (1L << 30)))
                    openDialog_ = true;
                return true;
            }
            break;
        case WM_DROPFILES:
        {
            struct Drop
            {
                HDROP handle;
                ~Drop() { DragFinish(handle); }
            } drop{reinterpret_cast<HDROP>(wParam)};
            if (DragQueryFileW(drop.handle, 0xffffffff, nullptr, 0) != 1)
            {
                error_ = "Drop one FBX file at a time.";
                return true;
            }
            const auto length = DragQueryFileW(drop.handle, 0, nullptr, 0);
            std::wstring file(static_cast<std::size_t>(length) + 1, L'\0');
            const auto copied = DragQueryFileW(drop.handle, 0, file.data(), length + 1);
            if (!copied)
            {
                error_ = "Could not read the dropped path.";
                return true;
            }
            file.resize(copied);
            pendingPath_ = std::move(file);
            return true;
        }
        case WM_LBUTTONDOWN:
            viewportFocused_ = GET_X_LPARAM(lParam) >= SidebarWidth();
            break;
        case WM_CAPTURECHANGED:
        case WM_KILLFOCUS:
            orbiting_ = false;
            break;
        }
        return false;
    }

    void OnUpdate(float) override
    {
        if (std::exchange(openDialog_, false))
        {
            std::filesystem::path selected;
            const auto result = PickFbxFile(window_, selected);
            if (SUCCEEDED(result))
                pendingPath_ = std::move(selected);
            else if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
                error_ = "Could not open the Windows file dialog.";
        }

        if (!pendingPath_.empty())
        {
            const auto path = std::exchange(pendingPath_, {});
            if (!session_.OpenModel(path, error_))
                error_ = path.filename().u8string() + ": " + error_;
            else
            {
                viewportFocused_ = true;
                resetTreeScroll_ = true;
            }
        }
    }

    void OnRender() override
    {
        uint width = 0, height = 0;
        GRenderDevice->GetFrameBufferSize(width, height);
        const int sidebar = interactive_ ? SidebarWidth() : 0;
        if (interactive_)
        {
            GuiNewFrame();
            DrawInspector(sidebar, height);
        }
        GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
                            Color(0.07f, 0.09f, 0.12f, 1.0f));
        const auto* model = session_.Model();
        if (!model || width <= static_cast<uint>(sidebar) || height == 0)
            return;

        GRenderDevice->SetViewport(sidebar, 0, width - sidebar, height);
        const float aspect = static_cast<float>(width - sidebar) / height;
        const auto& orbit = session_.orbit;
        const float fov = camera_.GetFov();
        const float halfFov = (std::min)(fov * 0.5f, std::atan(std::tan(fov * 0.5f) * aspect));
        const float distance = 1.1f * orbit.zoom / std::sin(halfFov);
        const Vector3f eye(distance * std::cos(orbit.elevation) * std::cos(orbit.azimuth),
                           distance * std::cos(orbit.elevation) * std::sin(orbit.azimuth),
                           distance * std::sin(orbit.elevation));
        camera_.SetLookAt(eye, Vector3f::ZERO);
        const auto projection = Matrix4f::PerspectiveFovRH(
            fov, aspect, (std::max)(0.005f, distance - 1.2f), distance + 1.2f);
        vertexShader_.viewProjection = camera_.GetViewMatrix() * projection;
        vertexShader_.CommitShaderParameter();

        GRenderDevice->BindRasterizerState(wireframe_ ? wireState_.get() : solidState_.get());
        vertexShader_.BindShader();
        GRenderDevice->BindPixelShader(pixelShader_.get());
        GRenderDevice->ExecuteOperator(RenderOperator(model->geometry.get(), RenderOperator::PT_TRIANGLELIST,
            0, 0, static_cast<int32>(model->scene.indices.size()), &session_.VertexFactory()));
    }

    void OnMouseEvent(const MouseEvent& event) override
    {
        if (!session_.Model())
            return;

        auto& orbit = session_.orbit;
        if (event.Type == MouseEvent::LButtonDown && event.xPos >= SidebarWidth())
        {
            orbiting_ = true;
            previousMouse_ = {event.xPos, event.yPos};
        }
        else if (event.Type == MouseEvent::LButtonUp)
            orbiting_ = false;
        else if (event.Type == MouseEvent::MouseMove && orbiting_ && (event.Param & MouseEvent::PM_LButton))
        {
            orbit.azimuth -= (event.xPos - previousMouse_.x) * 0.008f;
            orbit.elevation = std::clamp(orbit.elevation + (event.yPos - previousMouse_.y) * 0.008f, -1.5f, 1.5f);
            previousMouse_ = {event.xPos, event.yPos};
        }
        else if (event.Type == MouseEvent::MouseWheel && event.xPos >= SidebarWidth())
            orbit.zoom = std::clamp(orbit.zoom * std::exp(-0.14f * event.zDelta / WHEEL_DELTA), 0.2f, 20.0f);
    }

    void OnKeyEvent(const KeyEvent& event) override
    {
        if (event.Type != KeyEvent::KeyUp || !viewportFocused_ || !session_.Model())
            return;
        if (event.Code == KeyEvent::KEYCODE_TAB)
            wireframe_ = !wireframe_;
        else if (event.Code == KeyEvent::KEYCODE_F)
            session_.orbit.zoom = 1.0f;
    }

    void OnShutdownApp() override
    {
        if (window_)
            DragAcceptFiles(window_, FALSE);
        GEventDisPatcher->RemoveMouseEventListener(this);
        GEventDisPatcher->RemoveKeyEventListener(this);
        session_.Clear();
        wireState_.reset();
        solidState_.reset();
        pixelShader_.reset();
        vertexShaderHandle_.reset();
        vertexShader_.mDeviceHandle = nullptr;
        vertexShader_.mGPUBuffer = nullptr;
    }

private:
    int SidebarWidth() const
    {
        RECT client{};
        GetClientRect(window_, &client);
        return (std::min)(320L, (client.right - client.left) * 2 / 5);
    }

    void DrawInspector(int width, uint height)
    {
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width), static_cast<float>(height)));
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
        if (ImGui::Begin("FBX inspector", nullptr, flags))
        {
            if (ImGui::Button("Open FBX..."))
                openDialog_ = true;
            ImGui::SameLine();
            ImGui::Checkbox("Wireframe", &wireframe_);
            if (!error_.empty())
            {
                ImGui::PushTextWrapPos();
                ImGui::TextColored(ImVec4(1.0f, 0.51f, 0.42f, 1.0f), "%s", error_.c_str());
                ImGui::PopTextWrapPos();
            }
            const auto* model = session_.Model();
            if (model)
                DrawModelInspector(*model);
            else
                ImGui::TextWrapped("Open an FBX file or drop it onto this window.");
        }
        ImGui::End();
    }

    void DrawModelInspector(const PreviewModel& model)
    {
        const auto filename = model.path.filename().u8string();
        ImGui::TextWrapped("%s", filename.c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", model.path.u8string().c_str());
        ImGui::Text("Meshes: %zu   Instances: %zu", model.scene.meshCount, model.scene.meshInstanceCount);
        ImGui::Text("Triangles: %zu", model.scene.indices.size() / 3);
        ImGui::Separator();
        ImGui::TextUnformatted("Nodes");
        ImGui::PushID(&model);
        const float treeHeight = (std::max)(50.0f, ImGui::GetContentRegionAvail().y - 118.0f);
        if (ImGui::BeginChild("nodes", ImVec2(0, treeHeight), true))
        {
            if (std::exchange(resetTreeScroll_, false))
                ImGui::SetScrollY(0);
            for (const auto root : model.roots)
                DrawNode(model, root, session_.selectedNode);
        }
        ImGui::EndChild();
        ImGui::PopID();

        if (session_.selectedNode)
        {
            const auto& node = model.scene.nodes[model.nodeIndices.at(*session_.selectedNode)];
            ImGui::TextWrapped("Node: %s", NodeName(node));
            const char* parentName = node.parent
                ? NodeName(model.scene.nodes[model.nodeIndices.at(*node.parent)]) : "(root)";
            ImGui::TextWrapped("Parent: %s", parentName);
            const char* mesh = !node.meshId ? "(none)" : node.meshName.empty() ? "(unnamed)" : node.meshName.c_str();
            ImGui::TextWrapped("Mesh: %s", mesh);
            ImGui::Text("Triangles: %zu", node.triangleCount);
        }
        else
            ImGui::TextUnformatted("Select a node to view its properties.");
    }

    std::filesystem::path pendingPath_;
    std::optional<Scene> initialScene_;
    const bool interactive_;
    bool wireframe_;
    bool openDialog_ = false;
    bool orbiting_ = false;
    bool viewportFocused_ = true;
    bool resetTreeScroll_ = false;
    std::string error_;
    HWND window_ = nullptr;
    POINT previousMouse_{};
    PreviewSession session_;
    Camera camera_;
    PreviewVertexShader vertexShader_;
    std::unique_ptr<GPUShaderObject> vertexShaderHandle_;
    std::unique_ptr<GPUShaderObject> pixelShader_;
    std::unique_ptr<RenderStateObject> solidState_;
    std::unique_ptr<RenderStateObject> wireState_;
};

HRESULT SavePng(Dx11Frame& image, const std::filesystem::path& output)
{
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE)
        return init;
    struct ComScope
    {
        HRESULT result;
        ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); }
    } com{init};

    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(factory.GetAddressOf()));
    if (FAILED(hr)) return hr;
    ComPtr<IWICStream> stream;
    hr = factory->CreateStream(stream.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = stream->InitializeFromFilename(output.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) return hr;

    ComPtr<IWICBitmapEncoder> encoder;
    hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmapFrameEncode> frame;
    hr = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
    if (FAILED(hr)) return hr;
    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) return hr;
    hr = frame->SetSize(image.width, image.height);
    if (FAILED(hr)) return hr;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&format);
    if (FAILED(hr)) return hr;
    if (format != GUID_WICPixelFormat32bppBGRA) return WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;

    for (std::size_t i = 0; i < image.rgba.size(); i += 4)
        std::swap(image.rgba[i], image.rgba[i + 2]);
    hr = frame->WritePixels(image.height, image.width * 4, static_cast<UINT>(image.rgba.size()), image.rgba.data());
    if (FAILED(hr)) return hr;
    hr = frame->Commit();
    if (FAILED(hr)) return hr;
    return encoder->Commit();
}

} // namespace

int RunPreview(const std::filesystem::path& input, std::optional<Scene> scene)
{
    PreviewApp app(input, true, false, std::move(scene));
    WindowsApplicationOptions options;
    options.title = L"FBXViewer";
    options.handleMessage = [&](HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        return app.HandleWindowMessage(window, message, wParam, lParam);
    };
    if (RunWindowsApplication("", options) == 0)
        return 0;
    std::cerr << "error: DX11 preview failed. See GaEngine.log for backend diagnostics.\n";
    return 4;
}

int RenderPreview(const std::filesystem::path& input, Scene scene, bool wireframe, const std::filesystem::path& output)
{
    PreviewApp app(input, false, wireframe, std::move(scene));
    WindowsApplicationOptions options;
    options.title = L"FBXViewer";
    constexpr int renderFailure = 4;
    constexpr int outputFailure = 5;
    int failure = renderFailure;
    options.width = 1280;
    options.height = 720;
    options.captureFrame = [&]()
    {
        Dx11Frame frame;
        if (!ReadDx11Frame(frame))
        {
            std::cerr << "error: DX11 back buffer readback failed\n";
            return false;
        }
        const HRESULT hr = SavePng(frame, output);
        if (FAILED(hr))
        {
            failure = outputFailure;
            std::cerr << "error: PNG output failed (0x" << std::hex << static_cast<unsigned long>(hr) << ")\n";
            return false;
        }
        return true;
    };

    if (RunWindowsApplication("", options) == 0)
        return 0;
    if (failure == renderFailure)
        std::cerr << "error: DX11 preview failed. See GaEngine.log for backend diagnostics.\n";
    return failure;
}

} // namespace FbxViewer
