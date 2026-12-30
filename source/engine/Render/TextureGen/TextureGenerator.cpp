#include "Core/stdheader.h"
#include "TexturePlan.h"
#include "Render/RHI/Renderer.h"
#include "Shader/ShaderAsset.h"
#include <stdexcept>

namespace Aurora
{
using namespace TextureGen;
namespace
{
using Image = std::shared_ptr<Texture>;

struct Format
{
    Surface::Format surface;
    const char* shader;
};

Format OutputFormat(TextureOutput output)
{
    switch (output)
    {
    case TextureOutput::RGBA8:
        return {Surface::FMT_R8G8B8A8, "texture-rgba8"};
    case TextureOutput::RGBA16F:
        return {Surface::FMT_A16B16G16R16F, "texture-rgba16f"};
    case TextureOutput::R16F:
        return {Surface::FMT_R16F, "texture-r16f"};
    }
    throw std::invalid_argument("invalid texture output format");
}

struct Entry
{
    std::string key;
    TextureGenParams params;
    Image output;
    bool Matches(const Plan& plan, const TextureGenParams& p) const
    {
        return key == plan.key && params.width == p.width && params.height == p.height && params.format == p.format &&
               params.seed == p.seed && params.tileable == p.tileable &&
               std::all_of(params.inputs.begin(), params.inputs.end(),
                           [&](const auto& binding)
                           {
                               auto it = p.inputs.find(binding.first);
                               return it != p.inputs.end() && it->second == binding.second;
                           });
    }
};

size_t Bytes(const Texture& texture)
{
    const auto& d = texture.GetDesc();
    return size_t(d.nWidth) * d.nHeight * Surface::GetStride(d.nFormat);
}
} // namespace

struct TextureGenerator::State
{
    explicit State(const std::filesystem::path& file) : pack(file)
    {
        if (file.empty())
            throw std::invalid_argument("TextureGen requires a precompiled shader pack");
    }
    std::filesystem::path pack;
    std::unique_ptr<IShaderAssetLibrary> assets;
    IRenderDevice* device = nullptr;
    uint64 generation = 0;
    std::map<TextureOutput, std::unique_ptr<GPUShaderObject>> shaders;
    std::list<Entry> cache;
    Image placeholder;
    std::vector<Image> pool;
    TextureGenStats stats;

    GPUShaderObject* Shader(TextureOutput format)
    {
        auto& obj = shaders[format];
        if (obj)
            return obj.get();
        std::string error;
        if (!assets)
            assets = OpenShaderAssets({}, pack, error);
        if (!assets)
            throw std::runtime_error("TextureGen pack: " + error);
        const auto id = OutputFormat(format).shader;
        auto asset = assets->Load(id, error);
        if (!asset || asset->pass != ComputePass)
            throw std::runtime_error(std::string(id) + ": " + error);
        const auto& cs = asset->compute;
        auto bound = [&](ShaderResourceKind kind, unsigned slot)
        {
            return std::any_of(cs.resources.begin(), cs.resources.end(),
                               [&](const ShaderResource& r) { return r.kind == kind && r.slot == slot; });
        };
        if (cs.buffers.size() != 1 || cs.buffers.front().slot != 0 || cs.buffers.front().size != sizeof(Params) ||
            cs.resources.size() != 5 || !bound(ShaderResourceKind::RWTexture2D, 0) ||
            !bound(ShaderResourceKind::Sampler, 0) || !bound(ShaderResourceKind::Texture, 0) ||
            !bound(ShaderResourceKind::Texture, 1) || !bound(ShaderResourceKind::Texture, 2))
            throw std::runtime_error(std::string(id) + ": incompatible texture shader layout");
        obj = device->CreateShaderStage(ShaderStage::Compute, id, cs.bytecode.data(), cs.bytecode.size());
        if (!obj)
            throw std::runtime_error(std::string(id) + ": cannot create shader");
        return obj.get();
    }

    Image Allocate(const TextureGenParams& params, TextureOutput format)
    {
        const auto out = OutputFormat(format);
        Texture::Desc d{params.width, params.height, 1, 1, out.surface, Surface::USAGE_DEFAULT, 0, 0};
        Image image = device->CreateComputeTexture(d);
        if (!image)
            throw std::runtime_error(std::string(out.shader) + ": cannot allocate writable texture");
        return image;
    }

