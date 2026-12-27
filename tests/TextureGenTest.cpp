#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "Render/TextureGen/TextureGraph.h"
#include "Render/SceneDynamicRenderer.h"
#include "Render/FrameReadback.h"
#include "Shader/ShaderProgram.h"
#include "PlatformWin.h"
#include "FbxPreview.h"
#include "stb/stb_image.h"
#include <DirectXPackedVector.h>
#include <chrono>
#include <iostream>
#include <limits>

void CheckSurfacePlans();
void CheckSurfaceGpu(Aurora::TextureGenerator&,const std::filesystem::path&);

namespace
{
using namespace Aurora;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using DirectX::PackedVector::XMConvertHalfToFloat;

void Require(bool ok, const std::string& message)
{
    if (!ok)
        throw std::runtime_error(message);
}
template <class Fn> void Reject(Fn action)
{
    try
    {
        action();
    }
    catch (const std::exception&)
    {
        return;
    }
    throw std::runtime_error("expected invalid request to fail");
}
TextureGraph Rust()
{
    TextureGraph g;
    auto base = g.Input("metal");
    auto mask = g.FBM(6);
    auto rust = g.GradientMap(mask, {"#532B19", "#CE783C"});
    g.Output(g.Blend(base, rust, mask));
    return g;
}
const char* const Recipes[] = {"marble", "wood", "rock", "bricks",    "planks", "clouds",
                               "stars",  "fire", "rust", "scratches", "energy", "lightning"};

void CheckTextureRequests()
{
    using nlohmann::json;
    using namespace Aurora::MeshGen;
    const auto names = DescribeTextureSchema(false).at("operators");
    const auto schema = DescribeTextureSchema(true);
    Require(names.is_array() && names.size() == 21 && schema.at("operators").size() == names.size(), "operator count");
    for (const auto& name : names)
    {
        const auto& entry = schema.at("operators").at(name.get<std::string>());
        auto g = TextureGraph::FromJson(entry.at("example").dump());
        Require(g.Validate() > 0, "schema example " + name.dump());
    }
    const auto op = DescribeTextureSchema(false, {}, "FBM").at("operators");
    Require(op.size() == 1 && op.at("FBM").at("parameters").at("octaves").at("maximum") == 12, "op schema");
    const auto rust = DescribeTextureSchema(false, "rust").at("recipe");
    Require(rust.at("required_inputs") == json::array({"metal"}) && rust.at("graph").at("nodes").contains("oxide"),
        "recipe with missing input");
    std::size_t count = 0;
    std::string error;
    std::vector<std::string> inputs;
    Require(ValidateTextureGraphRequest({{"recipe", "rust"}}, true, count, error, &inputs) &&
        count == 4 && inputs == std::vector<std::string>{"metal"}, "external graph input dependency");
    json material = {{"textures", {{"base_color", "rust"}, {"roughness", "rust"}}}};
    json plans;
    Require(ValidateProceduralMaterials(material, error, &count, &inputs, &plans) &&
        plans.at("default").at("graph_dispatches") == 4 && inputs == std::vector<std::string>{"metal"},
        "deduplicated material inputs");
    material["textures"]["base_color"] = {{"graph", rust.at("graph")}, {"output_node", "oxide"}};
    material["textures"]["roughness"] = {{"recipe", "rust"}, {"output_node", "mask"}};
    Require(ValidateProceduralMaterials(material, error, &count, &inputs, &plans) &&
        plans.at("default").at("graph_dispatches") == 2 && inputs.empty(), "material output dependency pruning");
    material["textures"]["resolution"] = 128.5;
    Require(!ValidateProceduralMaterials(material, error), "fractional texture resolution");
    material = {{"shared_graph", schema.at("material").at("shared_graph_example")}};
    Require(ValidateProceduralMaterials(material, error, &count, &inputs, &plans) &&
        plans.at("default").at("graph_dispatches") == 6 && inputs.empty(), "rock shared graph");
    material["shared_graph"]["resolution"] = 2049;
    Require(!ValidateProceduralMaterials(material, error), "shared graph resolution budget");
    Reject([] { DescribeTextureSchema(false, "../rock"); });
    Reject([] { DescribeTextureSchema(false, {}, "Missing"); });

    json request = {{"recipe", "rust"}, {"graph_node", "oxide"}, {"uv", {{0.0, 1.0}}}};
    auto preview = ParseTexturePreview(request);
    Require(ValidateTextureGraphRequest(request, true, count, error, &inputs) &&
        count == 2 && inputs.empty(), "preview vs validation");
    Require(preview.graph.OutputName() == "oxide" && preview.graph.Validate() == 2 &&
        preview.graph.RequiredInputs().empty() && preview.graph.IsScalarOutput(), "pruned rust preview");
    Require(preview.params.width == 256 && preview.params.height == 256 && preview.params.seed == 42 &&
        !preview.params.tileable && preview.uv.size() == 1, "preview defaults");
    request.erase("recipe");
    request["graph"] = rust.at("graph");
    Require(ParseTexturePreview(request).graph.ToJson() == preview.graph.ToJson(), "recipe vs inline preview");
    for (const auto& bad : std::vector<json>{{{"graph_node", "missing"}}, {{"recipe", "rust"}},
            {{"resolution", 0}}, {{"height", 2049}}, {{"width", 1.25}}, {{"seed", -1}}, {{"seed", 4294967296ULL}},
            {{"tileable", 1}}, {{"measure_gpu", "true"}}, {{"graph", "invalid"}}, {{"graph_node", false}},
            {{"uv", {{0.0, std::numeric_limits<double>::infinity()}}}}, {{"path", std::string("x\0.png", 6)}},
            {{"channel", "xy"}}, {{"uv", {{0.2, 2.0}}}}, {{"uv", json::array()}}, {{"path", "invalid.txt"}}})
    {
        json q = request;
        q.update(bad);
        Reject([&] { ParseTexturePreview(q); });
    }
    request.erase("uv");
    Reject([&] { ParseTexturePreview(request); });
    request["path"] = "normal.png";
    request.erase("graph_node");
    request["graph"] = schema.at("operators").at("NormalFromHeight").at("example");
    Require(ParseTexturePreview(request).params.format == TextureOutput::RGBA16F, "signed output precision");
}

void CheckTexturePreview(TextureGenerator& gen, const fs::path& dir)
{
    using nlohmann::json;
    SceneDynamicRenderer renderer;
    renderer.SetTextureGenerator(&gen);
    const auto path = dir / "preview-oxide.png";
    json request = {{"recipe", "rust"}, {"graph_node", "oxide"}, {"path", path.u8string()},
        {"width", 33}, {"height", 65}, {"uv", {{0.0, 0.0}, {1.0, 1.0}}}};
    json result;
    std::string error;
    if (!renderer.PreviewTexture(request, result, error))
        throw std::runtime_error(error);
    Require(result.at("dispatches") == 2 && !result.at("cache_hit").get<bool>() && result.at("temporary_bytes") > 0,
        "preview actual dispatches");
    Require(result.at("samples").at(1).at("pixel") == json::array({32, 64}), "UV edge samples");
    std::ifstream image(path, std::ios::binary);
    std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(image), std::istreambuf_iterator<char>()};
    int w = 0, h = 0, n = 0;
    auto* rgba = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &n, 4);
    Require(rgba && w == 33 && h == 65, "preview PNG");
    const auto red = rgba[(w * h - 1) * 4];
    stbi_image_free(rgba);
    Require(std::abs(result.at("samples").at(1).at("rgba").at(0).get<double>() * 255.0 - red) < 0.5,
        "preview pixel and PNG disagree");
    request.erase("path");
    Require(renderer.PreviewTexture(request, result, error) && result.at("cache_hit").get<bool>() &&
        result.at("dispatches") == 0, "preview cache");
    request.erase("graph_node");
    Require(!renderer.PreviewTexture(request, result, error) && error.find("metal") != std::string::npos,
        "missing external texture reported");
}

