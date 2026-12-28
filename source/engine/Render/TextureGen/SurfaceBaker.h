#pragma once
#include "SurfaceArchive.h"
#include <memory>

namespace Aurora
{
class Texture;

namespace TextureGen
{
struct MarkingPage;
struct PendingArchive;
struct SurfaceImage
{
    ImageSize size;
    std::string key;
    std::shared_ptr<Texture> texture;
    uint64_t bytes = 0;
};
using ImageSet = std::array<std::shared_ptr<const SurfaceImage>, MapCount>;

struct BakedSurface
{
    std::string key;
    uint32_t edge = 0;
    ImageSet images;
    Texture* Get(Map map) const
    {
        auto& image = images[size_t(map)];
        return image ? image->texture.get() : nullptr;
    }
};
struct SurfaceTicket
{
    std::shared_ptr<const SurfacePlan> target;
    std::shared_ptr<const BakedSurface> visible;
    std::string error, source = "gpu";
    nlohmann::json failure;
    uint64_t waitFrames = 0;
    uint64_t revision = 0, generation = 0;
    size_t cacheHits = 0, dispatches = 0, graph = 0, packs = 0, mips = 0, previewDispatches = 0;
    std::string archiveWarning;
    uint64_t fileBytes=0,uploadBytes=0;
    double ioMs=0;
    uint64_t temporaryBytes = 0;
    double cpuMs=0,gpuMs=0;
    uint64_t gpuSamples=0,gpuPending=0;
    bool Ready() const { return visible && target->key == visible->key; }
    bool Finished() const { return Ready() || !error.empty(); }
    nlohmann::json Describe() const;

private:
    friend class SurfaceBaker;
    struct Job;
    std::shared_ptr<Job> job;
    std::shared_ptr<PendingArchive> lookup;
    bool checkedArchive=false;
    bool previewAllowed = true;
    float priority = 0;
    uint64_t lastSeen = 0, queuedAt = 0;
};

struct SurfaceSettings
{
    uint64_t maxBytes = 512ull << 20;
    uint64_t idleBytes = 128ull << 20;
    uint32_t maxDispatches = 8;
    uint32_t previewEdge = 128;
    uint32_t tileEdge = 512;
    uint64_t maxUploadBytes=8ull<<20;
    SurfaceStorage storage;
    double targetMs=2.0;
    bool progressive = true;
    bool archiveOnly = false;
    int failAfter = -1; // Development-only transaction fault injection.
};

// Render-thread scheduler. An unfinished set is never published. A client can
// keep drawing its previous set until the ticket has a complete replacement.
class SurfaceBaker
{
public:
    explicit SurfaceBaker(const std::filesystem::path& pack);
    ~SurfaceBaker();
    using Ticket = std::shared_ptr<SurfaceTicket>;
    Ticket Request(std::shared_ptr<const SurfacePlan> plan, bool allowPreview = true);
    Ticket BakeNow(std::shared_ptr<const SurfacePlan> plan);
    nlohmann::json Save(std::shared_ptr<const SurfacePlan> plan,const std::filesystem::path& directory,bool prewarm);
    std::shared_ptr<Texture> UploadMarkings(const MarkingPage& page);
    void Touch(const Ticket& ticket, float distance);
    void Advance();
    std::vector<uint8_t> Read(const BakedSurface& surface, Map map, uint32_t mip);
    nlohmann::json Stats() const;
    void Configure(const SurfaceSettings& settings, bool retry, bool clearCache);
    SurfaceSettings Settings() const;
private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace TextureGen
} // namespace Aurora
