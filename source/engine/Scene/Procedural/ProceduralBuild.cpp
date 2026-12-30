#include "Scene/Procedural/ProceduralBuild.h"
#include "Render/MeshGen/MeshGraph.h"
#include "Scene/InstanceComponent.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace Aurora
{
using nlohmann::json;

struct PreparedMesh
{
    MeshGen::RawTriangleMesh raw;
    MeshGen::ProceduralModelData model;
};

const MeshGen::RawTriangleMesh* ProceduralMeshAsset::PreparedRaw(const json& params) const
{
    if (prepared.empty()) return nullptr;
    const auto it = prepared.find(params.dump());
    return it == prepared.end() ? nullptr : &it->second->raw;
}

const MeshGen::ProceduralModelData* ProceduralMeshAsset::PreparedModel(const json& params) const
{
    if (prepared.empty()) return nullptr;
    const auto it = prepared.find(params.dump());
    return it == prepared.end() ? nullptr : &it->second->model;
}

namespace
{
template<class T> std::uint64_t BufferBytes(const std::vector<T>& values)
{
    return values.capacity() * sizeof(T);
}

std::uint64_t Bytes(const MeshGen::RawTriangleMesh& m)
{
    return BufferBytes(m.positions) + BufferBytes(m.normals) + BufferBytes(m.uvs) +
           BufferBytes(m.triangles) + BufferBytes(m.masks);
}

std::uint64_t Bytes(const MeshGen::ProceduralModelData& m)
{
    return BufferBytes(m.vertices) + BufferBytes(m.indices) + BufferBytes(m.masks) + BufferBytes(m.subMeshes);
}
}

struct ProceduralBuild::Impl
{
    explicit Impl(unsigned workers, std::uint64_t limit)
        : concurrency(workers ? (std::min)(workers, 16u) :
              std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u)),
          maxBytes(limit ? limit : 512ull << 20) {}

    const unsigned concurrency;
    const std::uint64_t maxBytes;
    std::atomic<bool> cancelled{false};
    std::atomic<std::uint64_t> total{0}, completed{0}, bytes{0}, unique{0}, shared{0}, parts{0}, instances{0};
    std::atomic<unsigned> executing{0}, peak{0};
    std::atomic<std::uint64_t> workUs{0};

    // A batch has a fixed number of ready indices, so even a very large scene
    // requires only one callback and no thread or future per object.
    std::vector<std::thread> pool;
    std::mutex mutex;
    std::condition_variable start, done;
    std::size_t epoch = 0, pending = 0, count = 0;
    std::atomic<std::size_t> next{0};
    const std::function<void(std::size_t)>* current = nullptr;
    std::exception_ptr failure;
    bool stopping = false;

    void Charge(std::uint64_t amount)
    {
        auto used = bytes.load();
        do
        {
            if (amount > maxBytes - used)
                throw std::runtime_error("Procedural CPU buffer budget exceeded (" +
                    std::to_string(used + amount) + " > " + std::to_string(maxBytes) + " bytes)");
        } while (!bytes.compare_exchange_weak(used, used + amount));
    }

    void Drain()
    {
        using Clock = std::chrono::steady_clock;
        while (!cancelled.load())
        {
            const auto i = next.fetch_add(1);
            if (i >= count) return;
            const auto t = Clock::now();
            const unsigned active = ++executing;
            auto observed = peak.load();
            while (observed < active && !peak.compare_exchange_weak(observed, active)) {}
            try
            {
                (*current)(i);
                ++completed;
            }
            catch (...)
            {
                next.store(count);
                std::lock_guard<std::mutex> lock(mutex);
                if (!failure) failure = std::current_exception();
            }
            --executing;
            workUs += std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t).count();
        }
    }

    void Worker(std::size_t seen)
    {
        std::unique_lock<std::mutex> lock(mutex);
        for (;;)
        {
            start.wait(lock, [&] { return stopping || seen != epoch; });
            if (stopping) return;
            seen = epoch;
            lock.unlock();
            Drain();
            lock.lock();
            if (!--pending) done.notify_one();
        }
    }
};