void CheckGraph(const fs::path& dir)
{
    CheckTextureRequests();
    CheckSurfacePlans();
    for (const auto* name : Recipes)
    {
        auto g = TextureGraph::Load(dir / (std::string(name) + ".json"));
        Require(g.Validate() > 0 && g.Validate() == TextureGraph::FromJson(g.ToJson()).Validate(), "roundtrip");
    }
    Require(Rust().Validate() == 3, "shared subgraph");
    auto g = TextureGraph::FromJson(
        R"({"nodes":{"a":{"op":"Invert","source":"z"},"unused":{"op":"Noise"},"z":{"op":"Noise"}},"output":"a"})");
    Require(g.Validate() == 2, "forward reference and dead branch");
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"a":{"op":"Invert","source":"a"}},"output":"a"})"); });
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"a":{"op":"Invert","source":"b"}},"output":"a"})"); });
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"a":{"op":"Noise","op":"FBM"}},"output":"a"})"); });
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"a":{"op":"unknown"}},"output":"a"})"); });
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"a":{"op":"FBM","gain":1.1}},"output":"a"})"); });
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"a":{"op":"Noise"}},"output":"missing"})"); });
    Reject(
        []
        {
            TextureGraph a, b;
            a.Output(b.Noise(3));
        });
    Reject(
        []
        {
            TextureGraph a;
            a.Output(a.Tile(7, 3));
            a.Validate(true);
        });
    Reject(
        []
        {
            TextureGraph a;
            a.Output(a.FBM(0));
            a.Validate();
        });
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"a":{"op":"Voronoi","edges":1}},"output":"a"})"); });
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"a":{"op":"Gradient","vertical":"no"}},"output":"a"})"); });
    Reject([] { TextureGenerator gen({}); });

    // NormalFromHeight validation & roundtrip
    {
        TextureGraph nrm;
        auto h = nrm.Tile(5, 10, 0.045f);
        nrm.Output(nrm.NormalFromHeight(h, 3.0f, false, false));
        Require(nrm.Validate(true) == 2, "normal from height tileable");
        Require(TextureGraph::FromJson(nrm.ToJson()).Validate(true) == 2, "normal from height roundtrip");
    }
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"h":{"op":"Noise"},"n":{"op":"NormalFromHeight","source":"h","strength":-1}},"output":"n"})"); });
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"h":{"op":"Noise"},"n":{"op":"NormalFromHeight","source":"h","strength":65}},"output":"n"})"); });
    Reject([] { TextureGraph::FromJson(R"({"nodes":{"h":{"op":"Noise"},"n":{"op":"NormalFromHeight","source":"h","mode":"bad"}},"output":"n"})"); });
}

