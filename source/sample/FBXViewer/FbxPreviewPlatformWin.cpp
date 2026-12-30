#include "FbxPreview.h"
#include "Render/RHI/FrameReadback.h"
#include "System/Platform.h"

namespace FbxViewer
{

std::filesystem::path ExecutableDirectory()
{
    return Aurora::GetExecutableDirectory();
}

bool SavePreviewPng(Aurora::FramePixels& image, const std::filesystem::path& output, std::string& error)
{
    return Aurora::SaveFramePixelsPng(image, output, error);
}

} // namespace FbxViewer
