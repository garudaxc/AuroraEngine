#include "Core/stdheader.h"
#include "SurfaceBaker.h"
#include "MarkingAtlas.h"
#include "Render/RHI/Renderer.h"
#include "Resource/Ktx2Loader.h"
#include "Shader/ShaderAsset.h"
#include <chrono>
#include <future>
#include <stdexcept>

namespace Aurora::TextureGen
{
using nlohmann::json;
namespace
{
using Image = std::shared_ptr<const SurfaceImage>;
using Clock = std::chrono::steady_clock;

struct SurfaceAllocationError : std::runtime_error
{
    json failure;
    SurfaceAllocationError(const char* code, uint64_t need, uint64_t used, uint64_t limit,
        const std::string& detail = {})
        : std::runtime_error(std::string(code) + ": need " + std::to_string(need) +
              " bytes, available " + std::to_string(limit - (std::min)(limit, used)) +
              ", in use " + std::to_string(used) + ", limit " + std::to_string(limit) + detail),
          failure{{"code", code}, {"required_bytes", need}, {"used_bytes", used},
              {"available_bytes", limit - (std::min)(limit, used)}, {"budget_bytes", limit}}
    {
    }
};

struct PackParams
{
    uint32_t width, height, offsetX, offsetY;
    uint32_t map, present = 0, flags = 0;
    float cutoff = 0;
};
static_assert(sizeof(PackParams) == 32);

Surface::Format Format(TextureOutput format)
{
    if (format == TextureOutput::RGBA8) return Surface::FMT_R8G8B8A8;
    if (format == TextureOutput::RGBA16F) return Surface::FMT_A16B16G16R16F;
    return Surface::FMT_R16F;
}
struct Pass
{
    size_t node = NoStep;
    uint32_t map = 0, mip = 0;
    uint32_t width = 1, height = 1;
};
struct CacheItem
{
    Image image;
    uint64_t used = 0;
};
struct GraphResources
{
    std::vector<Image> scratch;
    std::vector<const Texture*> nodes;
    std::vector<std::shared_ptr<Texture>> external;
};
} // namespace

// The scheduler retains a reference until the file task is complete. Dropping
// the last scene reference must never join a pending std::async on the draw path.
struct PendingArchive
{
    std::future<SurfaceArchive> load;
    uint64_t reservation=0;
    bool Ready() const
    {
        return !load.valid() || load.wait_for(std::chrono::seconds(0))==std::future_status::ready;
    }
};

struct SurfaceTicket::Job
{
    std::shared_ptr<const SurfacePlan> plan;
    std::shared_ptr<BakedSurface> result;
    std::vector<Pass> passes;
    GraphResources resources;
    std::shared_ptr<PendingArchive> reservation;
    SurfaceArchive archive;
    size_t cursor = 0;
    uint32_t x = 0, y = 0;
    bool preview = false;
};

json SurfaceTicket::Describe() const
{
    const char* phase = !error.empty() ? "failed" : Ready() ? "ready" :
        lookup ? "reading" : job && job->archive.Hit() ? "uploading" :
        visible ? "upgrading" : job ? "generating" : "queued";
    return {{"state",phase},{"target",target->key},{"generation",generation},
        {"visible",visible ? visible->key : ""},{"target_edge",target->MaxEdge()},
        {"edge",visible ? visible->edge : 0},{"quality",Ready() ? "target" : visible ? "preview" : "none"},
        {"gpu_ms",gpuSamples?json(gpuMs):json(nullptr)},{"gpu_samples",gpuSamples},{"gpu_pending",gpuPending},
        {"io_ms",ioMs},{"archive_warning",archiveWarning},{"file_bytes",fileBytes},{"uploaded_bytes",uploadBytes},
        {"error",error},{"failure",failure},{"wait_frames",waitFrames},{"source",source},{"cache_hits",cacheHits},{"dispatches",dispatches},
        {"preview_dispatches",previewDispatches},{"graph_dispatches",graph},{"pack_dispatches",packs},
        {"mip_dispatches",mips},{"planned",target->Work()},{"completed",job ? job->cursor : Ready()?target->Work():0},
        {"total",job ? job->passes.size() : target->Work()},{"temporary_bytes",temporaryBytes},
        {"resident_bytes",target->residentBytes},{"readback_bytes",0},{"cpu_ms",cpuMs}};
}

struct SurfaceBaker::State
{
    explicit State(const std::filesystem::path& file) : pack(file) {}
    std::filesystem::path pack;
    std::unique_ptr<IShaderAssetLibrary> library;
    std::map<std::string,std::unique_ptr<GPUShaderObject>> shaders;
    std::shared_ptr<Texture> placeholder;
    std::map<std::string,CacheItem> cache;
    std::vector<std::weak_ptr<const SurfaceImage>> allocations;
    std::map<std::string,std::weak_ptr<const SurfaceImage>> atlases;
    std::map<std::string,std::weak_ptr<SurfaceTicket>> requests;
    std::vector<Ticket> frame;
    SurfaceSettings settings;
    uint64_t serial = 1, frameId = 1, dispatches = 0, readbacks = 0, peak = 0, hits = 0;
    uint32_t lastDispatches = 0;
    std::vector<Image> retired;
    std::vector<std::shared_ptr<PendingArchive>> reads;
    uint64_t uploads=0,remainingUpload=0,lastUpload=0,peakUpload=0,peakCpu=0;
    uint64_t diskHits=0,libraryHits=0,archiveMisses=0,scratchHits=0,scratchReusedBytes=0;
    struct Timing
    {
        uint64_t id,frame,generation;
        size_t count;
        std::weak_ptr<SurfaceTicket> ticket;
    };
    std::vector<Timing> queries;
    double gpuMs=0,cpuMs=0,peakGpuMs=0,gpuCost=0,frameMs=0;
    uint64_t samples=0,dropped=0,timingFrame=0,overruns=0;
    uint32_t lastLimit=0;

