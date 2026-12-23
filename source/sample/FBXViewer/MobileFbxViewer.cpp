#include "MobileFbxViewer.h"

#include "GuiTouch.h"
#include "Core/AgentServer.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/FrameReadback.h"
#include "Render/Gui.h"
#include "Render/Renderer.h"
#include "System/Platform.h"
#include "imgui.h"
#include "imgui/imgui_internal.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <optional>
#include <string_view>

namespace FbxViewer
{
using namespace Aurora;
using nlohmann::json;

namespace
{

std::string TrimCopy(std::string_view text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
        return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(first, last - first + 1));
}

std::string ToLowerAscii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

const char* WireframeModeToString(WireframeMode mode)
{
    switch (mode)
    {
    case WireframeMode::Overlay: return "overlay";
    case WireframeMode::Only: return "only";
    case WireframeMode::Off:
    default: return "off";
    }
}

const char* SurfaceModeToString(SurfaceMode mode)
{
    switch (mode)
    {
    case SurfaceMode::Solid: return "solid";
    case SurfaceMode::Checker: return "checker";
    case SurfaceMode::VertexColor: return "vertex-color";
    case SurfaceMode::Material:
    default: return "material";
    }
}

std::optional<WireframeMode> ParseWireframeMode(const std::string& raw)
{
    const std::string mode = ToLowerAscii(TrimCopy(raw));
    if (mode == "off") return WireframeMode::Off;
    if (mode == "overlay") return WireframeMode::Overlay;
    if (mode == "only") return WireframeMode::Only;
    return std::nullopt;
}

std::optional<SurfaceMode> ParseSurfaceMode(const std::string& raw)
{
    const std::string mode = ToLowerAscii(TrimCopy(raw));
    if (mode == "material") return SurfaceMode::Material;
    if (mode == "solid") return SurfaceMode::Solid;
    if (mode == "checker") return SurfaceMode::Checker;
    if (mode == "vertex-color") return SurfaceMode::VertexColor;
    return std::nullopt;
}

std::optional<PreviewAxis> ParsePreviewAxis(const std::string& raw)
{
    const std::string axisName = ToLowerAscii(TrimCopy(raw));
    constexpr std::pair<const char*, PreviewAxis> kAxes[] = {
        {"front", PreviewAxis::Front},
        {"back", PreviewAxis::Back},
        {"top", PreviewAxis::Top},
        {"bottom", PreviewAxis::Bottom},
        {"left", PreviewAxis::Left},
        {"right", PreviewAxis::Right},
    };
    for (const auto& [name, axis] : kAxes)
    {
        if (axisName == name)
            return axis;
    }
    return std::nullopt;
}

std::optional<bool> ParseBoolToken(const json& val, bool currentValue)
{
    if (val.is_boolean())
        return val.get<bool>();
    if (val.is_string())
    {
        const std::string v = ToLowerAscii(TrimCopy(val.get_ref<const std::string&>()));
        if (v == "true" || v == "1" || v == "yes")
            return true;
        if (v == "false" || v == "0" || v == "no")
            return false;
        if (v == "toggle")
            return !currentValue;
    }
    return std::nullopt;
}

std::filesystem::path ResolveMobileModelPath(const std::string& requested)
{
    std::filesystem::path resolved = std::filesystem::u8path(requested);
    if (resolved.is_relative() && GPlatform != nullptr)
    {
        const std::filesystem::path internalRoot = std::filesystem::path(GPlatform->GetInternalDataPath());
        const std::filesystem::path candidateDirect = internalRoot / resolved;
        const std::filesystem::path candidateSample = internalRoot / "sample" / resolved;
        std::error_code ec;
        if (std::filesystem::exists(candidateDirect, ec))
            resolved = candidateDirect;
        else if (std::filesystem::exists(candidateSample, ec))
            resolved = candidateSample;
        else
            resolved = candidateDirect;
    }
    return resolved;
}

constexpr const char* kRegisteredCommands[] = {
    "fbxviewer.get_state",
    "fbxviewer.open_model",
    "fbxviewer.open_sample",
    "fbxviewer.set_wireframe",
    "fbxviewer.set_surface",
    "fbxviewer.set_sidebar",
    "fbxviewer.align_view",
    "fbxviewer.fit_view",
};

constexpr const char* kRegisteredAliases[] = {
    "get_state",
    "open_model",
    "open_sample",
    "set_wireframe",
    "set_surface",
    "set_sidebar",
    "align_view",
    "fit_view",
};

} // namespace

void MobileFbxViewer::SetOpenFilePickerCallback(std::function<void()> callback)
{
    openPickerCallback_ = std::move(callback);
}

