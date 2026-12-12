#include "FbxPreviewRenderer.h"

#include "Core/Log.h"
#include "Render/Renderer.h"
#include "Scene/CGeometry.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <utility>

namespace FbxViewer
{
namespace
{

using namespace Aurora;
using Microsoft::WRL::ComPtr;

constexpr RasterizerDesc SolidRasterizer{true, CullMode::Back, FillMode::Solid};
constexpr RasterizerDesc WireRasterizer{true, CullMode::Back, FillMode::WireFrame};
// Wire pixels can sample up to one pixel away from the filled surface's depth sample.
// The DX11 renderer stores the slope bias in thousandths.
constexpr RasterizerDesc WireOverlayRasterizer{true, CullMode::Back, FillMode::WireFrame, -16, -1000};
constexpr SamplerDesc BaseColorSampler{};

struct DirectionVertex
{
    std::array<float, 3> position;
    VertexColor color;
};

static_assert(sizeof(DirectionVertex) == 7 * sizeof(float));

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

bool PreviewProgram::Create(const std::shared_ptr<const ShaderAsset>& asset, const char* pass,
    const CVertexFactory& factory, const StudioEnvironment& environment, std::string& error)
{
    linearHdr = asset->pass == HdrForwardPass;
    if (asset->pass != pass && !(linearHdr && std::string_view(pass) == "Forward"))
    {
        error = asset->id + ": expected " + pass + " pass";
        return false;
    }
    if (!program.Create(asset, error))
        return false;
    if (!program.Prepare(factory))
    {
        error = asset->id + ": incompatible vertex input layout; use matching Shader sources or rebuild the Shader pack";
        return false;
    }
    view = program.MakeParameters(ShaderScope::View);
    material = program.MakeParameters(ShaderScope::Material);
    object = program.MakeParameters(ShaderScope::Draw);
    if (!environment.BindLighting(program, view, material, error))
    {
        error = asset->id + ": " + error;
        return false;
    }
    projection = program.Find(ShaderScope::View, "ViewProjection");
    direction = program.Find(ShaderScope::View, "LightDirection");
    intensity = program.Find(ShaderScope::View, "LightIntensity");
    lightColor = program.Find(ShaderScope::View, "LightColor");
    cameraPosition = program.Find(ShaderScope::View, "CameraPosition");
    world = program.Find(ShaderScope::Draw, "World");
    normalTransform = program.Find(ShaderScope::Draw, "NormalTransform");
    baseColor = program.Find(ShaderScope::Material, "BaseColor");
    pattern = program.Find(ShaderScope::Material, "DisplayPattern");
    texture = program.FindShaderResource(ShaderValueType::Texture2D, "BaseTexture");
    metallic = program.Find(ShaderScope::Material, "Metallic");
    roughness = program.Find(ShaderScope::Material, "Roughness");
    pbrMaps = program.Find(ShaderScope::Material, "PbrMaps");
    pbrChannels = program.Find(ShaderScope::Material, "PbrChannels");
    normalMap = program.FindShaderResource(ShaderValueType::Texture2D, "NormalMap");
    metallicMap = program.FindShaderResource(ShaderValueType::Texture2D, "MetallicMap");
    roughnessMap = program.FindShaderResource(ShaderValueType::Texture2D, "RoughnessMap");
    opacityMap = program.FindShaderResource(ShaderValueType::Texture2D, "OpacityMap");
    emissiveMap = program.FindShaderResource(ShaderValueType::Texture2D, "EmissiveMap");
    aoMap = program.FindShaderResource(ShaderValueType::Texture2D, "AmbientOcclusionMap");
    alphaCutoff = program.Find(ShaderScope::Material, "AlphaCutoff");
    if (const auto sampler = program.FindShaderResource(ShaderValueType::Sampler, "BaseSampler"))
        material.SetSampler(sampler, &BaseColorSampler);

    const auto color = asset->materialDefaults.find("BaseColor");
    if (color != asset->materialDefaults.end() && color->second.size() == 4)
        defaultColor.Set(color->second.data());
    const auto loadFactor = [&](const char* name, float fallback)
    {
        const auto value = asset->materialDefaults.find(name);
        return value != asset->materialDefaults.end() && value->second.size() == 1 ? value->second[0] : fallback;
    };
    defaultMetallic = loadFactor("Metallic", defaultMetallic);
    defaultRoughness = loadFactor("Roughness", defaultRoughness);
    const PreviewShaders defaults;
    shadow.Find(program);
    if (!shadow.Apply(view, material, {}) ||
        !Assign(view, projection, Matrix4f::IDENTITY) ||
        !Assign(view, direction, Vector3f(defaults.lightDirection.data())) ||
        !Assign(view, intensity, 1.0f) ||
        !Assign(view, lightColor, Vector3f(defaults.lightColor.data())) ||
        !Assign(view, cameraPosition, Vector3f::ZERO) ||
        !Assign(object, world, Matrix4f::IDENTITY) ||
        !Assign(object, normalTransform, Matrix4f::IDENTITY) ||
        !Assign(material, baseColor, defaultColor) ||
        !Assign(material, pattern, 0.0f) || !Assign(material, metallic, defaultMetallic) ||
        !Assign(material, roughness, defaultRoughness) || !Assign(material, pbrMaps, Vector4f::ZERO) ||
        !Assign(material, pbrChannels, Vector3f::ZERO) || !Assign(material, alphaCutoff, 0.0f))
    {
        error = asset->id + ": incompatible parameter type for FBXViewer";
        return false;
    }
    return true;
}

void PreviewProgram::SetView(const PreviewDrawView& frame, const PreviewShaders& settings)
{
    view.Set(projection, world ? frame.viewProjection : Matrix4f(frame.world) * frame.viewProjection);
    view.Set(direction, Vector3f(settings.lightDirection.data()));
    view.Set(intensity, settings.lightIntensity.value_or(1.0f));
    view.Set(lightColor, Vector3f(settings.lightColor.data()));
    view.Set(cameraPosition, frame.eye);
    object.Set(world, frame.world);
    object.Set(normalTransform, frame.world);
}

void PreviewProgram::SetPbrMaps(const PreviewModel& model, const DrawRange& range, const Material* source,
    Texture* baseImage, bool normalMapsEnabled)
{
    if (!pbrMaps)
        return;
    auto* normalImage = source && normalMapsEnabled && SupportsNormalMaps()
        ? model.DataTexture(source->normalMap, range)
        : nullptr;
    auto* metallicImage = source ? model.DataTexture(source->metallic.texture, range) : nullptr;
    auto* roughnessImage = source ? model.DataTexture(source->roughness.texture, range) : nullptr;
    material.SetTexture(normalMap, normalImage);
    material.SetTexture(metallicMap, metallicImage);
    material.SetTexture(roughnessMap, roughnessImage);
    material.Set(pbrMaps, Vector4f(baseImage ? 1.0f : 0.0f, normalImage ? 1.0f : 0.0f,
        metallicImage ? 1.0f : 0.0f, roughnessImage ? 1.0f : 0.0f));
    material.Set(pbrChannels, source
        ? Vector3f(static_cast<float>(source->metallic.texture.channel),
              static_cast<float>(source->roughness.texture.channel), source->roughness.invertTexture ? 1.0f : 0.0f)
        : Vector3f::ZERO);
    material.Set(metallic, source ? source->metallic.factor.value_or(metallicImage ? 1.0f : defaultMetallic)
        : defaultMetallic);
    material.Set(roughness, source ? source->roughness.factor.value_or(roughnessImage ? 1.0f : defaultRoughness)
        : defaultRoughness);
}

bool PreviewProgram::SetRoutedTextures(const PreviewRoutedDraw& draw, Texture* flatNormal)
{
    return material.SetTexture(texture, draw.images[RouteBase].get()) &&
        material.SetTexture(normalMap, flatNormal ? flatNormal : draw.images[RouteNormal].get()) &&
        material.SetTexture(metallicMap, draw.images[RouteMetallic].get()) &&
        material.SetTexture(roughnessMap, draw.images[RouteRoughness].get()) &&
        material.SetTexture(opacityMap, draw.images[RouteOpacity].get()) &&
        material.SetTexture(emissiveMap, draw.images[RouteEmissive].get()) &&
        (!aoMap || material.SetTexture(aoMap, draw.images[RouteAo].get())) &&
        material.Set(alphaCutoff, draw.cutoff);
}

void PreviewProgram::SetSurface(const Vector4f& color, float displayPattern, Texture* image)
{
    material.Set(baseColor, color);
    material.Set(pattern, displayPattern);
    material.SetTexture(texture, image);
}

bool PreviewRenderer::Initialize(PreviewShaders& settings, const PreviewStyle& style, bool interactive,
    const CVertexFactory& meshFactory, std::string& error)
{
    const auto directory = ExecutableDirectory();
    if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
    {
        if (!settings.pack.empty() || !settings.texturePresets.empty() ||
            (!settings.materialShader.empty() && settings.materialShader != "preview-unlit"))
        {
            error = "Vulkan preview supports preview-unlit SPIR-V assets and static base-color textures.";
            std::cerr << "error: " << error << '\n';
            return false;
        }
        settings.materialShader = "preview-unlit";
        settings.fxaa = false;
        settings.showSky = false;
        materialPreset_ = 0;
        const auto root = settings.sourceRoot.empty() ? directory / L"fbxviewer.vulkan" : settings.sourceRoot;
        assets_ = OpenShaderAssets(root, {}, error);
        if (!assets_)
            return false;
        currentMaterial_ = LoadProgram(settings.materialShader, "Forward", meshFactory, error);
        return currentMaterial_ != nullptr;
    }
    const auto adjacent = directory.empty() ? std::filesystem::path{} : directory / L"fbxviewer.shaderpack";
    const auto pack = !settings.pack.empty() ? settings.pack :
        (settings.sourceRoot.empty() && std::filesystem::exists(adjacent) ? adjacent : std::filesystem::path{});
    const auto root = settings.sourceRoot.empty() ? std::filesystem::path(GA_FBX_SHADER_ROOT) : settings.sourceRoot;
    assets_ = OpenShaderAssets(root, pack, error);
    if (!assets_)
    {
        std::cerr << "error: " << error << '\n';
        return false;
    }
    // A legacy Shader root or pack may predate both fullscreen passes.
    if (assets_->Contains(HdrScene::SkyShaderId) || assets_->Contains(HdrScene::TonemapShaderId))
    {
        if (!environment_.Create(error) || !hdrScene_.Create(*assets_, *environment_.Radiance(), error))
        {
            std::cerr << "error: " << error << '\n';
            return false;
        }
        if (!settings.lightIntensity)
            settings.lightIntensity = 2.5f;
    }
    skinningShader_ = assets_->Load(SkinningPass::ShaderId, error);
    if (!skinningShader_)
    {
        std::cerr << "error: " << error << '\n';
        return false;
    }

    solid_ = LoadProgram("preview-solid", "Forward", meshFactory, error);
    if (!solid_ || !GRenderDevice->SetRasterizerState(WireRasterizer) ||
        !GRenderDevice->SetRasterizerState(SolidRasterizer))
        return false;

    if (interactive || style.surface == SurfaceMode::VertexColor)
    {
        vertexColor_ = LoadProgram("preview-vertex-color", "Forward", meshFactory, error);
        if (!vertexColor_)
            return false;
    }
    if (interactive || style.wireframe == WireframeMode::Overlay)
    {
        wireOverlay_ = LoadProgram("preview-wire-overlay", "Overlay", meshFactory, error);
        if (!wireOverlay_ || !GRenderDevice->SetRasterizerState(WireOverlayRasterizer))
            return false;
    }
    if (interactive || style.surface == SurfaceMode::Material || style.surface == SurfaceMode::Checker)
    {
        currentMaterial_ = LoadProgram(
            settings.materialShader.empty() ? MaterialPresetShaders[materialPreset_] : settings.materialShader,
            "Forward", meshFactory, error);
        if (!currentMaterial_)
            return false;
    }
    if (interactive || style.surface == SurfaceMode::Checker)
    {
        checkerMaterial_ = LoadProgram("preview-lit", "Forward", meshFactory, error);
        if (!checkerMaterial_)
            return false;
    }
    if (interactive)
    {
        directionFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT3, Aurora::Vertex::USAGE_POSITION, 0});
        directionFactory_.AddVertexLayout({Aurora::Vertex::TYPE_FLOAT4, Aurora::Vertex::USAGE_COLOR, 0});
        directionFactory_.mStride = sizeof(DirectionVertex);
        directions_ = LoadProgram("preview-directions", "Overlay", directionFactory_, error);
        if (!directions_)
            return false;
    }
    return true;
}