ProceduralBuild::ProceduralBuild(unsigned workers, std::uint64_t maxBytes)
    : impl_(std::make_unique<Impl>(workers, maxBytes)) {}
ProceduralBuild::~ProceduralBuild() { Finish(); }
void ProceduralBuild::Cancel() { impl_->cancelled.store(true); }
bool ProceduralBuild::Cancelled() const { return impl_->cancelled.load(); }
void ProceduralBuild::Finish()
{
    auto& s = *impl_;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.stopping = true;
    }
    s.start.notify_all();
    for (auto& t : s.pool) t.join();
    s.pool.clear();
}

json ProceduralBuild::Stats() const
{
    const auto& s = *impl_;
    const auto completed = s.completed.load(); // A new batch can increase the total while sampling.
    return {{"workers",s.concurrency}, {"total",s.total.load()}, {"completed",completed},
            {"peak_parallel",s.peak.load()}, {"active",s.executing.load()}, {"worker_ms",s.workUs.load()/1000.0},
            {"bytes",s.bytes.load()}, {"max_bytes",s.maxBytes}, {"unique_meshes",s.unique.load()},
            {"mesh_reuses",s.shared.load()}, {"prefab_parts",s.parts.load()}, {"instance_batches",s.instances.load()}};
}

void ProceduralBuild::Run(std::size_t count, const std::function<void(std::size_t)>& job)
{
    auto& s = *impl_;
    if (Cancelled()) throw std::runtime_error("Procedural generation cancelled");
    if (!count) return;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.stopping || s.current) throw std::logic_error("Invalid procedural build batch");
        while (s.pool.size() + 1 < (std::min<std::size_t>)(count, s.concurrency))
            s.pool.emplace_back(&Impl::Worker, &s, s.epoch);
        s.total += count;
        s.next = 0;
        s.count = count;
        s.current = &job;
        s.failure = {};
        s.pending = s.pool.size();
        ++s.epoch;
    }
    s.start.notify_all();
    s.Drain(); // The loader itself is one of the permitted workers.
    std::unique_lock<std::mutex> lock(s.mutex);
    s.done.wait(lock, [&] { return s.pending == 0; });
    s.current = nullptr;
    if (s.failure) std::rethrow_exception(s.failure);
    if (Cancelled()) throw std::runtime_error("Procedural generation cancelled");
}

void ProceduralBuild::AccountPart(const MeshGen::RawTriangleMesh& mesh)
{
    impl_->Charge(Bytes(mesh));
    ++impl_->parts;
}

void ProceduralBuild::AccountLevel(const MeshGen::ProceduralModelData& mesh)
{
    impl_->Charge(Bytes(mesh));
}

void ProceduralBuild::PrepareInstances(Scene& scene, bool derived)
{
    auto groups = scene.FindComponents<InstanceComponent>(false);
    groups.erase(std::remove_if(groups.begin(), groups.end(), [derived](const auto* group) {
        return group->Owner()->IsPrefabDerived() != derived;
    }), groups.end());
    // Reserve the batch before workers start allocating million-instance arrays.
    // Charge the requested count, then return unused capacity after rejection.
    std::uint64_t reserved = 0;
    for (const auto* group : groups)
    {
        std::uint64_t count = group->count_;
        if (group->mode_ == InstanceDistributionMode::Grid)
            count = std::uint64_t(group->gridX_) * group->gridY_ * group->gridZ_;
        else if (group->mode_ == InstanceDistributionMode::Explicit)
            count = group->explicitInstances_.size();
        reserved += (std::min<std::uint64_t>)(count, InstanceComponent::kMaxInstances) *
                    (sizeof(InstanceRecord) + sizeof(GpuInstanceData));
    }
    impl_->Charge(reserved);
    std::atomic<std::uint64_t> retained{0};
    Run(groups.size(), [&](std::size_t i) {
        // Each job exclusively owns its candidate component. The scene hierarchy
        // and prototype bounds are frozen until this batch has joined.
        auto& group = *groups[i];
        group.EnsureGenerated();
        retained.fetch_add(BufferBytes(group.Instances()) + BufferBytes(group.GpuData()));
        ++impl_->instances;
    });
    impl_->bytes.fetch_sub(reserved);
    impl_->Charge(retained.load());
}