void MobileFbxViewer::PrepareSampleAssets(const SampleCopy& copy)
{
    RegisterPreviewCVars();
    if (copy)
        sampleCopy_ = copy;

    if (samplesPrepared_)
        return;
    if (!sampleCopy_)
        return;

    sampleModels_.clear();
    const std::filesystem::path root = std::filesystem::path(GPlatform->GetInternalDataPath()) / "sample";

    struct SampleDef
    {
        const char* label;
        const char* assetRel;
        const char* localRel;
    };
    constexpr SampleDef kSamples[] = {
        {"Material UV", "sample/material-uv.fbx", "material-uv.fbx"},
        {"Animated Model", "sample/animation/model.fbx", "animation/model.fbx"},
        {"Cube", "sample/cube.fbx", "cube.fbx"},
        {"Vertex Attributes", "sample/vertex-attributes.fbx", "vertex-attributes.fbx"},
    };

    // Sync companion animation file next to animation/model.fbx so clip scanning picks it up.
    sampleCopy_("sample/animation/motions.fbx", root / "animation/motions.fbx");

    for (const auto& sample : kSamples)
    {
        const auto localPath = root / sample.localRel;
        if (sampleCopy_(sample.assetRel, localPath))
        {
            sampleModels_.emplace_back(sample.label, localPath);
        }
    }

    if (currentModelPath_.empty() && !sampleModels_.empty())
    {
        currentModelPath_ = sampleModels_.front().second;
    }
    samplesPrepared_ = true;
}

void MobileFbxViewer::RequestOpenModel(const std::string& path)
{
    if (path.empty())
        return;
    std::lock_guard<std::mutex> lock(pendingMutex_);
    pendingOpenPath_ = path;
}

bool MobileFbxViewer::OnSurfaceCreated(CScreen* screen, float density)
{
    density_ = density;
    if (!IRenderDevice::CreateDevice(RendererType::Vulkan, screen))
    {
        if (GLog)
            GLog->Error("MobileFbxViewer: CreateDevice(Vulkan) failed");
        return false;
    }

    if (!EnableGui(screen))
    {
        if (GLog)
            GLog->Error("MobileFbxViewer: EnableGui failed");
        GRenderDevice->Shutdown();
        GRenderDevice = nullptr;
        return false;
    }
    ImGui::GetIO().IniFilename = nullptr;

    PreviewShaders shaders;
    shaders.sourceRoot = "fbxviewer.vulkan";

    std::string error;
    if (!controller_.Initialize(true, savedStyle_, std::move(shaders), {}, {}, error))
    {
        if (GLog)
            GLog->Error("MobileFbxViewer: PreviewController::Initialize failed: %s", error.c_str());
        GuiCleanup();
        GRenderDevice->Shutdown();
        GRenderDevice = nullptr;
        return false;
    }

    auto& uiState = controller_.UiState();
    uiState.canOpenFile = static_cast<bool>(openPickerCallback_);
    uiState.collapsibleSidebar = true;
    uiState.sidebarCollapsed = sidebarCollapsed_;
    uiState.sampleModels = sampleModels_;

    if (!currentModelPath_.empty())
    {
        controller_.OpenModelNow(currentModelPath_);
        if (hasSavedCamera_)
        {
            controller_.Session().orbit = savedOrbit_;
            controller_.Session().modelRotation = savedRotation_;
        }
    }

    if (GEventDisPatcher != nullptr)
    {
        GEventDisPatcher->AddTouchEventListener(this);
    }

    initialized_ = true;
    if (GLog)
        GLog->Info("MobileFbxViewer: Vulkan FBXViewer ready (%dx%d)",
                   screen->GetSize().Width, screen->GetSize().Height);
    return true;
}

void MobileFbxViewer::OnSurfaceChanged(int width, int height)
{
    if (GRenderDevice != nullptr && width > 0 && height > 0)
    {
        GRenderDevice->ResizeFrameBuffer(static_cast<uint>(width), static_cast<uint>(height));
    }
}

void MobileFbxViewer::OnSurfaceDestroyed()
{
    if (GEventDisPatcher != nullptr)
    {
        GEventDisPatcher->RemoveTouchEventListener(this);
    }
    ResetTouch();

    if (initialized_)
    {
        if (const auto* model = controller_.Session().Model())
        {
            currentModelPath_ = model->path;
            savedOrbit_ = controller_.Session().orbit;
            savedRotation_ = controller_.Session().modelRotation;
            hasSavedCamera_ = true;
        }
        savedStyle_ = controller_.Style();
        sidebarCollapsed_ = controller_.UiState().sidebarCollapsed;
        initialized_ = false;
    }

    if (GRenderDevice != nullptr)
    {
        GRenderDevice->PrepareForShutdown();
    }
    controller_.Shutdown();
    GuiCleanup();
    if (GRenderDevice != nullptr)
    {
        GRenderDevice->Shutdown();
        GRenderDevice = nullptr;
    }
}