void PreviewRenderer::Shutdown()
{
    ClearDirections();
    skinningPass_.Reset();
    shadowPass_.Reset();
    flatNormal_.reset();
    programs_.clear();
    postProcess_.Reset();
    fxaaDeviceGeneration_ = 0;
    fxaaError_.clear();
    hdrScene_.Reset();
    environment_.Reset();
    assets_.reset();
    solid_ = nullptr;
    vertexColor_ = nullptr;
    wireOverlay_ = nullptr;
    currentMaterial_ = nullptr;
    checkerMaterial_ = nullptr;
    directions_ = nullptr;
}

bool PreviewRenderer::SelectMaterialPreset(int preset, const CVertexFactory& meshFactory, std::string& error)
{
    if (auto* shader = LoadProgram(MaterialPresetShaders[preset], "Forward", meshFactory, error))
    {
        currentMaterial_ = shader;
        materialPreset_ = preset;
        return true;
    }
    return false;
}

void PreviewRenderer::ResetModelState()
{
    skinningError_.clear();
    shadowError_.clear();
    ClearDirections();
}

void PreviewRenderer::ClearDirections()
{
    directionSelection_.reset();
    directionGeometry_.reset();
    directionCount_ = 0;
    directionError_.clear();
}

PreviewProgram* PreviewRenderer::LoadProgram(const std::string& id, const char* pass,
    const CVertexFactory& factory, std::string& error)
{
    const auto cached = programs_.find(id);
    if (cached != programs_.end())
        return cached->second.get();
    auto asset = assets_->Load(id, error);
    auto program = std::make_unique<PreviewProgram>();
    if (asset && asset->pass == HdrForwardPass && !hdrScene_)
    {
        std::cerr << "error: " << id << " requires the studio-sky and tonemap Shader assets.\n";
        return nullptr;
    }
    if (!asset || !program->Create(asset, pass, factory, environment_, error))
    {
        std::cerr << "error: " << error << '\n';
        return nullptr;
    }
    auto* result = program.get();
    programs_.emplace(id, std::move(program));
    return result;
}