std::vector<uint8> Pixels(Texture& t)
{
    const auto& d = t.GetDesc();
    std::vector<uint8> data(size_t(d.nWidth) * d.nHeight * Surface::GetStride(d.nFormat));
    Require(GRenderDevice->ReadTexture2D(t, data.data(), data.size()), "readback failed");
    return data;
}

void CheckNormalFromHeight(TextureGenerator& gen)
{
    TextureGenParams p;
    p.width = p.height = 64;
    p.tileable = false;

    // Increasing horizontal ramp (+ds > 0, dt == 0): normal must tilt toward -X (nx < 0, |ny| ~ 0, nz > 0).
    {
        TextureGraph g;
        g.Output(g.NormalFromHeight(g.Gradient(1.0f, false), 4.0f, false, false));
        p.format = TextureOutput::RGBA16F;
        auto out = gen.Generate(g, p);
        auto data = Pixels(*out);
        const size_t idx = (32u * p.width + 32u) * 8u;
        uint16 h[4]{};
        std::memcpy(h, data.data() + idx, sizeof(h));
        const float nx = XMConvertHalfToFloat(h[0]);
        const float ny = XMConvertHalfToFloat(h[1]);
        const float nz = XMConvertHalfToFloat(h[2]);
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        Require(std::abs(len - 1.0f) < 0.02f, "normal signed length");
        Require(nx < -0.05f && std::abs(ny) < 0.02f && nz > 0.5f, "normal signed horizontal ramp direction");
    }
    // Increasing vertical ramp (ds == 0, +dt > 0): flip_y=false gives ny > 0; flip_y=true gives ny < 0.
    for (bool flipY : {false, true})
    {
        TextureGraph g;
        g.Output(g.NormalFromHeight(g.Gradient(1.0f, true), 4.0f, true, flipY));
        p.format = TextureOutput::RGBA8;
        auto out = gen.Generate(g, p);
        auto data = Pixels(*out);
        const size_t idx = (32u * p.width + 32u) * 4u;
        const float nx = data[idx + 0] / 255.0f * 2.0f - 1.0f;
        const float ny = data[idx + 1] / 255.0f * 2.0f - 1.0f;
        const float nz = data[idx + 2] / 255.0f * 2.0f - 1.0f;
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        Require(std::abs(len - 1.0f) < 0.03f, "normal unorm length");
        Require(std::abs(nx) < 0.03f && nz > 0.5f, "normal unorm vertical ramp axis");
        Require(flipY ? (ny < -0.05f) : (ny > 0.05f), "normal unorm flip_y sign");
    }
    // R16F must reject NormalFromHeight (non-scalar output).
    {
        TextureGraph g;
        g.Output(g.NormalFromHeight(g.Gradient(1.0f, false), 2.0f));
        p.format = TextureOutput::R16F;
        Reject([&] { gen.Generate(g, p); });
    }
}

