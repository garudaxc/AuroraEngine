#pragma once

#include "Core/stdheader.h"
#include "Resource/Texture.h"
#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

enum class TextureBlend
{
    Mix,
    Add,
    Multiply
};
enum class TextureShape
{
    Ring,
    Line,
    Box
};
enum class TextureOutput
{
    RGBA8,
    RGBA16F,
    R16F
};

class TextureGraph
{
public:
    class Node
    {
        friend class TextureGraph;
        std::weak_ptr<void> owner_;
        std::string name_;
    };

    TextureGraph();
    TextureGraph(TextureGraph&&) noexcept = default;
    TextureGraph& operator=(TextureGraph&&) noexcept = default;
    static TextureGraph FromJson(const std::string& text);
    static TextureGraph Load(const std::filesystem::path& file);

    Node Input(const std::string& slot);
    Node Noise(int frequency, unsigned offset = 0);
    Node FBM(int octaves, float gain = 0.5f, int frequency = 4, unsigned offset = 0);
    Node Voronoi(int frequency, float jitter = 1, bool edges = false, unsigned offset = 0);
    Node Gradient(float scale = 1, bool vertical = false);
    Node Stripes(int x, int y = 0);
    Node Tile(int columns, int rows, float gap = 0.03f, float stagger = 0.5f);
    Node Shape(TextureShape shape, float radius, float width);
    Node Scatter(int frequency, float radius, float stretch = 1, float angle = 0, unsigned offset = 0);
    Node Warp(Node source, Node field, float x, float y = 0);
    Node Transform(Node source, float sx, float sy, float dx = 0, float dy = 0);
    Node Levels(Node source, float low, float high, float exponent = 1);
    Node GradientMap(Node source, const std::vector<std::string>& colors);
    Node Invert(Node source);
    Node Channel(Node source, unsigned channel);
    Node Blend(Node base, Node layer, Node mask = {}, float strength = 1, TextureBlend mode = TextureBlend::Mix);
    Node Add(Node base, Node layer, float strength = 1);
    Node Multiply(Node base, Node layer, float strength = 1);
    Node NormalFromHeight(Node source, float strength = 2.0f, bool unorm = false, bool flipY = false);
    void Output(Node node);

    // Throws with node context on invalid input. No device is needed for validation.
    size_t Validate(bool tileable = false) const;
    std::string ToJson() const;
    // Reflect only the compiled output and its dependencies, excluding unused declarations.
    std::vector<std::string> RequiredInputs() const;
    const std::string& OutputName() const;
    bool IsScalarOutput() const;
    bool IsSignedNormalOutput() const;

private:
    friend class TextureGenerator;
    struct Data;
    std::shared_ptr<Data> data_;
    const std::string& Ref(const Node&) const;
    struct Spec;
    Node Append(Spec);
};

struct TextureGenParams
{
    unsigned width = 1024, height = 1024, seed = 0;
    bool tileable = false;
    bool measureGpu = false; // Timestamp profiling may wait for completion. Not part of the cache key.
    TextureOutput format = TextureOutput::RGBA8;
    std::map<std::string, std::shared_ptr<Texture>> inputs;
    void SetInput(const std::string& slot, std::shared_ptr<Texture> texture) { inputs[slot] = std::move(texture); }
};

struct TextureGenStats
{
    size_t dispatches = 0;
    size_t temporaryBytes = 0;
    bool cacheHit = false;
    double gpuMs = -1.0; // Unavailable when not profiled or timestamps are disjoint.
};

// Render thread only. Bind one precompiled pack per renderer. Call Invalidate
// after editing an input in place. Earlier results remain valid for their owners.
class TextureGenerator
{
public:
    explicit TextureGenerator(const std::filesystem::path& pack);
    ~TextureGenerator();
    std::shared_ptr<Texture> Generate(const TextureGraph&, const TextureGenParams& = {});
    void Invalidate(const std::shared_ptr<Texture>& input);
    void Clear();
    TextureGenStats LastStats() const;
    const std::filesystem::path& PackPath() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace Aurora