void PreviewRenderer::ReportDrawFailure(const std::string& error, std::string& errorOut)
{
    if (!shaderDrawFailed_)
    {
        shaderDrawFailed_ = true;
        errorOut = error;
        std::cerr << "error: " << errorOut << '\n';
    }
}

void PreviewRenderer::DrawWith(PreviewProgram& shader, const RenderOperator& op, std::string& errorOut)
{
    if (!shader.program.Draw(op, shader.view, shader.material, shader.object))
        ReportDrawFailure("Could not submit the Shader draw.", errorOut);
}

void PreviewRenderer::DrawTriangles(PreviewProgram& shader, const PreviewSession& session, const PreviewModel& model,
    std::size_t first, std::size_t count, std::string& errorOut)
{
    DrawWith(shader, ModelTriangles(session, model, first, count), errorOut);
}

RenderOperator PreviewRenderer::ModelTriangles(const PreviewSession& session, const PreviewModel& model,
    std::size_t first, std::size_t count) const
{
    return RenderOperator(model.Geometry(), RenderOperator::PT_TRIANGLELIST,
        0, static_cast<uint>(first), static_cast<int32>(count),
        &const_cast<PreviewSession&>(session).VertexFactory());
}

void PreviewRenderer::ExecuteSkinning(PreviewSession& session, const PreviewModel& model, bool interactive,
    std::string& errorOut)
{
    auto* skinned = session.MutableSkinnedGeometry();
    if (!skinned)
        return;
    std::string error;
    if (skinningPass_.Execute(skinningShader_, *skinned, model.pose.gpuBones,
        static_cast<float>(1.0 / model.radius), error))
    {
        session.MarkSkinned();
        skinningError_.clear();
        return;
    }
    if (!error.empty() && error != skinningError_)
        GLog->Warning("Skinning pass failed: %s", error.c_str());
    skinningError_ = std::move(error);
    if (!interactive)
        ReportDrawFailure(skinningError_, errorOut);
}

