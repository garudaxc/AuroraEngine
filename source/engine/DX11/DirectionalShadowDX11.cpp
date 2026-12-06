#include "Core/stdheader.h"
#include "DX11/DirectionalShadowDX11.h"
#include "DX11/DepthPassDX11.h"

namespace Aurora
{
extern ID3D11Device* D3D11Device;
extern ID3D11DeviceContext* ImmediateContext;

namespace
{
// A 3x3 point kernel can reach 1.5 texels along each axis from the receiver.
// The DX11 rasterizer descriptor stores the slope bias in thousandths.
constexpr RasterizerDesc ShadowRasterizer{false, CullMode::None, FillMode::Solid, 2, 3000};

bool CanCast(const ShadowCasterDraw& caster)
{
    const auto& draw = caster.draw;
    return draw.GeometryBuffer && draw.mVertexFactory && draw.IndexCount > 0 &&
        (draw.PrimType == RenderOperator::PT_TRIANGLELIST || draw.PrimType == RenderOperator::PT_TRIANGLESTRIP);
}
} // namespace

struct DirectionalShadowPassDX11::Resources
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    std::shared_ptr<const ShaderAssetDX11> asset;
    std::unique_ptr<SampledDepthTargetDX11> depth;
    ShaderProgramDX11 program;
    ShaderProgramDX11::Parameters view, material, object;
    ShaderProgramDX11::Parameter lightProjection, world;
};

DirectionalShadowPassDX11::DirectionalShadowPassDX11() = default;
DirectionalShadowPassDX11::~DirectionalShadowPassDX11() = default;

void DirectionalShadowPassDX11::Reset()
{
    resources_.reset();
}

DirectionalShadowFrameDX11 DirectionalShadowPassDX11::Render(
    const std::shared_ptr<const ShaderAssetDX11>& casterShader, const AABB& sceneBounds,
    const Vector3f& directionToLight, const ShadowCasterDraw* casters, size_t count, std::string& error)
{
    error.clear();
    DirectionalShadowFrameDX11 frame;
    if (!casters || !count || !FitDirectionalShadow(sceneBounds, directionToLight, MapSize, frame.worldToClip))
        return {};

    const auto* end = casters + count;
    const auto* first = std::find_if(casters, end, CanCast);
    if (first == end)
        return {};
    if (!D3D11Device || !ImmediateContext || !casterShader || casterShader->pass != ShadowCasterPassDX11)
    {
        error = "The DX11 shadow pass requires a device and a ShadowCaster Shader.";
        return {};
    }

    if (!resources_ || resources_->device.Get() != D3D11Device || resources_->asset != casterShader)
    {
        auto next = std::make_unique<Resources>();
        next->device = D3D11Device;
        next->asset = casterShader;
        next->depth = SampledDepthTargetDX11::Create(MapSize, error);
        if (!next->depth || !next->program.Create(casterShader, error))
            return {};
        next->view = next->program.MakeParameters(ShaderScopeDX11::View);
        next->material = next->program.MakeParameters(ShaderScopeDX11::Material);
        next->object = next->program.MakeParameters(ShaderScopeDX11::Draw);
        next->lightProjection = next->program.Find(ShaderScopeDX11::View, "ShadowWorldToClip");
        next->world = next->program.Find(ShaderScopeDX11::Draw, "World");
        if (!next->view.Set(next->lightProjection, frame.worldToClip) ||
            !next->object.Set(next->world, Matrix4f::IDENTITY))
        {
            error = "Invalid DX11 ShadowCaster matrix parameters.";
            return {};
        }
        resources_ = std::move(next);
    }

    auto& data = *resources_;
    data.view.Set(data.lightProjection, frame.worldToClip);
    {
        const ScopedDepthPassDX11 depthPass(*data.depth);
        if (!GRenderDevice->SetRasterizerState(ShadowRasterizer))
        {
            error = "Could not set the DX11 shadow rasterizer state.";
            return {};
        }
        for (const auto* caster = first; caster != end; ++caster)
        {
            if (!CanCast(*caster))
                continue;
            data.object.Set(data.world, caster->world);
            if (!data.program.Draw(caster->draw, data.view, data.material, data.object))
            {
                error = "Could not submit a DX11 shadow caster draw.";
                return {};
            }
        }
    }
    frame.depth = data.depth.get();
    return frame;
}

void DirectionalShadowReceiverDX11::Find(const ShaderProgramDX11& program)
{
    enabled_ = program.Find(ShaderScopeDX11::View, "ShadowEnabled");
    worldToClip_ = program.Find(ShaderScopeDX11::View, "ShadowWorldToClip");
    texture_ = program.FindShaderResource(ShaderValueType::Texture2D, "DirectionalShadowMap");
}

bool DirectionalShadowReceiverDX11::Apply(ShaderProgramDX11::Parameters& view,
    ShaderProgramDX11::Parameters& material, const DirectionalShadowFrameDX11& frame) const
{
    return !*this || (view.Set(enabled_, frame ? 1.0f : 0.0f) &&
        view.Set(worldToClip_, frame.worldToClip) && material.SetTexture(texture_, frame.depth));
}

} // namespace Aurora
