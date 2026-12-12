#include "FbxPreview.h"
#include "Render/FrameReadback.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <iomanip>
#include <sstream>
#include <utility>

namespace FbxViewer
{
namespace
{
using Microsoft::WRL::ComPtr;

std::string FormatHr(HRESULT hr)
{
    std::ostringstream ss;
    ss << "0x" << std::hex << static_cast<unsigned long>(hr);
    return ss.str();
}
} // namespace

std::filesystem::path ExecutableDirectory()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;)
    {
        const auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!size)
            return {};
        if (size < path.size())
        {
            path.resize(size);
            return std::filesystem::path(path).parent_path();
        }
        path.resize(path.size() * 2);
    }
}

bool SavePreviewPng(Aurora::FramePixels& image, const std::filesystem::path& output, std::string& error)
{
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE)
    {
        error = FormatHr(init);
        return false;
    }
    struct ComScope
    {
        HRESULT result;
        ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); }
    } com{init};

    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(factory.GetAddressOf()));
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    ComPtr<IWICStream> stream;
    hr = factory->CreateStream(stream.GetAddressOf());
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    hr = stream->InitializeFromFilename(output.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) { error = FormatHr(hr); return false; }

    ComPtr<IWICBitmapEncoder> encoder;
    hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    ComPtr<IWICBitmapFrameEncode> frame;
    hr = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    hr = frame->SetSize(image.width, image.height);
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&format);
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    if (format != GUID_WICPixelFormat32bppBGRA)
    {
        error = FormatHr(WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT);
        return false;
    }

    for (std::size_t i = 0; i < image.rgba.size(); i += 4)
        std::swap(image.rgba[i], image.rgba[i + 2]);
    hr = frame->WritePixels(image.height, image.width * 4, static_cast<UINT>(image.rgba.size()), image.rgba.data());
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    hr = frame->Commit();
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    hr = encoder->Commit();
    if (FAILED(hr)) { error = FormatHr(hr); return false; }
    return true;
}

} // namespace FbxViewer