void CheckMaterial(Texture& input, const fs::path& graphicsPack)
{
    std::string error;
    auto assets = OpenShaderAssets({}, graphicsPack, error);
    ShaderProgram program;
    CVertexFactory factory;
    factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 1});
    factory.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_COLOR, 0});
    factory.mStride = 14 * sizeof(float);
    CGeometry triangle(3, 1);
    const float positions[] = {-1, 1, 0.5f, 3, 1, 0.5f, -1, -3, 0.5f};
    const float uv[] = {0, 0, 2, 0, 0, 2};
    const uint32 indices[] = {0, 1, 2};
    std::memcpy(triangle.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), positions, sizeof(positions));
    std::memset(triangle.AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3), 0, 9 * sizeof(float));
    std::memcpy(triangle.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), uv, sizeof(uv));
    std::memset(triangle.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2), 0, sizeof(uv));
    std::memset(triangle.AddStream(Vertex::USAGE_COLOR, Vertex::TYPE_FLOAT4), 0, 12 * sizeof(float));
    std::memcpy(triangle.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), indices, sizeof(indices));
    auto& device = *GRenderDevice;
    auto geometry = device.CreateGeometryBuffer(&triangle, &factory, GeometryBufferDesc{true, false});
    if (!geometry || !assets || !program.Create(assets->Load("preview-unlit", error), error) ||
        !program.Prepare(factory))
        throw std::runtime_error("material setup " + error);
    auto view = program.MakeParameters(ShaderScope::View);
    auto draw = program.MakeParameters(ShaderScope::Draw);
    auto mat = program.MakeParameters(ShaderScope::Material);
    const SamplerDesc sampler{TextureFilter::Point};
    Require(view.Set(program.Find(ShaderScope::View, "ViewProjection"), Matrix4f::IDENTITY) &&
                draw.Set(program.Find(ShaderScope::Draw, "World"), Matrix4f::IDENTITY) &&
                draw.Set(program.Find(ShaderScope::Draw, "NormalTransform"), Matrix4f::IDENTITY) &&
                mat.Set(program.Find(ShaderScope::Material, "BaseColor"), Vector4f(1, 1, 1, 1)) &&
                mat.Set(program.Find(ShaderScope::Material, "DisplayPattern"), 1.f) &&
                mat.SetTexture(program.FindShaderResource(ShaderValueType::Texture2D, "BaseTexture"), &input) &&
                mat.SetSampler(program.FindShaderResource(ShaderValueType::Sampler, "BaseSampler"), &sampler),
            "material binding");
    uint w, h;
    device.GetFrameBufferSize(w, h);
    device.SetViewport(0, 0, w, h);
    device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER | IRenderDevice::CLEAR_FRAME_BUFFER, Color::BLACK);
    const RenderOperator op(geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &factory);
    FramePixels frame;
    Require(device.SetRasterizerState({false, CullMode::None, FillMode::Solid}) && program.Draw(op, view, mat, draw) &&
                ReadRenderFrame(frame),
            "material draw");
    size_t row = size_t(frame.height / 2) * frame.width;
    Require(frame.rgba[(row + frame.width / 4) * 4] + 25 < frame.rgba[(row + 3 * frame.width / 4) * 4],
            "gradient not sampled by material");
}