    void PollTimers()
    {
        size_t done=0;
        for (const auto& time:queries)
        {
            double elapsed=-1;
            if (!GRenderDevice->TryGpuInterval(time.id,elapsed)) break;
            ++done;
            auto ticket=time.ticket.lock();
            if (ticket && ticket->generation==time.generation)
            {
                if (elapsed>=0)
                {
                    ticket->gpuMs+=elapsed;
                    ++ticket->gpuSamples;
                }
                --ticket->gpuPending;
                ++ticket->revision;
            }
            if (elapsed<0 || !time.count)
            {
                ++dropped;
                continue;
            }
            ++samples;
            gpuMs+=elapsed;
            const double perPass=elapsed/time.count;
            gpuCost=gpuCost>0?gpuCost*.85+perPass*.15:perPass;
            if (timingFrame!=time.frame)
            {
                frameMs=0;
                timingFrame=time.frame;
            }
            if (frameMs<=settings.targetMs && frameMs+elapsed>settings.targetMs) ++overruns;
            frameMs+=elapsed;
            peakGpuMs=(std::max)(peakGpuMs,frameMs);
        }
        queries.erase(queries.begin(),queries.begin()+done);
    }

    uint64_t PendingBytes()
    {
        uint64_t bytes=0;
        reads.erase(std::remove_if(reads.begin(),reads.end(),[&](auto& request) {
            if (request.use_count()==1 && request->Ready()) return true;
            bytes+=request->reservation;
            return false;
        }),reads.end());
        peakCpu=(std::max)(peakCpu,bytes);
        return bytes;
    }

    uint64_t Used()
    {
        uint64_t bytes = 0;
        allocations.erase(std::remove_if(allocations.begin(),allocations.end(),[&](auto& weak) {
            auto item = weak.lock();
            if (item) bytes += item->bytes;
            return !item;
        }),allocations.end());
        return bytes;
    }

    void Reserve(uint64_t needed)
    {
        uint64_t used = Used(), idle = 0;
        std::vector<decltype(cache.begin())> free;
        for (auto i=cache.begin(); i!=cache.end(); ++i)
            if (i->second.image.use_count()==1)
            {
                idle += i->second.image->bytes;
                free.push_back(i);
            }
        std::sort(free.begin(),free.end(),[](auto a,auto b){return a->second.used < b->second.used;});
        for (size_t i=0; i<free.size() && (idle>settings.idleBytes || free.size()-i>128 ||
             used+needed>settings.maxBytes); ++i)
        {
            const auto bytes = free[i]->second.image->bytes;
            used -= bytes;
            idle -= bytes;
            cache.erase(free[i]);
        }
        if (needed && used+needed>settings.maxBytes)
            throw SurfaceAllocationError("surface_budget_exceeded", needed, used, settings.maxBytes);
        peak = (std::max)(peak,used+needed);
    }

    Image Allocate(const ImageSize& size, const std::string& key = {},bool upload=false)
    {
        Texture::Desc desc{size.width,size.height,1,key.empty()?1u:size.Levels(),Format(size.format),
                           Surface::USAGE_DEFAULT,0,0};
        desc.bDynamic=upload;
        std::shared_ptr<Texture> tex = upload ? GRenderDevice->CreateUploadTexture(desc)
                                              : GRenderDevice->CreateComputeTexture(desc);
        if (!tex)
            throw SurfaceAllocationError("surface_allocation_failed", size.Bytes(!key.empty()), Used(),
                settings.maxBytes, " at " + std::to_string(size.width) + "x" + std::to_string(size.height) + " " + key);
        auto image = std::make_shared<SurfaceImage>(SurfaceImage{size,key,std::move(tex),size.Bytes(!key.empty())});
        allocations.emplace_back(image);
        return image;
    }