void MobileFbxViewer::OnFrame(float dt)
{
    if (!initialized_ || GRenderDevice == nullptr)
        return;

    {
        std::string nextPath;
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            if (!pendingOpenPath_.empty())
            {
                nextPath.swap(pendingOpenPath_);
            }
        }
        if (!nextPath.empty())
        {
            controller_.QueueOpenModel(std::filesystem::u8path(nextPath));
            hasSavedCamera_ = false;
        }
    }

    Profiler& profiler = Profiler::Get();
    profiler.BeginFrame();
    {
        GA_PROFILE_SCOPE_CAT("Frame", ProfileCategory::Frame);
        {
            GA_PROFILE_SCOPE_CAT("App::OnUpdate", ProfileCategory::Update);
            controller_.Update(dt);
        }

        uint width = 0, height = 0;
        GRenderDevice->GetFrameBufferSize(width, height);
        if (width == 0 || height == 0)
        {
            profiler.EndFrame();
            return;
        }

        PreviewUiActions actions;
        {
            GA_PROFILE_SCOPE_CAT("App::OnRender", ProfileCategory::Render);
            actions = controller_.Render(width, height, density_);
        }
        if (actions.openDialog && openPickerCallback_)
        {
            openPickerCallback_();
        }

        {
            GA_PROFILE_SCOPE_CAT("GuiRender", ProfileCategory::UI);
            GuiRender();
        }
        {
            GA_PROFILE_SCOPE_CAT("Present", ProfileCategory::Present);
            GRenderDevice->Present();
        }
    }
    const PresentationStats ps = GRenderDevice->GetPresentationStats();
    profiler.SetPresentationStats(ps.queued, ps.skipped);
    profiler.EndFrame();
}

bool MobileFbxViewer::CaptureFrame(FramePixels& outPixels, bool includeUi, std::string& error)
{
    if (!initialized_ || GRenderDevice == nullptr)
    {
        error = "Renderer is not initialized.";
        return false;
    }

    uint width = 0, height = 0;
    GRenderDevice->GetFrameBufferSize(width, height);
    if (width == 0 || height == 0)
    {
        error = "Framebuffer size is zero.";
        return false;
    }

    Profiler& profiler = Profiler::Get();
    profiler.BeginFrame();
    bool captured = false;
    {
        GA_PROFILE_SCOPE_CAT("Frame", ProfileCategory::Frame);
        {
            GA_PROFILE_SCOPE_CAT("App::OnRender", ProfileCategory::Render);
            controller_.Render(width, height, density_);
        }
        if (includeUi)
        {
            {
                GA_PROFILE_SCOPE_CAT("GuiRender", ProfileCategory::UI);
                GuiRender();
            }
            GRenderDevice->FinishFrame();
            captured = ReadRenderFrame(outPixels);
        }
        else
        {
            GRenderDevice->FinishFrame();
            captured = ReadRenderFrame(outPixels);
            {
                GA_PROFILE_SCOPE_CAT("GuiRender", ProfileCategory::UI);
                GuiRender();
            }
        }
        {
            GA_PROFILE_SCOPE_CAT("Present", ProfileCategory::Present);
            if (!GRenderDevice->Present())
            {
                if (error.empty())
                    error = "Present failed after frame capture.";
                captured = false;
            }
        }
    }
    const PresentationStats ps = GRenderDevice->GetPresentationStats();
    profiler.SetPresentationStats(ps.queued, ps.skipped);
    profiler.EndFrame();

    if (!captured && error.empty())
        error = "Frame readback failed.";
    return captured;
}

bool MobileFbxViewer::RenderDiagnosticFrame(std::string& error)
{
    if (!initialized_ || GRenderDevice == nullptr)
    {
        error = "Renderer is not initialized.";
        return false;
    }

    uint width = 0, height = 0;
    GRenderDevice->GetFrameBufferSize(width, height);
    if (width == 0 || height == 0)
    {
        error = "Framebuffer size is zero.";
        return false;
    }

    Profiler& profiler = Profiler::Get();
    profiler.BeginFrame();
    bool ok = true;
    {
        GA_PROFILE_SCOPE_CAT("Frame", ProfileCategory::Frame);
        {
            GA_PROFILE_SCOPE_CAT("App::OnRender", ProfileCategory::Render);
            controller_.Render(width, height, density_);
        }
        {
            GA_PROFILE_SCOPE_CAT("GuiRender", ProfileCategory::UI);
            GuiRender();
        }
        {
            GA_PROFILE_SCOPE_CAT("Present", ProfileCategory::Present);
            ok = GRenderDevice->Present();
        }
    }
    const PresentationStats ps = GRenderDevice->GetPresentationStats();
    profiler.SetPresentationStats(ps.queued, ps.skipped);
    profiler.EndFrame();

    if (!ok)
        error = "Present failed during diagnostic frame.";
    return ok;
}