    Image Execute(const Plan& plan, const TextureGenParams& p)
    {
        if (p.format == TextureOutput::R16F && !plan.steps.back().scalar)
            throw std::invalid_argument("R16F needs scalar data: select a Channel for a color output");
        std::vector<Texture*> values(plan.steps.size());
        for (size_t i = 0; i < plan.steps.size(); ++i)
        {
            const auto& step = plan.steps[i];
            if (step.params.op != Op::Input)
                continue;
            auto input = p.inputs.find(step.slot);
            if (input == p.inputs.end() || !input->second || input->second->GetType() != Texture::TP_2D)
                throw std::invalid_argument(step.name + ": expected 2D input " + step.slot);
            values[i] = input->second.get();
        }
        if (!placeholder)
        {
            const uint32 pixel = 0;
            Texture::Desc d{1, 1, 1, 1, Surface::FMT_R8G8B8A8, Surface::USAGE_DEFAULT, 0, 0};
            placeholder = device->CreateTexture2D(d, {&pixel, sizeof(pixel), sizeof(pixel)});
            if (!placeholder)
                throw std::runtime_error("TextureGen cannot create neutral input");
        }
        // Retain a scratch pool only for the current resolution. No output or external
        // input ever aliases it. Reuse is legal strictly AFTER the last consumer.
        if (!pool.empty() && (pool.front()->GetDesc().nWidth != p.width || pool.front()->GetDesc().nHeight != p.height))
            pool.clear();
        std::vector<size_t> busyUntil;
        std::vector<std::unique_ptr<GPUBuffer>> buffers;
        std::vector<TextureDispatch> batch;
        const TextureAddress address = p.tileable ? TextureAddress::Wrap : TextureAddress::Clamp;
        Image result;
        for (size_t i = 0; i < plan.steps.size(); ++i)
        {
            const auto& step = plan.steps[i];
            if (step.params.op == Op::Input)
                continue;
            const bool last = i + 1 == plan.steps.size();
            const auto format = last ? p.format : TextureOutput::RGBA16F;
            TextureDispatch pass;
            if (last)
            {
                result = Allocate(p, format);
                pass.output = result.get();
            }
            else
            {
                size_t slot = 0;
                while (slot < busyUntil.size() && busyUntil[slot] >= i)
                    ++slot;
                if (slot == busyUntil.size())
                    busyUntil.push_back(0);
                busyUntil[slot] = step.lastRead;
                if (slot == pool.size())
                    pool.push_back(Allocate(p, format));
                pass.output = pool[slot].get();
            }
            pass.shader = Shader(format);
            values[i] = pass.output;
            for (size_t k = 0; k < 3; ++k)
                pass.inputs[k] = k < step.sources.size() ? values[step.sources[k]] : placeholder.get();
            pass.sampler = {TextureFilter::Linear, address, address, address};
            Params constants = step.params;
            constants.seed += p.seed;
            constants.width = p.width;
            constants.height = p.height;
            GPUBufferDesc desc{sizeof(Params), 0, GPUBufferUsage::Immutable, GPU_BUFFER_BIND_CONSTANT};
            buffers.push_back(device->CreateBuffer(desc, &constants));
            if (!buffers.back())
                throw std::runtime_error(step.name + ": cannot allocate texture constants");
            pass.constants = buffers.back().get();
            pass.groupsX = (p.width + 7) / 8;
            pass.groupsY = (p.height + 7) / 8;
            batch.push_back(pass);
        }
        stats.temporaryBytes = busyUntil.empty() ? 0 : busyUntil.size() * Bytes(*pool.front());
        if (!device->DispatchTextures(batch.data(), batch.size(), p.measureGpu ? &stats.gpuMs : nullptr))
            throw std::runtime_error("TextureGen: failed to submit texture passes");
        stats.dispatches = batch.size();
        return result;
    }
};

TextureGenerator::TextureGenerator(const std::filesystem::path& pack) : state_(std::make_unique<State>(pack)) {}
TextureGenerator::~TextureGenerator() = default;
TextureGenStats TextureGenerator::LastStats() const { return state_->stats; }

const std::filesystem::path& TextureGenerator::PackPath() const { return state_->pack; }
void TextureGenerator::Clear() { state_ = std::make_unique<State>(state_->pack); }

void TextureGenerator::Invalidate(const std::shared_ptr<Texture>& input)
{
    state_->cache.remove_if(
        [&](const Entry& e)
        {
            for (const auto& binding : e.params.inputs)
                if (binding.second == input)
                    return true;
            return false;
        });
}

std::shared_ptr<Texture> TextureGenerator::Generate(const TextureGraph& graph, const TextureGenParams& p)
{
    if (!GRenderDevice || !GRenderDevice->SupportsCompute())
        throw std::runtime_error("Compute unavailable");
    if (state_->device != GRenderDevice || state_->generation != GRenderDevice->GetDeviceGeneration())
        Clear();
    auto& s = *state_;
    s.device = GRenderDevice;
    s.generation = GRenderDevice->GetDeviceGeneration();
    s.stats = {};
    if (!p.width || !p.height || p.width > 16384 || p.height > 16384)
        throw std::invalid_argument("TextureGen width and height must be 1..16384");
    const auto& plan = graph.data_->Compile(p.tileable);
    for (auto it = s.cache.begin(); it != s.cache.end(); ++it)
    {
        if (!it->Matches(plan, p))
            continue;
        s.cache.splice(s.cache.begin(), s.cache, it);
        s.stats.cacheHit = true;
        return it->output;
    }
    Image output = s.Execute(plan, p);
    // Only used slots affect the result or extend an external texture's lifetime.
    TextureGenParams bound = p;
    bound.inputs.clear();
    for (const auto& step : plan.steps)
        if (step.params.op == Op::Input)
            bound.inputs.emplace(step.slot, p.inputs.at(step.slot));
    s.cache.push_front({plan.key, std::move(bound), output});
    if (s.cache.size() > 128)
        s.cache.pop_back();
    // Limit retained outputs, not the lifetime of textures held by callers.
    size_t bytes = 0;
    for (auto it = s.cache.begin(); it != s.cache.end(); ++it)
    {
        bytes += Bytes(*it->output);
        if (bytes > 128u * 1024 * 1024)
        {
            s.cache.erase(it, s.cache.end());
            break;
        }
    }
    return output;
}
} // namespace Aurora