    GPUShaderObject* Shader(const std::string& name, size_t bytes)
    {
        auto& shader = shaders[name];
        if (shader) return shader.get();
        std::string error;
        if (!library) library = OpenShaderAssets({},pack,error);
        if (!library) throw std::runtime_error("surface shaderpack: "+error);
        auto asset = library->Load(name,error);
        if (!asset || asset->pass != ComputePass) throw std::runtime_error(name+": "+error);
        const auto& cs = asset->compute;
        if (cs.buffers.size()!=1 || cs.buffers[0].size!=bytes || cs.buffers[0].slot!=0)
            throw std::runtime_error(name+": bad constant buffer");
        shader = GRenderDevice->CreateShaderStage(ShaderStage::Compute,name.c_str(),cs.bytecode.data(),cs.bytecode.size());
        if (!shader) throw std::runtime_error(name+": failed to create shader");
        return shader.get();
    }

    void Neutral()
    {
        if (placeholder) return;
        const uint32 pixel = 0;
        Texture::Desc d{1,1,1,1,Surface::FMT_R8G8B8A8,Surface::USAGE_DEFAULT,0,0};
        placeholder = GRenderDevice->CreateTexture2D(d,{&pixel,sizeof(pixel),sizeof(pixel)});
        if (!placeholder) throw std::runtime_error("surface: cannot allocate placeholder");
    }

    void Submit(SurfaceTicket& request, SurfaceTicket::Job& job, uint32_t edge)
    {
        if (settings.failAfter>=0 && request.dispatches>=size_t(settings.failAfter))
            throw SurfaceAllocationError("surface_allocation_failed", 0, Used(), settings.maxBytes,
                " (injected at pass " + std::to_string(request.dispatches) + ")");
        Neutral();
        const auto& plan = *job.plan;
        const auto& pass = job.passes[job.cursor];
        auto& gpu = job.resources;
        ComputeTextureBinding inputs[5]{};
        for (uint32_t i=0; i<5; ++i) inputs[i]={i,{placeholder.get()}};
        ComputeRWTextureBinding output{};
        ComputeSamplerBinding sampler{};
        ComputeDispatchDesc cmd{};
        const bool graph = pass.node != NoStep;
        Params op{};
        PackParams packParams{pass.width,pass.height,job.x,job.y,pass.map};
        const char* shader = nullptr;
        auto address = TextureAddress::Clamp;
        if (graph)
        {
            const auto& node = plan.nodes[pass.node];
            op = node.step.params;
            op.offsetX = job.x;
            op.offsetY = job.y;
            if (op.tileable) address = TextureAddress::Wrap;
            for (size_t i=0; i<node.step.sources.size(); ++i)
            {
                auto src = node.step.sources[i];
                inputs[i].view.texture = gpu.nodes.at(src);
                if (plan.nodes[src].step.scalar) op.hasMask |= 2u<<i;
            }
            output.texture = gpu.scratch[node.scratch]->texture.get();
            shader = node.step.scalar ? "texture-r16f" : "texture-rgba16f";
        }
        else
        {
            const auto& map = plan.maps[pass.map];
            shader = map.size.format==TextureOutput::RGBA8 ? "surface-rgba8" : "surface-rgba16f";
            output.mipLevel = pass.mip;
            output.texture = job.result->images[pass.map]->texture.get();
            packParams.cutoff = plan.cutoff;
            if (!pass.mip)
            {
                for (size_t i=0;i<4;++i)
                {
                    const size_t src = map.sources[i];
                    if (src==NoStep) continue;
                    inputs[i].view.texture = gpu.nodes.at(src);
                    packParams.present |= 1u<<i;
                    if (!i && plan.nodes[src].step.scalar) packParams.flags |= 2;
                }
                if (map.signedNormal) packParams.flags |= 4;
                if (plan.paint && pass.map==uint32_t(Map::Orm))
                {
                    inputs[4].view = {job.result->Get(Map::Base),0};
                    packParams.flags |= 8;
                }
            }
            else
            {
                packParams.flags = 1;
                inputs[0].view = {output.texture,pass.mip-1};
                if (plan.paint && pass.map==uint32_t(Map::Orm))
                {
                    inputs[1].view = {job.result->Get(Map::Base),pass.mip-1};
                    packParams.flags |= 8;
                }
            }
        }
        sampler.sampler = {TextureFilter::Linear,address,address,address};
        const uint32_t bytes = graph ? sizeof(op) : sizeof(packParams);
        GPUBufferDesc desc{bytes,0,GPUBufferUsage::Immutable,GPU_BUFFER_BIND_CONSTANT};
        auto cb = GRenderDevice->CreateBuffer(desc,graph?static_cast<void*>(&op):static_cast<void*>(&packParams));
        if (!cb) throw std::runtime_error("surface: cannot create constants");
        ComputeBufferBinding binding{0,cb.get()};
        cmd.shader = Shader(shader,bytes);
        cmd.constantBuffers = &binding;
        cmd.constantCount = 1;
        cmd.srvTextures = inputs;
        cmd.srvTextureCount = graph ? 3 : 5;
        cmd.uavTextures = &output;
        cmd.uavTextureCount = 1;
        cmd.samplers = &sampler;
        cmd.samplerCount = 1;
        cmd.groupCountX = ((std::min)(edge,pass.width-job.x)+7)/8;
        cmd.groupCountY = ((std::min)(edge,pass.height-job.y)+7)/8;
        cmd.groupCountZ = 1;
        cmd.recordInFrame = true;
        cmd.debugName = shader;
        if (!GRenderDevice->DispatchCompute(cmd))
            throw std::runtime_error(std::string(shader)+": dispatch failed at "+std::to_string(job.cursor));
        ++dispatches;
        ++request.dispatches;
        if (job.preview) ++request.previewDispatches;
        if (graph) ++request.graph;
        else if (pass.mip) ++request.mips;
        else ++request.packs;
        job.x += edge;
        if (job.x>=pass.width)
        {
            job.x = 0;
            job.y += edge;
            if (job.y>=pass.height)
            {
                job.y = 0;
                ++job.cursor;
            }
        }
    }