bool MobileFbxViewer::OpenModelPathNow(const std::string& requested, std::string& outErrorCode, std::string& outErrorMessage)
{
    if (!initialized_)
    {
        outErrorCode = "not_ready";
        outErrorMessage = "Renderer is not initialized yet.";
        return false;
    }
    const std::string trimmed = TrimCopy(requested);
    if (trimmed.empty() || trimmed.find('\0') != std::string::npos)
    {
        outErrorCode = "invalid_path";
        outErrorMessage = "Expected a non-empty model path.";
        return false;
    }

    const std::filesystem::path resolved = ResolveMobileModelPath(trimmed);
    if (!controller_.OpenModelNow(resolved))
    {
        outErrorCode = "model_load_failed";
        const std::string& err = controller_.UiState().error;
        outErrorMessage = err.empty() ? "Failed to open model." : err;
        return false;
    }
    currentModelPath_ = resolved;
    hasSavedCamera_ = false;
    return true;
}

bool MobileFbxViewer::OpenSampleTargetNow(const std::string& target, std::string& outErrorCode, std::string& outErrorMessage)
{
    if (!initialized_)
    {
        outErrorCode = "not_ready";
        outErrorMessage = "Renderer is not initialized yet.";
        return false;
    }
    const std::string trimmed = TrimCopy(target);
    if (trimmed.empty())
    {
        outErrorCode = "invalid_sample";
        outErrorMessage = "Expected sample name or index.";
        return false;
    }

    if (!samplesPrepared_ && sampleCopy_)
    {
        PrepareSampleAssets(sampleCopy_);
    }

    const std::string lowerTarget = ToLowerAscii(trimmed);
    std::optional<std::filesystem::path> matched;

    std::size_t numericIdx = 0;
    const auto* endPtr = trimmed.data() + trimmed.size();
    const auto parseRes = std::from_chars(trimmed.data(), endPtr, numericIdx);
    if (parseRes.ec == std::errc{} && parseRes.ptr == endPtr && numericIdx < sampleModels_.size())
    {
        matched = sampleModels_[numericIdx].second;
    }
    else
    {
        for (const auto& sample : sampleModels_)
        {
            if (ToLowerAscii(sample.first) == lowerTarget ||
                ToLowerAscii(sample.second.filename().u8string()) == lowerTarget ||
                ToLowerAscii(sample.second.stem().u8string()) == lowerTarget)
            {
                matched = sample.second;
                break;
            }
        }
    }

    if (!matched)
    {
        std::string available;
        for (std::size_t i = 0; i < sampleModels_.size(); ++i)
        {
            if (i > 0)
                available += ", ";
            available += sampleModels_[i].first;
        }
        outErrorCode = "sample_not_found";
        outErrorMessage = "Unknown sample '" + trimmed + "'. Available: " + available;
        return false;
    }

    if (!controller_.OpenModelNow(*matched))
    {
        outErrorCode = "model_load_failed";
        const std::string& err = controller_.UiState().error;
        outErrorMessage = err.empty() ? "Failed to open sample model." : err;
        return false;
    }
    currentModelPath_ = *matched;
    hasSavedCamera_ = false;
    return true;
}

bool MobileFbxViewer::SetWireframeByName(const std::string& raw, std::string& outErrorMessage)
{
    if (!initialized_)
    {
        outErrorMessage = "Renderer is not initialized yet.";
        return false;
    }
    const auto mode = ParseWireframeMode(raw);
    if (!mode)
    {
        outErrorMessage = "Expected mode off, overlay, or only.";
        return false;
    }
    controller_.SetWireframe(*mode);
    return true;
}

bool MobileFbxViewer::SetSurfaceByName(const std::string& raw, std::string& outErrorMessage)
{
    if (!initialized_)
    {
        outErrorMessage = "Renderer is not initialized yet.";
        return false;
    }
    const auto mode = ParseSurfaceMode(raw);
    if (!mode)
    {
        outErrorMessage = "Expected mode material, solid, checker, or vertex-color.";
        return false;
    }
    controller_.SetSurface(*mode);
    return true;
}

bool MobileFbxViewer::SetSidebarCollapsed(bool collapsed)
{
    sidebarCollapsed_ = collapsed;
    if (initialized_)
        controller_.UiState().sidebarCollapsed = collapsed;
    return true;
}