DirectionalShadowFrame PreviewRenderer::RenderShadows(const PreviewSession& session, const PreviewModel& model,
    const PreviewDrawView& view, const PreviewShaders& settings, bool routed)
{
    if (!shadowAssetLoadAttempted_)
    {
        shadowAssetLoadAttempted_ = true;
        shadowCaster_ = assets_->Load(DirectionalShadowPass::CasterShaderId, shadowAssetLoadError_);
    }

    DirectionalShadowFrame frame;
    std::string error;
    const bool masked = routed && std::any_of(model.routedDraws.begin(), model.routedDraws.end(),
        [](const PreviewRoutedDraw& draw) { return draw.cutoff > 0.0f; });
    if (masked)
    {
        if (!maskedShadowCaster_)
        maskedShadowCaster_ = assets_->Load("directional-shadow-caster-mask", error);
        if (maskedShadowCaster_)
        {
            std::vector<ShadowCasterDraw> casters;
            casters.reserve(model.scene.ranges.size());
            for (std::size_t i = 0; i < model.scene.ranges.size(); ++i)
            {
                const auto& range = model.scene.ranges[i];
                const auto& draw = model.routedDraws[i];
                casters.push_back({ModelTriangles(session, model, range.firstIndex, range.indexCount), view.world,
                    draw.images[RouteOpacity].get(), draw.cutoff});
            }
            frame = shadowPass_.Render(maskedShadowCaster_, view.bounds, Vector3f(settings.lightDirection.data()),
                casters.data(), casters.size(), error);
        }
    }
    else if (shadowCaster_)
    {
        const ShadowCasterDraw caster{ModelTriangles(session, model, 0, model.scene.indices.size()), view.world};
        frame = shadowPass_.Render(shadowCaster_, view.bounds,
            Vector3f(settings.lightDirection.data()), &caster, 1, error);
    }
    else
        error = shadowAssetLoadError_;

    if (!error.empty() && error != shadowError_)
        GLog->Warning("Shadows unavailable: %s", error.c_str());
    shadowError_ = std::move(error);
    return frame;
}