    unsigned Find(const SurfacePlan& plan, BakedSurface& result)
    {
        unsigned missing = 0;
        result.key = plan.key;
        result.edge = plan.MaxEdge();
        for (size_t i=0;i<MapCount;++i)
        {
            const auto& map = plan.maps[i];
            if (!map.Active()) continue;
            auto found = cache.find(map.key);
            if (found==cache.end()) missing |= 1u<<i;
            else
            {
                found->second.used = serial++;
                result.images[i] = found->second.image;
            }
        }
        return missing;
    }
    bool Cached(SurfaceTicket& ticket)
    {
        auto result = std::make_shared<BakedSurface>();
        if (Find(*ticket.target,*result)) return false;
        ticket.visible = std::move(result);
        ticket.source = "memory";
        ticket.cacheHits = ticket.target->packDispatches;
        hits += ticket.cacheHits;
        ++ticket.revision;
        return true;
    }

    // Starts at most two reads, also bounding ready-but-not-uploaded payloads.
    // Explicit offline baking can synchronously resolve a matching archive.
    bool TryArchive(SurfaceTicket& ticket,bool offline)
    {
        if (ticket.checkedArchive || !settings.storage.Enabled()) return false;
        auto plan=ticket.target;
        if (!ticket.lookup)
        {
            const auto bytes=PendingBytes();
            const auto reservation=plan->residentBytes*2+65536;
            if (!offline && (reads.size()>=2 || (bytes && bytes+reservation>(256ull<<20)))) return true;
            auto request=std::make_shared<PendingArchive>();
            request->reservation=reservation;
            request->load=std::async(std::launch::async,[plan,paths=settings.storage] {
                return LoadSurfaceArchive(*plan,paths);
            });
            reads.push_back(request);
            peakCpu=(std::max)(peakCpu,bytes+reservation);
            ticket.lookup=std::move(request);
            ++ticket.revision;
        }
        if (!offline && !ticket.lookup->Ready()) return true;
        auto held=std::move(ticket.lookup);
        auto payload=held->load.get();
        ticket.checkedArchive=true;
        ticket.ioMs+=payload.ioMs;
        ticket.archiveWarning=std::move(payload.warning);
        if (!payload.Hit())
        {
            ++archiveMisses;
            return false;
        }
        auto job=std::make_shared<SurfaceTicket::Job>();
        job->plan=plan;
        job->result=std::make_shared<BakedSurface>();
        unsigned missing=Find(*plan,*job->result);
        uint64_t needed=0;
        for (uint32_t i=0;i<MapCount;++i)
        {
            if (!(missing&(1u<<i))) continue;
            const auto& size=plan->maps[i].size;
            if (!GRenderDevice->SupportsTextureFormat(Format(size.format)))
            {
                ticket.archiveWarning="unsupported archived format: "+std::string(MapNames[i]);
                return false;
            }
            needed+=size.Bytes(true);
        }
        Reserve(needed);
        for (uint32_t i=0;i<MapCount;++i)
        {
            if (!(missing&(1u<<i))) continue;
            const auto& map=plan->maps[i];
            job->result->images[i]=Allocate(map.size,map.key,true);
            for (uint32_t mip=0;mip<map.size.Levels();++mip)
                job->passes.push_back({NoStep,i,mip,(std::max)(1u,map.size.width>>mip),(std::max)(1u,map.size.height>>mip)});
        }
        ticket.source=payload.source;
        ticket.fileBytes=payload.fileBytes;
        if (ticket.source=="disk") ++diskHits; else ++libraryHits;
        job->archive=std::move(payload);
        job->reservation=std::move(held);
        ticket.job=std::move(job);
        return true;
    }