bool MobileFbxViewer::AlignViewByName(const std::string& raw, std::string& outErrorMessage)
{
    if (!initialized_)
    {
        outErrorMessage = "Renderer is not initialized yet.";
        return false;
    }
    const auto axis = ParsePreviewAxis(raw);
    if (!axis)
    {
        outErrorMessage = "Expected axis front, back, top, bottom, left, or right.";
        return false;
    }
    controller_.AlignView(*axis);
    return true;
}

bool MobileFbxViewer::FitViewNow(std::string& outErrorMessage)
{
    if (!initialized_)
    {
        outErrorMessage = "Renderer is not initialized yet.";
        return false;
    }
    controller_.FitView();
    return true;
}

json MobileFbxViewer::BuildStateJsonObject() const
{
    std::optional<std::string> modelPath;
    const PreviewModel* model = initialized_ ? controller_.Session().Model() : nullptr;
    if (model != nullptr)
        modelPath = model->path.u8string();
    else if (!currentModelPath_.empty())
        modelPath = currentModelPath_.u8string();

    const PreviewStyle style = initialized_ ? controller_.Style() : savedStyle_;
    const bool collapsed = initialized_ ? controller_.UiState().sidebarCollapsed : sidebarCollapsed_;
    const PreviewOrbit& orbit = initialized_ ? controller_.Session().orbit : savedOrbit_;
    const Quaternionf& rot = initialized_ ? controller_.Session().modelRotation : savedRotation_;

    json samples = json::array();
    for (const auto& entry : sampleModels_)
        samples.push_back(entry.first);

    json state{
        {"initialized", initialized_},
        {"has_model", model != nullptr},
        {"model_path", modelPath ? json(*modelPath) : json(nullptr)},
        {"wireframe", WireframeModeToString(style.wireframe)},
        {"surface", SurfaceModeToString(style.surface)},
        {"sidebar_collapsed", collapsed},
        {"samples", std::move(samples)},
        {"orbit", json{
            {"azimuth", orbit.azimuth},
            {"elevation", orbit.elevation},
            {"zoom", orbit.zoom},
            {"target", json::array({orbit.target.x, orbit.target.y, orbit.target.z})},
        }},
        {"model_rotation", json::array({rot.x, rot.y, rot.z, rot.w})},
    };

    if (initialized_)
    {
        const auto& settings = controller_.Settings();
        state["exposure_ev"] = settings.exposureEv;
        state["show_sky"] = settings.showSky;
        state["fxaa"] = settings.fxaa;
        state["bloom"] = settings.bloom.enabled;
    }

    if (model != nullptr)
    {
        state["triangle_count"] = model->scene.indices.size() / 3;
        state["vertex_count"] = model->scene.vertices.size();
        state["node_count"] = model->scene.nodes.size();
        state["material_count"] = model->scene.materials.size();
    }

    return state;
}

std::string MobileFbxViewer::BuildStateJson() const
{
    return BuildStateJsonObject().dump(-1, ' ', false, json::error_handler_t::replace);
}