PreviewProgram& PreviewRenderer::SurfaceProgram(const PreviewStyle& style, bool interactive) const
{
    if (style.wireframe == WireframeMode::Only)
        return *solid_;
    if (style.surface == SurfaceMode::Solid)
        return *solid_;
    if (style.surface == SurfaceMode::VertexColor)
        return *vertexColor_;
    const bool checker = style.surface == SurfaceMode::Checker;
    return *(checker && (interactive || HasPbrMaps()) ? checkerMaterial_ : currentMaterial_);
}

void PreviewRenderer::DrawModel(const PreviewSession& session, const PreviewModel& model, const PreviewDrawView& view,
    PreviewProgram& shader, const PreviewRenderRequest& request, std::string& errorOut)
{
    const bool wireOnly = request.style.wireframe == WireframeMode::Only;
    GRenderDevice->SetRasterizerState(wireOnly ? WireRasterizer : SolidRasterizer);
    if (wireOnly || request.style.surface == SurfaceMode::Solid || request.style.surface == SurfaceMode::VertexColor)
    {
        shader.SetView(view, request.settings);
        DrawTriangles(shader, session, model, 0, model.scene.indices.size(), errorOut);
        return;
    }

    const bool checker = request.style.surface == SurfaceMode::Checker;
    const bool routed = !checker && shader.SupportsRoutedTextures();
    const auto shadow = request.shadowsEnabled && shader.shadow
        ? RenderShadows(session, model, view, request.settings, routed)
        : DirectionalShadowFrame{};
    shader.SetView(view, request.settings);
    shader.shadow.Apply(shader.view, shader.material, shadow);
    if (routed && !request.normalMapsEnabled &&
        (!flatNormal_ || flatNormalGeneration_ != GRenderDevice->GetDeviceGeneration()))
    {
        Texture::Desc desc{};
        desc.nWidth = desc.nHeight = desc.nDepth = desc.nMipLevels = 1;
        desc.nFormat = Surface::FMT_A16B16G16R16F;
        constexpr std::uint16_t pixels[]{0, 0, 0x3c00, 0x3c00};
        flatNormal_ = GRenderDevice->CreateTexture2D(desc, {pixels, sizeof(pixels), sizeof(pixels)});
        flatNormalGeneration_ = GRenderDevice->GetDeviceGeneration();
        if (!flatNormal_)
        {
            ReportDrawFailure("Could not upload the neutral normal texture.", errorOut);
            return;
        }
    }
    for (std::size_t i = 0; i < model.scene.ranges.size(); ++i)
    {
        const auto& range = model.scene.ranges[i];
        if (routed)
        {
            if (i >= model.routedDraws.size() || !shader.SetRoutedTextures(model.routedDraws[i],
                    request.normalMapsEnabled ? nullptr : flatNormal_.get()))
            {
                ReportDrawFailure("Could not bind a routed PBR material.", errorOut);
                return;
            }
            DrawTriangles(shader, session, model, range.firstIndex, range.indexCount, errorOut);
            continue;
        }
        Texture* texture = nullptr;
        float pattern = 0.0f;
        auto color = shader.defaultColor;
        const auto* material = checker ? nullptr : model.MaterialFor(range);
        if (checker)
        {
            const auto* set = model.CheckerUv(range.node);
            if (set && set->validCount == set->corners.size())
                pattern = 2.0f;
        }
        else if (material)
        {
            std::copy(material->color.begin(), material->color.end(), color.Ptr());
            if (range.materialUv && material->texture.image)
            {
                texture = model.textures[*material->texture.image].get();
                pattern = texture ? 1.0f : 0.0f;
            }
        }
        shader.SetSurface(color, pattern, texture);
        shader.SetPbrMaps(model, range, material, texture, request.normalMapsEnabled);
        DrawTriangles(shader, session, model, range.firstIndex, range.indexCount, errorOut);
    }
}