    void Upload(SurfaceTicket& ticket,SurfaceTicket::Job& job,bool offline)
    {
        while (job.cursor<job.passes.size())
        {
            const auto& pass=job.passes[job.cursor];
            auto& payload=job.archive.images[pass.map];
            auto& data=payload.mips[pass.mip];
            auto pitch=uint32_t(data.size()/pass.height);
            uint32_t rows=pass.height-job.y;
            if (!offline) rows=uint32_t((std::min)(uint64_t(rows),remainingUpload/pitch));
            if (!rows) break;
            Texture::InitialData src{data.data()+size_t(pitch)*job.y,size_t(pitch)*rows,pitch};
            if (!GRenderDevice->UploadTextureRows(*job.result->images[pass.map]->texture,pass.mip,job.y,rows,src))
                throw std::runtime_error("surface_upload_failed: "+std::string(MapNames[pass.map]));
            if (!offline) remainingUpload-=src.size;
            ticket.uploadBytes+=src.size;
            uploads+=src.size;
            job.y+=rows;
            if (job.y==pass.height)
            {
                ++job.cursor;
                job.y=0;
                std::vector<uint8_t>().swap(data);
            }
        }
    }

    void Start(SurfaceTicket& ticket, bool force, bool offline, bool canDispatch)
    {
        if (!GRenderDevice) throw std::runtime_error("surface: no GPU available");
        if (!ticket.target->missing.empty())
            throw std::runtime_error("unbound surface inputs: "+json(ticket.target->missing).dump());
        if (Cached(ticket) || TryArchive(ticket,offline)) return;
        if (settings.archiveOnly)
            throw std::runtime_error("Missing or invalid prebaked surface " + ticket.target->key +
                (ticket.archiveWarning.empty() ? std::string{} : ": " + ticket.archiveWarning));
        if (!canDispatch) return;
        if (!GRenderDevice->SupportsCompute()) throw std::runtime_error("surface: compute unavailable");
        auto job = std::make_shared<SurfaceTicket::Job>();
        job->plan = ticket.target;
        job->result = std::make_shared<BakedSurface>();
        auto missing = Find(*ticket.target,*job->result);
        // A partial hit means that this is an edit. Do not replace matching
        // target-quality maps with a newly generated preview.
        bool cold = std::none_of(job->result->images.begin(),job->result->images.end(),[](auto& p){return bool(p);});
        if (!force && settings.progressive && ticket.previewAllowed && cold && !ticket.visible && settings.previewEdge &&
            ticket.target->MaxEdge()>settings.previewEdge)
        {
            job->plan = std::make_shared<const SurfacePlan>(ticket.target->Preview(settings.previewEdge));
            job->preview = true;
            missing = Find(*job->plan,*job->result);
        }
        const auto& plan = *job->plan;
        auto& gpu = job->resources;
        const auto used = plan.RequiredNodes(missing);
        uint64_t needed = 0;
        std::set<size_t> slots;
        for (size_t i=0;i<used.size();++i)
            if (used[i] && plan.nodes[i].scratch!=NoStep && slots.insert(plan.nodes[i].scratch).second)
                needed += plan.nodes[i].Size().Bytes(false);
        ticket.temporaryBytes = (std::max)(ticket.temporaryBytes,needed);
        for (size_t i=0;i<MapCount;++i)
        {
            if (missing & (1u<<i)) needed += plan.maps[i].size.Bytes(true);
            else if (job->result->images[i]) {++ticket.cacheHits; ++hits;}
        }
        // All dispatches are ordered on the same queue. Completed work may lend
        // its scratch to the next graph in this submission, never its outputs.
        // Keep the cost of every underlying allocation in Used() exactly once.
        gpu.scratch.resize(plan.scratch.size());
        for (size_t i : slots)
        {
            const auto found = std::find_if(retired.begin(), retired.end(), [&](const Image& image) {
                return image->key.empty() && image->size == plan.scratch[i];
            });
            if (found == retired.end()) continue;
            needed -= (*found)->bytes;
            ++scratchHits;
            scratchReusedBytes += (*found)->bytes;
            gpu.scratch[i] = std::move(*found);
            retired.erase(found);
        }
        Reserve(needed);
        for (size_t i : slots)
            if (!gpu.scratch[i]) gpu.scratch[i] = Allocate(plan.scratch[i]);
        gpu.nodes.resize(plan.nodes.size());
        for (size_t i=0;i<used.size();++i)
        {
            if (!used[i]) continue;
            const auto& node = plan.nodes[i];
            if (node.step.params.op==Op::Input)
            {
                std::string error;
                std::shared_ptr<Texture> external = LoadKtx2Texture(node.external,error);
                if (!external) throw std::runtime_error("surface input: "+error);
                gpu.nodes[i] = external.get();
                gpu.external.push_back(std::move(external));
            }
            else
            {
                auto size = node.Size();
                gpu.nodes[i] = gpu.scratch.at(node.scratch)->texture.get();
                job->passes.push_back({i,0,0,size.width,size.height});
            }
        }
        for (uint32_t i=0;i<MapCount;++i)
        {
            if (!(missing & (1u<<i))) continue;
            const auto& map = plan.maps[i];
            job->result->images[i] = Allocate(map.size,map.key);
            for (uint32_t level=0; level<map.size.Levels(); ++level)
                job->passes.push_back({NoStep,i,level,(std::max)(1u,map.size.width>>level),(std::max)(1u,map.size.height>>level)});
        }
        ticket.job = std::move(job);
    }