void MobileFbxViewer::RegisterAgentBindings(AgentServer& server)
{
    server.RegisterCommand(
        AgentCommandSpec{
            "fbxviewer.get_state",
            "app",
            "Get current FBXViewer model path, camera orbit, and display style.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::ReadOnly,
            false,
        },
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            return AgentResponse::Ok(BuildStateJsonObject());
        });
    server.RegisterAlias("get_state", "fbxviewer.get_state");

    server.RegisterCommand(
        AgentCommandSpec{
            "fbxviewer.open_model",
            "app",
            "Open an FBX model file in the running mobile viewer.",
            json{{"type", "object"}, {"required", json::array({"path"})}, {"properties", json{
                {"path", json{{"type", "string"}}},
            }}},
            AgentPermission::ProcessControl,
            false,
        },
        [this, &server](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto pathIt = params.find("path");
            if (pathIt == params.end() || !pathIt->is_string())
                return AgentResponse::Fail("invalid_path", "Expected a non-empty model path string.");
            std::string code, message;
            if (!OpenModelPathNow(pathIt->get_ref<const std::string&>(), code, message))
                return AgentResponse::Fail(code, message);
            server.BumpRevision("fbxviewer.open_model");
            return AgentResponse::Ok(BuildStateJsonObject());
        });
    server.RegisterAlias("open_model", "fbxviewer.open_model");

    server.RegisterCommand(
        AgentCommandSpec{
            "fbxviewer.open_sample",
            "app",
            "Open a bundled sample FBX model by name or index.",
            json{{"type", "object"}, {"properties", json{
                {"name", json{{"type", "string"}}},
                {"index", json{{"type", "integer"}, {"minimum", 0}}},
            }}},
            AgentPermission::ProcessControl,
            false,
        },
        [this, &server](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string target;
            if (const auto it = params.find("name"); it != params.end() && it->is_string())
                target = it->get_ref<const std::string&>();
            else if (const auto idxIt = params.find("index"); idxIt != params.end() && idxIt->is_number_integer())
                target = std::to_string(idxIt->get<int>());
            std::string code, message;
            if (!OpenSampleTargetNow(target, code, message))
                return AgentResponse::Fail(code, message);
            server.BumpRevision("fbxviewer.open_sample");
            return AgentResponse::Ok(BuildStateJsonObject());
        });
    server.RegisterAlias("open_sample", "fbxviewer.open_sample");

    server.RegisterCommand(
        AgentCommandSpec{
            "fbxviewer.set_wireframe",
            "app",
            "Set wireframe display mode to off, overlay, or only.",
            json{{"type", "object"}, {"required", json::array({"mode"})}, {"properties", json{
                {"mode", json{{"type", "string"}, {"enum", json::array({"off", "overlay", "only"})}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this, &server](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto modeIt = params.find("mode");
            if (modeIt == params.end() || !modeIt->is_string())
                return AgentResponse::Fail("invalid_mode", "Expected mode off, overlay, or only.");
            std::string message;
            if (!SetWireframeByName(modeIt->get_ref<const std::string&>(), message))
                return AgentResponse::Fail(initialized_ ? "invalid_mode" : "not_ready", message);
            server.BumpRevision("fbxviewer.set_wireframe");
            return AgentResponse::Ok(BuildStateJsonObject());
        });
    server.RegisterAlias("set_wireframe", "fbxviewer.set_wireframe");

    server.RegisterCommand(
        AgentCommandSpec{
            "fbxviewer.set_surface",
            "app",
            "Set surface display mode to material, solid, checker, or vertex-color.",
            json{{"type", "object"}, {"required", json::array({"mode"})}, {"properties", json{
                {"mode", json{{"type", "string"}, {"enum", json::array({"material", "solid", "checker", "vertex-color"})}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this, &server](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto modeIt = params.find("mode");
            if (modeIt == params.end() || !modeIt->is_string())
                return AgentResponse::Fail("invalid_mode", "Expected material, solid, checker, or vertex-color.");
            std::string message;
            if (!SetSurfaceByName(modeIt->get_ref<const std::string&>(), message))
                return AgentResponse::Fail(initialized_ ? "invalid_mode" : "not_ready", message);
            server.BumpRevision("fbxviewer.set_surface");
            return AgentResponse::Ok(BuildStateJsonObject());
        });
    server.RegisterAlias("set_surface", "fbxviewer.set_surface");

    server.RegisterCommand(
        AgentCommandSpec{
            "fbxviewer.set_sidebar",
            "app",
            "Expand, collapse, or toggle the mobile sidebar.",
            json{{"type", "object"}, {"required", json::array({"collapsed"})}, {"properties", json{
                {"collapsed", json{{"description", "boolean or 'toggle'"}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this, &server](const json& params, const AgentRequestContext&) -> AgentResponse {
            const bool current = initialized_ ? controller_.UiState().sidebarCollapsed : sidebarCollapsed_;
            const auto it = params.find("collapsed");
            if (it == params.end())
                return AgentResponse::Fail("invalid_params", "Expected collapsed boolean or 'toggle'.");
            const auto collapsed = ParseBoolToken(*it, current);
            if (!collapsed)
                return AgentResponse::Fail("invalid_params", "Expected collapsed boolean or 'toggle'.");
            SetSidebarCollapsed(*collapsed);
            server.BumpRevision("fbxviewer.set_sidebar");
            return AgentResponse::Ok(BuildStateJsonObject());
        });
    server.RegisterAlias("set_sidebar", "fbxviewer.set_sidebar");

    server.RegisterCommand(
        AgentCommandSpec{
            "fbxviewer.align_view",
            "app",
            "Align the viewport camera to front, back, top, bottom, left, or right.",
            json{{"type", "object"}, {"required", json::array({"axis"})}, {"properties", json{
                {"axis", json{{"type", "string"}, {"enum", json::array({"front", "back", "top", "bottom", "left", "right"})}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this, &server](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto axisIt = params.find("axis");
            if (axisIt == params.end() || !axisIt->is_string())
                return AgentResponse::Fail("invalid_axis", "Expected axis front, back, top, bottom, left, or right.");
            std::string message;
            if (!AlignViewByName(axisIt->get_ref<const std::string&>(), message))
                return AgentResponse::Fail(initialized_ ? "invalid_axis" : "not_ready", message);
            server.BumpRevision("fbxviewer.align_view");
            return AgentResponse::Ok(BuildStateJsonObject());
        });
    server.RegisterAlias("align_view", "fbxviewer.align_view");

    server.RegisterCommand(
        AgentCommandSpec{
            "fbxviewer.fit_view",
            "app",
            "Refit the viewport camera to the currently loaded model.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this, &server](const json&, const AgentRequestContext&) -> AgentResponse {
            std::string message;
            if (!FitViewNow(message))
                return AgentResponse::Fail("not_ready", message);
            server.BumpRevision("fbxviewer.fit_view");
            return AgentResponse::Ok(BuildStateJsonObject());
        });
    server.RegisterAlias("fit_view", "fbxviewer.fit_view");

    inspectNode_ = ScopedInspectNode(InspectHub::Get(), "fbxviewer",
        "Mobile FBXViewer loaded model stats, orbit, and display settings.",
        [this](AgentDetailLevel) -> json { return BuildStateJsonObject(); });

    checkpointProvider_ = ScopedCheckpointProvider(CheckpointRegistry::Get(), "fbxviewer",
        CheckpointProvider{
            [this]() -> json {
                const PreviewStyle style = initialized_ ? controller_.Style() : savedStyle_;
                const bool collapsed = initialized_ ? controller_.UiState().sidebarCollapsed : sidebarCollapsed_;
                const PreviewOrbit& orbit = initialized_ ? controller_.Session().orbit : savedOrbit_;
                const Quaternionf& rot = initialized_ ? controller_.Session().modelRotation : savedRotation_;
                json data{
                    {"wireframe", static_cast<int>(style.wireframe)},
                    {"surface", static_cast<int>(style.surface)},
                    {"sidebar_collapsed", collapsed},
                    {"orbit", json{
                        {"azimuth", orbit.azimuth},
                        {"elevation", orbit.elevation},
                        {"zoom", orbit.zoom},
                        {"target", json::array({orbit.target.x, orbit.target.y, orbit.target.z})},
                    }},
                    {"model_rotation", json::array({rot.x, rot.y, rot.z, rot.w})},
                };
                if (initialized_)
                {
                    const auto& settings = controller_.Settings();
                    data["exposure_ev"] = settings.exposureEv;
                    data["show_sky"] = settings.showSky;
                    data["fxaa"] = settings.fxaa;
                    data["bloom"] = settings.bloom.enabled;
                }
                return data;
            },
            [this](const json& data, std::string& error) -> bool {
                if (!data.is_object())
                {
                    error = "Expected object for fbxviewer checkpoint.";
                    return false;
                }

                const int wf = data.value("wireframe",
                    static_cast<int>(initialized_ ? controller_.Style().wireframe : savedStyle_.wireframe));
                const int sf = data.value("surface",
                    static_cast<int>(initialized_ ? controller_.Style().surface : savedStyle_.surface));
                if (wf >= 0 && wf <= 2)
                {
                    savedStyle_.wireframe = static_cast<WireframeMode>(wf);
                    if (initialized_)
                        controller_.SetWireframe(savedStyle_.wireframe);
                }
                if (sf >= 0 && sf <= 3)
                {
                    savedStyle_.surface = static_cast<SurfaceMode>(sf);
                    if (initialized_)
                        controller_.SetSurface(savedStyle_.surface);
                }

                if (const auto colIt = data.find("sidebar_collapsed"); colIt != data.end() && colIt->is_boolean())
                {
                    sidebarCollapsed_ = colIt->get<bool>();
                    if (initialized_)
                        controller_.UiState().sidebarCollapsed = sidebarCollapsed_;
                }

                if (const auto orbitIt = data.find("orbit"); orbitIt != data.end() && orbitIt->is_object())
                {
                    PreviewOrbit orbit = initialized_ ? controller_.Session().orbit : savedOrbit_;
                    orbit.azimuth = orbitIt->value("azimuth", orbit.azimuth);
                    orbit.elevation = orbitIt->value("elevation", orbit.elevation);
                    orbit.zoom = orbitIt->value("zoom", orbit.zoom);
                    if (const auto tgtIt = orbitIt->find("target"); tgtIt != orbitIt->end() && tgtIt->is_array() && tgtIt->size() == 3)
                    {
                        orbit.target = Vector3f(
                            (*tgtIt)[0].get<float>(),
                            (*tgtIt)[1].get<float>(),
                            (*tgtIt)[2].get<float>());
                    }
                    savedOrbit_ = orbit;
                    hasSavedCamera_ = true;
                    if (initialized_)
                        controller_.Session().orbit = orbit;
                }

                if (const auto rotIt = data.find("model_rotation"); rotIt != data.end() && rotIt->is_array() && rotIt->size() == 4)
                {
                    const Quaternionf rot(
                        (*rotIt)[3].get<float>(),
                        (*rotIt)[0].get<float>(),
                        (*rotIt)[1].get<float>(),
                        (*rotIt)[2].get<float>());
                    savedRotation_ = rot;
                    hasSavedCamera_ = true;
                    if (initialized_)
                        controller_.Session().modelRotation = rot;
                }

                if (initialized_)
                {
                    auto& settings = controller_.Settings();
                    settings.exposureEv = data.value("exposure_ev", settings.exposureEv);
                    settings.showSky = data.value("show_sky", settings.showSky);
                    settings.fxaa = data.value("fxaa", settings.fxaa);
                    settings.bloom.enabled = data.value("bloom", settings.bloom.enabled);
                }
                return true;
            },
        });
}

void MobileFbxViewer::UnregisterAgentBindings(AgentServer& server)
{
    inspectNode_ = {};
    checkpointProvider_ = {};
    for (const char* alias : kRegisteredAliases)
        server.UnregisterAlias(alias);
    for (const char* cmd : kRegisteredCommands)
        server.UnregisterCommand(cmd);
}

bool MobileFbxViewer::IsUiTouchTarget(float x, float y) const
{
    const auto& uiState = controller_.UiState();
    if (uiState.uvView || controller_.Console().IsOpen())
        return true;

    const auto* gui = ImGui::GetCurrentContext();
    if (gui != nullptr && !gui->OpenPopupStack.empty())
        return true;

    if (!controller_.PointInViewport(x, y))
        return true;

    if (controller_.PointOverUiOverlay(x, y, 16.0f))
        return true;

    return gui != nullptr && ImGui::GetIO().WantCaptureMouse;
}

void MobileFbxViewer::OnTouchEvent(const TouchEvent& event)
{
    if (!initialized_)
        return;

    switch (event.Type)
    {
    case TouchEvent::TouchDown:
    {
        const bool wasEmpty = pointers_.empty();
        if (pointers_.find(event.PointerId) == pointers_.end())
            pointerOrder_.push_back(event.PointerId);
        pointers_[event.PointerId] = {event.xPos, event.yPos};

        if (wasEmpty)
        {
            uiOwnsTouch_ = IsUiTouchTarget(event.xPos, event.yPos);
        }
        if (uiOwnsTouch_)
        {
            ImGuiTouch_HandleTouch(event);
        }
        break;
    }

    case TouchEvent::TouchMove:
    {
        if (uiOwnsTouch_)
        {
            ImGuiTouch_HandleTouch(event);
            break;
        }
        auto it = pointers_.find(event.PointerId);
        if (it == pointers_.end())
            break;

        if (pointerOrder_.size() == 1)
        {
            const float dx = event.xPos - it->second.first;
            const float dy = event.yPos - it->second.second;
            it->second = {event.xPos, event.yPos};
            if (controller_.CanStartViewportInput())
            {
                controller_.ApplyDrag(PreviewDrag::Model, dx, dy, controller_.Ui().DpiScale());
            }
        }
        else if (pointerOrder_.size() >= 2)
        {
            const auto p0 = pointers_[pointerOrder_[0]];
            const auto p1 = pointers_[pointerOrder_[1]];
            const float prevCx = 0.5f * (p0.first + p1.first);
            const float prevCy = 0.5f * (p0.second + p1.second);
            const float prevDist = std::hypot(p1.first - p0.first, p1.second - p0.second);

            it->second = {event.xPos, event.yPos};

            const auto n0 = pointers_[pointerOrder_[0]];
            const auto n1 = pointers_[pointerOrder_[1]];
            const float nextCx = 0.5f * (n0.first + n1.first);
            const float nextCy = 0.5f * (n0.second + n1.second);
            const float nextDist = std::hypot(n1.first - n0.first, n1.second - n0.second);

            if (controller_.CanStartViewportInput())
            {
                controller_.ApplyDrag(PreviewDrag::Pan, nextCx - prevCx, nextCy - prevCy, controller_.Ui().DpiScale());
                if (prevDist > 1.0f)
                {
                    const float zoomStep = (nextDist - prevDist) / (80.0f * (density_ > 0.0f ? density_ : 1.0f));
                    controller_.Zoom(zoomStep);
                }
            }
        }
        break;
    }

    case TouchEvent::TouchUp:
    case TouchEvent::TouchCancel:
    {
        if (uiOwnsTouch_)
        {
            ImGuiTouch_HandleTouch(event);
        }
        pointers_.erase(event.PointerId);
        pointerOrder_.erase(std::remove(pointerOrder_.begin(), pointerOrder_.end(), event.PointerId),
                            pointerOrder_.end());
        if (pointers_.empty())
        {
            uiOwnsTouch_ = false;
        }
        break;
    }
    }
}

void MobileFbxViewer::ResetTouch()
{
    pointers_.clear();
    pointerOrder_.clear();
    uiOwnsTouch_ = false;
    ImGuiTouch_Reset();
}

} // namespace FbxViewer