void PreviewRenderer::UploadDirections(const PreviewModel& model, std::size_t nodeIndex, const UvSet* set)
{
    const auto& node = model.scene.nodes[nodeIndex];
    constexpr VertexColor normalColor{0.33f, 0.65f, 1.0f, 1.0f};
    constexpr VertexColor tangentColor{1.0f, 0.28f, 0.28f, 1.0f};
    constexpr VertexColor bitangentColor{0.31f, 0.95f, 0.40f, 1.0f};
    constexpr float lineLength = 0.045f;
    constexpr auto maxVertices = (std::numeric_limits<std::int32_t>::max)() / sizeof(DirectionVertex);
    const auto cornerCount = node.triangleCount * 3;
    const auto verticesPerCorner = set ? 6u : 2u;
    if (cornerCount > maxVertices / verticesPerCorner)
    {
        directionError_ = "Selected mesh exceeds the supported direction-line buffer size.";
        return;
    }

    std::vector<DirectionVertex> vertices;
    vertices.reserve(cornerCount * verticesPerCorner);
    const auto append = [&](const auto& start, const Direction& direction, const VertexColor& color)
    {
        if (direction == Direction{})
            return;
        auto end = start;
        for (std::size_t axis = 0; axis < end.size(); ++axis)
            end[axis] += direction[axis] * lineLength;
        vertices.push_back({start, color});
        vertices.push_back({end, color});
    };
    for (std::size_t corner = 0; corner < cornerCount; ++corner)
    {
        const auto vertex = model.DisplayCorner(node.firstIndex + corner);
        const auto& start = vertex.position;
        append(start, vertex.normal, normalColor);
        if (set && !set->tangents.corners.empty())
            append(start, model.DisplayDirection(nodeIndex, corner, set->tangents.corners[corner]), tangentColor);
        if (set && !set->bitangents.corners.empty())
            append(start, model.DisplayDirection(nodeIndex, corner, set->bitangents.corners[corner]), bitangentColor);
    }
    if (vertices.empty())
        return;

    // CGeometry sizes its index stream in triples. Draw only the line-list indices.
    const auto indexTriples = (vertices.size() + 2) / 3;
    CGeometry geometry(static_cast<uint>(vertices.size()), static_cast<uint>(indexTriples));
    auto* positions = geometry.AddStream(Aurora::Vertex::USAGE_POSITION, Aurora::Vertex::TYPE_FLOAT3);
    auto* colors = geometry.AddStream(Aurora::Vertex::USAGE_COLOR, Aurora::Vertex::TYPE_FLOAT4);
    auto* indices = geometry.AddStream(Aurora::Vertex::USAGE_INDEX, Aurora::Vertex::TYPE_UINT);
    for (std::size_t i = 0; i < vertices.size(); ++i)
    {
        const auto& vertex = vertices[i];
        const auto index = static_cast<std::uint32_t>(i);
        std::memcpy(positions + i * sizeof(vertex.position), vertex.position.data(), sizeof(vertex.position));
        std::memcpy(colors + i * sizeof(vertex.color), vertex.color.data(), sizeof(vertex.color));
        std::memcpy(indices + i * sizeof(index), &index, sizeof(index));
    }
    std::memset(indices + vertices.size() * sizeof(std::uint32_t), 0,
        (indexTriples * 3 - vertices.size()) * sizeof(std::uint32_t));
    directionGeometry_ = GRenderDevice->CreateGeometryBuffer(&geometry, &directionFactory_,
        GeometryBufferDesc{true, false});
    if (directionGeometry_)
        directionCount_ = static_cast<int32>(vertices.size());
    else
        directionError_ = "Could not upload the direction lines.";
}