    void Release(SurfaceTicket& ticket)
    {
        if (!ticket.job) return;
        // The RHI pins views referenced by pending commands. Keep those
        // resources in the per-frame byte count until the next submission.
        for (const auto& image : ticket.job->resources.scratch)
            if (image) retired.push_back(image);
        if (!ticket.error.empty())
            for (const auto& image : ticket.job->result->images)
                if (image) retired.push_back(image);
        ticket.job.reset();
    }

    void Run(SurfaceTicket& ticket, uint32_t& allowance, bool force,bool offline=false)
    {
        if (ticket.Finished() || (!allowance && !(ticket.job && ticket.job->archive.Hit()) &&
            (ticket.checkedArchive || !settings.storage.Enabled()))) return;
        auto start = Clock::now();
        uint64_t query=0;
        const auto before=ticket.dispatches;
        try
        {
            if (force && ticket.job && ticket.job->preview) Release(ticket);
            if (!ticket.job) Start(ticket,force,offline,allowance != 0);
            if (ticket.job)
            {
                auto& job = *ticket.job;
                if (job.archive.Hit()) Upload(ticket,job,offline);
                else while (allowance && job.cursor<job.passes.size())
                {
                    // Once a tiled pass starts, even a synchronous wait must
                    // complete it using the same grid.
                    if (!query && ticket.dispatches==before) query=GRenderDevice->BeginGpuInterval();
                    Submit(ticket,job,force && job.x==0 && job.y==0 ? 2048 : settings.tileEdge);
                    --allowance;
                }
                if (job.cursor==job.passes.size())
                {
                    for (const auto& image : job.result->images)
                        if (image) cache[image->key] = {image,serial++};
                    ticket.visible = job.result;
                    Release(ticket);
                }
            }
        }
        catch (const std::exception& e)
        {
            ticket.error = e.what();
            if (const auto* allocation = dynamic_cast<const SurfaceAllocationError*>(&e))
                ticket.failure = allocation->failure;
            else
                ticket.failure = {{"code", "surface_generation_failed"}};
            ticket.failure["stage"] = ticket.job ? (ticket.job->archive.Hit() ? "upload" : "dispatch") :
                (ticket.lookup ? "archive" : "prepare");
            ticket.failure["pass"] = ticket.job ? ticket.job->cursor : 0;
            Release(ticket);
        }
        if (query)
        {
            GRenderDevice->EndGpuInterval(query);
            ++ticket.gpuPending;
            queries.push_back({query,frameId,ticket.generation,ticket.dispatches-before,requests.at(ticket.target->key)});
        }
        const double elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        ticket.cpuMs+=elapsed;
        cpuMs+=elapsed;
        ++ticket.revision;
    }
};

SurfaceBaker::SurfaceBaker(const std::filesystem::path& pack) : state_(std::make_unique<State>(pack)) {}
SurfaceBaker::~SurfaceBaker() = default;

SurfaceBaker::Ticket SurfaceBaker::Request(std::shared_ptr<const SurfacePlan> plan, bool allowPreview)
{
    if (!plan) throw std::invalid_argument("empty surface plan");
    auto& s = *state_;
    auto& entry = s.requests[plan->key];
    if (auto existing = entry.lock())
    {
        existing->previewAllowed |= allowPreview;
        return existing;
    }
    auto ticket = std::make_shared<SurfaceTicket>();
    ticket->previewAllowed = allowPreview;
    ticket->generation = s.serial++;
    ticket->target = std::move(plan);
    entry = ticket;
    s.Cached(*ticket);
    return ticket;
}

SurfaceBaker::Ticket SurfaceBaker::BakeNow(std::shared_ptr<const SurfacePlan> plan)
{
    auto result = Request(std::move(plan));
    uint32_t limit = UINT32_MAX;
    state_->Run(*result,limit,true,true);
    if (!result->Ready()) throw std::runtime_error(result->error.empty() ? "incomplete bake" : result->error);
    return result;
}

json SurfaceBaker::Save(std::shared_ptr<const SurfacePlan> plan,const std::filesystem::path& directory,bool prewarm)
{
    const auto& config=state_->settings.storage;
    const auto root=prewarm?config.cache:directory;
    if (root.empty()) throw std::invalid_argument(prewarm?"Local surface cache disabled":"Expected output_dir");
    auto ticket=BakeNow(plan);
    auto start=Clock::now();
    SurfacePayload payload;
    const auto before=state_->readbacks;
    for (size_t i=0;i<MapCount;++i)
    {
        const auto& map=plan->maps[i];
        if (!map.Active()) continue;
        auto& out=payload[i];
        out.width=map.size.width;
        out.height=map.size.height;
        out.mipLevels=map.size.Levels();
        out.format=Format(map.size.format);
        for (uint32_t mip=0;mip<out.mipLevels;++mip)
            out.mips.push_back(Read(*ticket->visible,Map(i),mip));
    }
    const auto transfer=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    // An explicit offline command acknowledges only a verified, published group.
    // No background operation ever accesses the RHI.
    auto future=std::async(std::launch::async,[plan,root,images=std::move(payload),limit=prewarm?config.cacheBytes:0] {
        auto result=SaveSurfaceArchive(*plan,images,root,limit);
        SurfaceStorage verify;
        verify.library=root;
        auto restored=LoadSurfaceArchive(*plan,verify);
        if (!restored.Hit()) throw std::runtime_error("Cannot verify surface archive: "+restored.warning);
        for (size_t i=0;i<MapCount;++i)
            if (restored.images[i].mips!=images[i].mips) throw std::runtime_error("KTX2 mip verification failed");
        result["verified"]=true;
        return result;
    });
    auto result=future.get();
    result["surface"]=ticket->Describe();
    result["readback_bytes"]=state_->readbacks-before;
    result["readback_ms"]=transfer;
    result["destination"]=prewarm?"cache":"library";
    return result;
}

std::shared_ptr<Texture> SurfaceBaker::UploadMarkings(const MarkingPage& page)
{
    auto& s=*state_;
    auto& cached=s.atlases[page.key];
    if (auto image=cached.lock()) return std::shared_ptr<Texture>(image,image->texture.get());
    s.Reserve(page.Bytes());
    Texture::Desc d{page.size,page.size,1,uint32_t(page.mips.size()),Surface::FMT_R8_UNORM,Surface::USAGE_DEFAULT,0,0};
    std::vector<Texture::InitialData> mips;
    uint32_t pitch=page.size;
    for (const auto& mip:page.mips)
    {
        mips.push_back({mip.data(),mip.size(),pitch});
        pitch/=2;
    }
    auto image=std::make_shared<SurfaceImage>();
    image->key=page.key;
    image->bytes=page.Bytes();
    image->texture=GRenderDevice->CreateTexture2DMips(d,mips.data(),mips.size(),false);
    if (!image->texture) throw std::runtime_error("Failed to upload R8 marking page "+page.key);
    s.allocations.emplace_back(image);
    cached=image;
    return std::shared_ptr<Texture>(image,image->texture.get());
}

void SurfaceBaker::Touch(const Ticket& ticket, float distance)
{
    auto& s = *state_;
    if (!ticket || ticket->Finished()) return;
    if (ticket->lastSeen!=s.frameId)
    {
        if (!ticket->queuedAt || ticket->lastSeen + 1 < s.frameId)
            ticket->queuedAt = s.frameId;
        ticket->waitFrames = s.frameId - ticket->queuedAt;
        ticket->lastSeen = s.frameId;
        ticket->priority = distance;
        s.frame.push_back(ticket);
    }
    else ticket->priority = (std::min)(distance,ticket->priority);
}
void SurfaceBaker::Advance()
{
    auto& s = *state_;
    s.PollTimers();
    s.retired.clear();
    for (auto it=s.atlases.begin();it!=s.atlases.end();)
        if (it->second.expired()) it=s.atlases.erase(it); else ++it;
    for (auto it=s.requests.begin(); it!=s.requests.end(); )
    {
        auto req = it->second.lock();
        if (!req) { it=s.requests.erase(it); continue; }
        if ((req->job || req->lookup) && req->lastSeen!=s.frameId)
        {
            req->lookup.reset();
            if (req->job && req->job->archive.Hit()) req->checkedArchive=false;
            s.Release(*req);
            ++req->revision;
        }
        ++it;
    }
    std::stable_sort(s.frame.begin(),s.frame.end(),[](auto& a,auto& b){
        if (bool(a->visible)!=bool(b->visible)) return !a->visible;
        if (bool(a->job)!=bool(b->job)) return bool(a->job);
        if ((a->waitFrames >= 180 || b->waitFrames >= 180) && a->waitFrames != b->waitFrames)
            return a->waitFrames > b->waitFrames;
        return a->priority < b->priority;
    });
    s.PendingBytes();
    s.remainingUpload=s.settings.maxUploadBytes;
    const auto before = s.dispatches;
    uint32_t allowed = s.settings.progressive ? s.settings.maxDispatches : UINT32_MAX;
    if (s.settings.progressive && s.gpuCost>0 && s.gpuCost*allowed>s.settings.targetMs)
        allowed=(std::max)(1u,uint32_t(s.settings.targetMs/s.gpuCost));
    s.lastLimit=allowed;
    for (auto& ticket : s.frame)
    {
        s.Run(*ticket,allowed,!s.settings.progressive);
    }
    s.lastDispatches = uint32_t(s.dispatches-before);
    s.lastUpload=s.settings.maxUploadBytes-s.remainingUpload;
    s.peakUpload=(std::max)(s.peakUpload,s.lastUpload);
    s.frame.clear();
    ++s.frameId;
    s.Reserve(0);
}

std::vector<uint8_t> SurfaceBaker::Read(const BakedSurface& surface, Map map, uint32_t mip)
{
    const auto& image = surface.images.at(size_t(map));
    if (!image || mip>=image->size.Levels()) throw std::invalid_argument("missing map or mip out of range");
    auto size = image->size;
    size.width = (std::max)(1u,size.width>>mip);
    size.height = (std::max)(1u,size.height>>mip);
    std::vector<uint8_t> pixels(size.Bytes(false));
    if (!GRenderDevice->ReadTextureMip(*image->texture,mip,pixels.data(),pixels.size()))
        throw std::runtime_error("surface readback failed");
    state_->readbacks += pixels.size();
    return pixels;
}
json SurfaceBaker::Stats() const
{
    auto& s = *state_;
    uint64_t idle=0, pending=0, atlasBytes=0;
    for (auto& item:s.atlases) if (auto image=item.second.lock()) atlasBytes+=image->bytes;
    for (auto& item:s.cache)
        if (item.second.image.use_count()==1) idle+=item.second.image->bytes;
    for (auto& item:s.retired) pending+=item->bytes;
    return {{"atlas_bytes",atlasBytes},{"used_bytes",s.Used()},{"peak_bytes",s.peak},{"budget_bytes",s.settings.maxBytes},
        {"idle_bytes",idle},{"retiring_bytes",pending},{"cached_maps",s.cache.size()},{"map_hits",s.hits},{"scratch_hits",s.scratchHits},{"scratch_reused_bytes",s.scratchReusedBytes},
        {"gpu_ms",s.samples?json(s.gpuMs):json(nullptr)},{"cpu_ms",s.cpuMs},{"gpu_samples",s.samples},
        {"gpu_pending",s.queries.size()},{"gpu_peak_frame_ms",s.peakGpuMs},{"gpu_target_ms",s.settings.targetMs},
        {"gpu_samples_discarded",s.dropped},{"gpu_overruns",s.overruns},{"frame_dispatch_limit",s.lastLimit},
        {"disk_hits",s.diskHits},{"prebaked_hits",s.libraryHits},{"archive_misses",s.archiveMisses},
        {"uploaded_bytes",s.uploads},{"frame_upload_bytes",s.lastUpload},{"peak_frame_upload_bytes",s.peakUpload},
        {"max_upload_bytes",s.settings.maxUploadBytes},{"cpu_io_peak_reserved",s.peakCpu},
        {"cache_enabled",!s.settings.storage.cache.empty()},{"library_enabled",!s.settings.storage.library.empty()},
        {"total_dispatches",s.dispatches},{"frame_dispatches",s.lastDispatches},{"tool_readback_bytes",s.readbacks},
        {"progressive",s.settings.progressive},{"preview_edge",s.settings.previewEdge},
        {"max_dispatches",s.settings.maxDispatches},{"tile_edge",s.settings.tileEdge}};
}
SurfaceSettings SurfaceBaker::Settings() const { return state_->settings; }
void SurfaceBaker::Configure(const SurfaceSettings& settings, bool retry, bool clearCache)
{
    if (!settings.maxDispatches || settings.maxDispatches>4096 || settings.tileEdge<64 || settings.tileEdge>2048 ||
        settings.tileEdge%8 || settings.previewEdge>2048 || !settings.maxBytes ||
        settings.maxUploadBytes<16384 || !settings.storage.cacheBytes || !(settings.targetMs>=.05 && settings.targetMs<=100))
        throw std::invalid_argument("invalid surface settings");
    auto& s = *state_;
    s.settings = settings;
    if (clearCache) s.cache.clear();
    s.Reserve(0);
    for (auto& item:s.requests)
    {
        auto ticket=item.second.lock();
        if (!ticket || ticket->Ready()) continue;
        if (ticket->job) s.Release(*ticket);
        ticket->lookup.reset();
        ticket->checkedArchive=false;
        if (retry && !ticket->error.empty())
        {
            ticket->error.clear();
            ticket->failure=nullptr;
            ticket->generation=s.serial++;
            ticket->dispatches=ticket->graph=ticket->packs=ticket->mips=ticket->previewDispatches=0;
            ticket->cacheHits=ticket->fileBytes=ticket->uploadBytes=ticket->temporaryBytes=0;
            ticket->cpuMs=ticket->gpuMs=ticket->ioMs=0;
            ticket->gpuSamples=ticket->gpuPending=ticket->queuedAt=ticket->waitFrames=0;
        }
        if (ticket->error.empty())
        {
            ticket->source="gpu";
            ticket->archiveWarning.clear();
            ++ticket->revision;
        }
    }
}
} // namespace Aurora::TextureGen