void CheckFormats(TextureGenerator& gen, const fs::path& graphicsPack)
{
    TextureGenParams p;
    p.width = 513;
    p.height = 257;
    TextureGraph g;
    g.Output(g.Gradient(2));
    for (auto format : {TextureOutput::RGBA8, TextureOutput::RGBA16F, TextureOutput::R16F})
    {
        p.format = format;
        auto out = gen.Generate(g, p);
        Require(gen.LastStats().dispatches == 1, "format cache");
        auto expected = format == TextureOutput::RGBA8
                            ? Surface::FMT_R8G8B8A8
                            : (format == TextureOutput::R16F ? Surface::FMT_R16F : Surface::FMT_A16B16G16R16F);
        Require(out->GetDesc().nFormat == expected, "format");
        CheckMaterial(*out, graphicsPack);
        auto pixels = Pixels(*out);
        size_t stride = Surface::GetStride(expected);
        for (unsigned y : {0u, 128u, 256u})
            for (unsigned x : {0u, 256u, 512u})
            {
                const auto* raw = pixels.data() + (y * p.width + x) * stride;
                float value = (x + 0.5f) * 2.f / p.width;
                uint16 half;
                std::memcpy(&half, raw, 2);
                float actual = stride == 4 ? raw[0] / 255.f : XMConvertHalfToFloat(half);
                Require(std::abs(actual - (stride == 4 ? std::min(value, 1.f) : value)) < 0.005f,
                        "format gradient bounds");
            }
    }
}

std::shared_ptr<Texture> Metal(uint8 bias)
{
    Texture::Desc d{128, 128, 1, 1, Surface::FMT_R8G8B8A8, Surface::USAGE_DEFAULT, 0, 0};
    std::vector<uint8> pixels(128 * 128 * 4);
    for (unsigned i = 0; i < 128 * 128; ++i)
    {
        auto v = uint8(bias + ((i * 317u ^ (i / 128 * 117u)) % 19));
        pixels[4 * i] = v;
        pixels[4 * i + 1] = v + 8;
        pixels[4 * i + 2] = v + 11;
        pixels[4 * i + 3] = 255;
    }
    return GRenderDevice->CreateTexture2D(d, {pixels.data(), pixels.size(), 128 * 4});
}

void CheckCache(TextureGenerator& gen)
{
    auto g = Rust();
    TextureGenParams p;
    p.width = p.height = 128;
    Reject([&] { gen.Generate(g, p); });
    auto metal = Metal(50);
    p.SetInput("metal", metal);
    auto first = gen.Generate(g, p);
    Require(gen.LastStats().dispatches == 3 && gen.LastStats().temporaryBytes == 128 * 128 * 16, "shared mask");
    Require(first == gen.Generate(g, p) && gen.LastStats().cacheHit && !gen.LastStats().dispatches, "cache hit");
    auto unrelated = Metal(120);
    p.SetInput("unused", unrelated);
    Require(gen.Generate(g, p) == first, "unused binding");
    gen.Invalidate(unrelated);
    Require(gen.Generate(g, p) == first, "unrelated invalidation");
    gen.Invalidate(metal);
    gen.Invalidate(metal);
    auto next = gen.Generate(g, p);
    Require(first != next && gen.LastStats().dispatches == 3 && Pixels(*first) == Pixels(*next), "invalidation");
    p.SetInput("metal", Metal(140));
    Require(Pixels(*first) != Pixels(*gen.Generate(g, p)), "replace external texture");
    p.seed = 123;
    auto fromCode = gen.Generate(g, p);
    Require(!gen.LastStats().cacheHit, "seed");
    auto json = TextureGraph::FromJson(R"({"output":"result","nodes":{
        "result":{"op":"Blend","base":"base","layer":"rust","mask":"mask"},
        "rust":{"op":"GradientMap","source":"mask","colors":["#532B19","#CE783C"]},
        "base":{"op":"Input","slot":"metal"},"mask":{"op":"FBM","octaves":6}}})");
    Require(Pixels(*fromCode) == Pixels(*gen.Generate(json, p)), "C++ and JSON differ");
    p.format = TextureOutput::R16F;
    Reject([&] { gen.Generate(g, p); });
    TextureGraph channel;
    channel.Output(channel.Channel(channel.Input("metal"), 1));
    auto single = Pixels(*gen.Generate(channel, p));
    uint16 half;
    std::memcpy(&half, single.data(), 2);
    Require(std::abs(XMConvertHalfToFloat(half) - 148.0f / 255.f) < 0.001f, "select green as R16F");
}

bool Selected(const std::string& name, unsigned size)
{
    return size == 1024 || name == "marble" || name == "clouds" || name == "rust";
}