void PreviewRenderer::DrawDirections(const PreviewModel& model, const PreviewDrawView& view,
    const PreviewRenderRequest& request, std::string& errorOut)
{
    const auto index = request.selectedNodeIndex;
    if ((!request.showNormals && !request.showTangentSpace) || !index || !model.scene.nodes[*index].triangleCount)
    {
        if (directionSelection_)
            ClearDirections();
        return;
    }

    const auto& node = model.scene.nodes[*index];
    const auto uv = request.showTangentSpace && !node.uvSets.empty()
        ? std::optional<std::size_t>(request.selectedUvIndex) : std::nullopt;
    const auto selection = std::make_tuple(*index, uv, model.poseRevision);
    if (directionSelection_ != selection)
    {
        ClearDirections();
        directionSelection_ = selection;
        try
        {
            UploadDirections(model, *index, uv ? &node.uvSets[*uv] : nullptr);
        }
        catch (const std::exception& error)
        {
            directionError_ = error.what();
        }
    }
    if (!directionGeometry_)
        return;

    GRenderDevice->SetRasterizerState(SolidRasterizer);
    directions_->SetView(view, request.settings);
    DrawWith(*directions_, RenderOperator(directionGeometry_.get(), RenderOperator::PT_LINELIST,
        0, 0, directionCount_, &directionFactory_), errorOut);
}

bool PreviewRenderer::DrawWithFxaa(const PreviewRenderRequest& request, const std::function<void()>& drawScene)
{
    std::string error;
    const auto generation = GRenderDevice->GetDeviceGeneration();
    if (fxaaDeviceGeneration_ != generation)
    {
        postProcess_.Reset();
        fxaaError_.clear();
        fxaaDeviceGeneration_ = generation;
            postProcess_.Create(*assets_, error);
    }

    const PostProcess::Viewport viewport{static_cast<unsigned>(request.sidebar), 0,
        request.width - request.sidebar, request.viewHeight};
    if (postProcess_ && postProcess_.TryDrawFxaa(request.width, request.height, viewport, request.clearColor,
            drawScene, error))
    {
        fxaaError_.clear();
        return true;
    }
    if (fxaaError_.empty() && !error.empty())
    {
        fxaaError_ = std::move(error);
        if (GLog)
            GLog->Warning("FXAA unavailable: %s", fxaaError_.c_str());
        std::cerr << "warning: FXAA unavailable: " << fxaaError_ << '\n';
    }
    return false;
}