bool ProceduralBuild::Prepare(Scene& candidate, std::string& error)
try
{
    auto& library = candidate.ProceduralAssets();
    struct Request
    {
        const ProceduralMeshAsset* asset;
        const json* parameters;
        std::shared_ptr<PreparedMesh> result;
    };
    struct Consumer
    {
        ProceduralMeshAsset* asset;
        ModelComponent* model;
        std::size_t request;
    };
    std::vector<Request> requests;
    std::vector<Consumer> consumers;
    std::vector<ProceduralAssetLibrary::FileMesh*> files;
    for (auto* model : candidate.FindComponents<ModelComponent>(false))
    {
        if (Cancelled()) throw std::runtime_error("Procedural generation cancelled");
        if (model->source_ != ModelSource::Procedural || model->prefabGeometry_) continue;
        const auto it = library.meshes_.find(model->proceduralAsset_);
        if (it != library.meshes_.end())
            consumers.push_back({&it->second, model, 0});
        else
        {
            auto [file, inserted] = library.files_.try_emplace(model->proceduralAsset_);
            if (inserted)
            {
                file->second.asset.name = file->first;
                files.push_back(&file->second);
            }
            consumers.push_back({&file->second.asset, model, 0});
        }
    }
    Run(files.size(), [&](std::size_t i) { files[i]->Read(); });
    // Intern source documents once per asset. Ordered JSON keys make the key
    // independent of member insertion order; compare the full text, not a hash.
    std::map<const ProceduralMeshAsset*, std::size_t> sources;
    std::map<std::string, std::size_t> documents;
    std::map<std::pair<std::size_t, std::string>, std::size_t> indices;
    for (auto& consumer : consumers)
    {
        if (Cancelled()) throw std::runtime_error("Procedural generation cancelled");
        auto* model = consumer.model;
        auto& asset = *consumer.asset;
        auto source = sources.emplace(&asset, 0);
        if (source.second)
            source.first->second = documents.emplace(asset.meshGraph.dump(), documents.size()).first->second;
        const auto key = std::make_pair(source.first->second, model->proceduralParams_.dump());
        const auto index = indices.emplace(key, requests.size());
        if (index.second)
            requests.push_back({&asset, &model->proceduralParams_, {}});
        consumer.request = index.first->second;
    }
    impl_->unique = requests.size();
    impl_->shared = consumers.size() - requests.size();
    Run(requests.size(), [&](std::size_t index) {
        auto& request = requests[index];
        auto data = std::make_shared<PreparedMesh>();
        MeshGen::MeshGraph graph;
        std::string why;
        if (!MeshGen::MeshGraph::FromJson(request.asset->meshGraph, graph, why) ||
            !graph.Evaluate(data->model, why, *request.parameters, {}, &data->raw))
            throw std::runtime_error(request.asset->name + ": " + why);
        impl_->Charge(Bytes(data->model) + Bytes(data->raw));
        request.result = std::move(data);
    });
    for (const auto& consumer : consumers)
    {
        auto& model = *consumer.model;
        const auto& data = requests[consumer.request].result;
        consumer.asset->prepared.emplace(model.proceduralParams_.dump(), data);
        model.localBounds_ = data->model.bounds;
        candidate.MarkSpatialDirty(model.Owner()->Id());
    }
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}
} // namespace Aurora