void CompareBackends(const fs::path& root)
{
    std::ofstream csv(root / "comparison.csv");
    Require(csv.good(), "open comparison.csv");
    csv << "image,max_error,mean_absolute_error,different_channels\n";
    for (unsigned size : {1024u, 2048u})
        for (const std::string name : Recipes)
        {
            if (!Selected(name, size))
                continue;
            const auto file = name + "-" + std::to_string(size) + ".png";
            auto read = [&](const char* backend)
            {
                std::ifstream in(root / backend / file, std::ios::binary | std::ios::ate);
                const auto length = in.tellg();
                Require(length > 0 && length < 32000000, "read " + file);
                std::vector<uint8> data(static_cast<size_t>(length));
                in.seekg(0);
                in.read(reinterpret_cast<char*>(data.data()), length);
                int w = 0, h = 0, n = 0;
                std::unique_ptr<uint8, decltype(&stbi_image_free)> pixels(
                    stbi_load_from_memory(data.data(), int(data.size()), &w, &h, &n, 4), &stbi_image_free);
                Require(pixels && w == int(size) && h == int(size), "decode " + file);
                return pixels;
            };
            auto dx = read("dx11"), vk = read("vulkan");
            unsigned maximum = 0, different = 0;
            uint64 sum = 0;
            for (size_t i = 0; i < 4 * size * size; ++i)
            {
                unsigned delta = std::abs(int(dx.get()[i]) - vk.get()[i]);
                sum += delta;
                maximum = std::max(maximum, delta);
                different += delta != 0;
            }
            const double mae = double(sum) / (4 * size * size);
            csv << file << ',' << maximum << ',' << mae << ',' << different << std::endl;
            Require(mae < 0.05 && maximum <= 16, "backend mismatch " + file);
        }
}