PreviewFrameResult PreviewRenderer::RenderFrame(PreviewSession& session, Camera& camera,
    const PreviewRenderRequest& request, std::string& errorOut)
{
    const auto* model = session.Model();
    if (model && model->NeedsSkinning())
        ExecuteSkinning(session, *model, request.interactive, errorOut);

    const auto world = PreviewModelMatrix(session.modelRotation);
    const auto bounds = model ? TransformPreviewBounds(model->displayBounds, world) : AABB{};
    const bool showSkeleton = request.interactive && request.showSkeleton && model && !model->skeleton.empty();
    auto clipBounds = bounds;
    if (showSkeleton)
    {
        auto skeletonBounds = model->displayBounds;
        for (const auto& bone : model->skeleton)
        {
            const Vector3f point(model->displayedBoneTransforms[bone.node].m + 12);
            if (std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z))
                skeletonBounds.Merge(point);
        }
        clipBounds = TransformPreviewBounds(skeletonBounds, world);
        if (request.fitSkeleton)
        {
            const auto min = skeletonBounds.vMin * 0.5f, max = skeletonBounds.vMax * 0.5f;
            session.orbit.target = (min + max) * world;
            session.orbit.zoom = (std::max)(1.0f, (max - min).Length());
        }
    }

    GRenderDevice->SetViewport(request.sidebar, 0, request.width - request.sidebar, request.viewHeight);
    const float aspect = static_cast<float>(request.width - request.sidebar) / request.viewHeight;
    const auto& orbit = session.orbit;
    const float fov = camera.GetFov();
    const float distance = orbit.Distance(fov, aspect);
    const auto eye = orbit.Eye(distance);
    const bool useOrbitUp = orbit.axis || std::abs(orbit.elevation) > Mathf::HALF_PI - 0.01f;
    const auto up = useOrbitUp ? orbit.Axes().up : Vector3f::UNIT_Z;
    camera.SetLookAt(eye, orbit.target, up);
    auto view = orbit.axis ? Matrix4f::LookAtRH(eye, orbit.target, up) : camera.GetViewMatrix();
    const auto clip = model ? PreviewClipPlanes(clipBounds, view, distance) : Vector2f{0.1f, 100.0f};
    const auto projection = Matrix4f::PerspectiveFovRH(fov, aspect, clip.x, clip.y);
    const PreviewDrawView frame{world, bounds, view * projection, eye};
    auto* surface = model ? &SurfaceProgram(request.style, request.interactive) : nullptr;
    const bool hdrSurface = surface && surface->linearHdr;
    const bool showSky = hdrScene_ && request.settings.showSky;
    const auto drawScene = [&]
    {
        if (showSky || hdrSurface)
        {
            // Reconstruct the world ray using the camera basis and perspective scale.
            const Matrix4f clipToSky(
                view._11 / projection._11, view._21 / projection._11, view._31 / projection._11, 0.0f,
                view._12 / projection._22, view._22 / projection._22, view._32 / projection._22, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f,
                -view._13, -view._23, -view._33, 1.0f);
            std::function<void()> opaque;
            if (hdrSurface)
                opaque = [&] { DrawModel(session, *model, frame, *surface, request, errorOut); };
            std::string error;
            if (!hdrScene_.Draw(request.width, request.height, showSky ? &clipToSky : nullptr,
                    request.settings.exposureEv, opaque, error))
                ReportDrawFailure(error, errorOut);
        }
        if (surface && !hdrSurface)
            DrawModel(session, *model, frame, *surface, request, errorOut);
    };
    if (!request.settings.fxaa || !DrawWithFxaa(request, drawScene))
        drawScene();
    if (model && request.style.wireframe == WireframeMode::Overlay)
    {
        GRenderDevice->SetRasterizerState(WireOverlayRasterizer);
        wireOverlay_->SetView(frame, request.settings);
        DrawTriangles(*wireOverlay_, session, *model, 0, model->scene.indices.size(), errorOut);
    }
    if (request.interactive && model && IRenderDevice::GetActiveType() != RendererType::Vulkan)
        DrawDirections(*model, frame, request, errorOut);

    return PreviewFrameResult{true, view, frame};
}

HRESULT SavePreviewPng(FramePixels& image, const std::filesystem::path& output)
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

} // namespace FbxViewer