void Examples(TextureGenerator& gen, const fs::path& recipes, const fs::path& output)
{
    fs::create_directories(output);
    std::ofstream csv(output / "metrics.csv");
    Require(csv.good(), "open metrics.csv");
    csv << "recipe,size,dispatches,scratch_bytes,gpu_ms,generate_ms,readback_complete_ms,cache_us,recompute_ms,gpu_"
           "median_ms\n";
    const auto metal = Metal(92);
    for (unsigned size : {1024u, 2048u})
        for (const std::string name : Recipes)
        {
            if (!Selected(name, size))
                continue;
            TextureGenParams p;
            p.width = p.height = size;
            p.seed = 42;
            p.measureGpu = true;
            p.tileable = name != "fire";
            if (name == "rust")
                p.SetInput("metal", metal);
            auto g = TextureGraph::Load(recipes / (name + ".json"));
            auto start = Clock::now();
            auto image = gen.Generate(g, p);
            auto submitted = Clock::now();
            auto stats = gen.LastStats();
            auto data = Pixels(*image);
            auto ready = Clock::now();
            auto cached = gen.Generate(g, p);
            auto hit = Clock::now();
            Require(cached == image && gen.LastStats().cacheHit && gen.LastStats().dispatches == 0, "cache " + name);
            // First dispatch above warms the pipeline and scratch pool. Force five
            // further misses to time real work, independent of PNG/readback time.
            auto ms = [](Clock::duration t) { return std::chrono::duration<double, std::milli>(t).count(); };
            std::array<double, 5> wall{}, gpu{};
            for (size_t trial = 0; trial < gpu.size(); ++trial)
            {
                if (name == "rust")
                    gen.Invalidate(metal);
                else
                    ++p.seed;
                auto begin = Clock::now();
                auto regenerated = gen.Generate(g, p);
                wall[trial] = ms(Clock::now() - begin);
                auto profile = gen.LastStats();
                Require(!profile.cacheHit && profile.dispatches == stats.dispatches, "regenerate " + name);
                gpu[trial] = profile.gpuMs;
            }
            std::sort(wall.begin(), wall.end());
            std::sort(gpu.begin(), gpu.end());
            csv << name << ',' << size << ',' << stats.dispatches << ',' << stats.temporaryBytes << ',' << stats.gpuMs
                << ',' << ms(submitted - start) << ',' << ms(ready - start) << ',' << ms(hit - ready) * 1000 << ','
                << wall[2] << ',' << (gpu[0] < 0 ? -1.0 : gpu[2]) << std::endl;
            std::cout << name << " " << size << "x" << size << " passes=" << stats.dispatches << std::endl;
            uint8 low = 255, high = 0;
            double seam = 0, internal = 0;
            for (size_t i = 0; i < data.size(); i += 4)
            {
                low = std::min(low, data[i]);
                high = std::max(high, data[i]);
                if (name == "clouds")
                {
                    auto x = i / 4 % size, y = i / 4 / size;
                    (x ? internal : seam) += std::abs(int(data[i]) - data[x ? i - 4 : i + 4 * (size - 1)]);
                    (y ? internal : seam) +=
                        std::abs(int(data[i]) - data[y ? i - 4 * size : i + 4 * size * (size - 1)]);
                }
            }
            Require(high > low + 4, "flat output " + name);
            if (name == "clouds")
            {
                std::cout << "clouds seam vs interior: " << seam * (size - 1) / internal << std::endl;
                Require(seam * (size - 1) < 4 * internal, "nonperiodic clouds");
            }
            for (size_t i = 0; i < data.size(); ++i)
                if (i % 4 != 3)
                {
                    const float c = data[i] / 255.f;
                    data[i] = uint8(
                        std::lround(255 * (c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f)));
                }
            FramePixels frame{size, size, std::move(data)};
            std::string error;
            if (!FbxViewer::SavePreviewPng(frame, output / (name + "-" + std::to_string(size) + ".png"), error))
                throw std::runtime_error("PNG: " + error);
        }
}
} // namespace
int wmain(int argc, wchar_t** argv)
{
    try
    {
        if (argc < 3)
            return 2;
        if (std::wstring_view(argv[1]) == L"compare")
        {
            CompareBackends(argv[2]);
            return 0;
        }
        CheckGraph(argv[2]);
        if (std::wstring_view(argv[1]) == L"cpu")
            return 0;
        if (argc != 6)
            return 2;
        const bool vk = std::wstring_view(argv[1]) == L"vulkan";
        const auto pack = fs::path(argv[3]) / (vk ? "texturegen.vulkan.shaderpack" : "texturegen.shaderpack");
        const auto graphics = fs::path(argv[4]) / (vk ? "fbxviewer.vulkan.shaderpack" : "fbxviewer.shaderpack");
        struct App final : Application
        {
            App() : Application("TextureGenTest") {}
            void OnConfigureStartup() override
            {
                if (std::getenv("GA_TEST_VK_VALIDATION"))
                    GetCommandSystem().SetCVarText("r.Vulkan.ValidationLayer", "true", CVarSource::Code);
            }
            bool OnInitApp() override { return true; }
        } app;
        WindowsApplicationOptions options;
        options.width = 128;
        options.height = 96;
        options.rendererOverride = vk ? RendererType::Vulkan : RendererType::DirectX11;
        options.captureFrame = [&]
        {
            try
            {
                Require(IRenderDevice::GetActiveType() == options.rendererOverride, "renderer mismatch");
                Reject(
                    [&]
                    {
                        TextureGenerator missing(pack.parent_path() / "missing.shaderpack");
                        TextureGraph g;
                        g.Output(g.Gradient());
                        missing.Generate(g);
                    });
                TextureGenerator gen(pack);
                CheckFormats(gen, graphics);
                CheckNormalFromHeight(gen);
                CheckCache(gen);
                CheckTexturePreview(gen, argv[5]);
                CheckSurfaceGpu(gen,argv[5]);
                Examples(gen, argv[2], argv[5]);
                TextureGraph graph;
                graph.Output(graph.Stripes(7));
                auto previous = gen.Generate(graph);
                auto pixels = Pixels(*previous);
                GRenderDevice->Shutdown();
                Require(IRenderDevice::CreateDevice(*options.rendererOverride, CPlatform::MainScreen) != nullptr,
                        "device recreation");
                Require(GetEngine()->GetRenderer() == GRenderDevice, "stale engine renderer");
                auto fresh = gen.Generate(graph);
                Require(!gen.LastStats().cacheHit && fresh != previous && Pixels(*fresh) == pixels,
                        "stale texture cache");
                return true;
            }
            catch (const std::exception& e)
            {
                std::cerr << e.what() << std::endl;
                return false;
            }
        };
        return RunWindowsApplication("", options);
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << std::endl;
        return 1;
    }
}
