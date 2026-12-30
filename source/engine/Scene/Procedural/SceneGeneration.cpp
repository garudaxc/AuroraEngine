#include "Scene/Procedural/SceneGeneration.h"
#include "Scene/Scene.h"
#include "Scene/Procedural/ProceduralBuild.h"
#include "Scene/Procedural/SceneRecipe.h"
#include "Core/AgentServer.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

namespace Aurora
{
namespace
{
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

double Elapsed(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

struct Request
{
    Request(unsigned workers, uint64_t bytes) : build(workers, bytes) {}
    const Clock::time_point start = Clock::now();
    std::string path;
    json document;
    json context = json::object(), hostFiles = json::array();
    std::filesystem::path effectDirectory;
    uint64_t id = 0, sceneRevision = 0, assetRevision = 0, agentRevision = 0;
    ProceduralBuild build;
    // Worker writes below become visible to the host at done.store(release).
    std::shared_ptr<Scene> candidate;
    std::mutex publication;
    std::string failure;
    double cpuMs = 0;
    std::atomic<bool> done{false};
};

bool ReadDocument(Request& job, std::string& error)
{
    if (!job.path.empty())
    {
        std::ifstream input(std::filesystem::u8path(job.path), std::ios::binary);
        if (!input) { error = "Cannot open scene file: " + job.path; return false; }
        job.document = json::parse(input);
    }
    if (!job.document.is_object() || !job.document.contains("root") ||
        !job.document.at("root").is_object() || job.document.value("schema_version", 1) != 1)
    {
        error = "Expected a version 1 scene with an object root.";
        return false;
    }
    if (job.document.contains("scene_recipe"))
    {
        if (!VerifySceneRecipe(job.document, job.document.at("scene_recipe"), job.hostFiles, error,
                               job.effectDirectory)) return false;
        job.context = job.document.at("scene_context");
    }
    return true;
}
} // namespace

struct SceneGeneration::State
{
    AgentServer* server = nullptr;
    std::shared_ptr<Request> active;
    std::deque<json> history;
    json result = {{"state","idle"},{"id",0},{"finished",true},{"committed",false}};
    uint64_t serial = 0;
    json hostFiles = json::array();
    std::filesystem::path effectDirectory;
    std::mutex mutex;
    std::condition_variable wake;
    std::shared_ptr<Request> queued;
    std::thread coordinator;
    bool stopping = false;

    void Run()
    {
        for (;;)
        {
            std::shared_ptr<Request> job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [this]{ return stopping || queued; });
                if (stopping) return;
                job = std::move(queued);
            }
            try
            {
                if (!job->build.Cancelled() && ReadDocument(*job, job->failure) && !job->build.Cancelled())
                {
                    auto scene = std::make_unique<Scene>();
                    scene->proceduralAssets_.revision_ = job->assetRevision + 1;
                    if (scene->LoadDocument(job->document, job->failure, &job->build))
                        job->candidate = std::move(scene);
                    else if (job->failure.empty())
                        job->failure = "Scene preparation failed.";
                }
            }
            catch (const std::exception& e) { job->failure = e.what(); }
            job->build.Finish();
            job->document = nullptr;
            job->cpuMs = Elapsed(job->start);
            std::shared_ptr<Scene> discarded;
            std::lock_guard<std::mutex> lock(job->publication);
            if (job->build.Cancelled()) discarded = std::move(job->candidate);
            job->done.store(true, std::memory_order_release);
        }
    }
};

SceneGeneration::SceneGeneration() : state_(std::make_unique<State>()) {}
SceneGeneration::~SceneGeneration() { Shutdown(); }

void SceneGeneration::SetHostFiles(json files, std::filesystem::path effectDirectory)
{
    state_->hostFiles = std::move(files);
    state_->effectDirectory = std::move(effectDirectory);
}

const json& SceneGeneration::Context() const
{
    // Only accessed once the candidate is published to the host.
    return state_->active->context;
}

bool SceneGeneration::Finalize(const Scene& scene, const std::string& path, const json& context, std::string& error) const
{
    if (Pending()) { error = "Finish or cancel the pending load before finalizing."; return false; }
    auto doc = scene.Serialize(AgentDetailLevel::Full);
    doc["scene_context"] = context;
    json recipe;
    if (!BuildSceneRecipe(doc, state_->hostFiles, recipe, error, state_->effectDirectory)) return false;
    doc["scene_recipe"] = std::move(recipe);
    return SaveSceneDocument(path,doc,error);
}

void SceneGeneration::Shutdown()
{
    auto& s = *state_;
    if (s.server)
    {
        for (const char* name : {"scene.load_async","scene.load_status","scene.load_cancel"})
            s.server->UnregisterCommand(name);
        s.server = nullptr;
    }
    Cancel();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.stopping = true;
        s.queued.reset();
    }
    s.wake.notify_one();
    if (s.coordinator.joinable()) s.coordinator.join();
    s.active.reset();
}

bool SceneGeneration::Start(const Scene& scene, const json& p, std::string& error)
{
    auto& s = *state_;
    if (s.stopping || !p.is_object() || p.contains("path") == p.contains("document") ||
        (p.contains("path") && (!p.at("path").is_string() || p.at("path").get_ref<const std::string&>().empty())) ||
        (p.contains("document") && !p.at("document").is_object()))
    {
        error = "Provide exactly one nonempty path or scene document.";
        return false;
    }
    const auto bounded = [&](const char* name, uint64_t limit) {
        return !p.contains(name) || (p.at(name).is_number_integer() && p.at(name) >= 0 && p.at(name) <= limit);
    };
    if (!bounded("workers", 16) || !bounded("max_cpu_bytes", 16ull << 30))
    {
        error = "Expected 0..16 workers and 0..16 GiB max_cpu_bytes (0 = auto).";
        return false;
    }
    auto job = std::make_shared<Request>(p.value("workers",0u), p.value("max_cpu_bytes",uint64_t{0}));
    job->path = p.value("path",std::string());
    if (p.contains("document")) job->document = p.at("document");
    job->id = ++s.serial;
    job->hostFiles = s.hostFiles;
    job->effectDirectory = s.effectDirectory;
    job->sceneRevision = scene.Revision();
    job->agentRevision = s.server ? s.server->Revision() : 0;
    job->assetRevision = scene.ProceduralAssets().Revision();
    if (!s.coordinator.joinable()) s.coordinator = std::thread([&s]{ s.Run(); });
    Cancel();
    if (s.active)
    {
        s.history.push_back(Status());
        if (s.history.size() > 8) s.history.pop_front();
    }
    s.active = job;
    s.result = {{"id",job->id},{"state","building"},{"finished",false},{"committed",false}};
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.queued = std::move(job);
    }
    s.wake.notify_one();
    return true;
}

bool SceneGeneration::Pending() const { return state_->active && !state_->result.at("finished").get<bool>(); }
uint64_t SceneGeneration::Id() const { return state_->serial; }

json SceneGeneration::Status(uint64_t id) const
{
    const auto& s = *state_;
    if (id && id != Id())
    {
        for (const auto& item : s.history)
            if (item.at("id") == id) return item;
        return nullptr;
    }
    json out = s.result;
    if (s.active)
    {
        out["cpu"] = s.active->build.Stats();
        if (s.active->done.load(std::memory_order_acquire)) out["cpu_ms"] = s.active->cpuMs;
        if (Pending()) out["elapsed_ms"] = Elapsed(s.active->start);
    }
    return out;
}

void SceneGeneration::Cancel()
{
    if (!Pending()) return;
    Fail("Cancelled");
    state_->result["state"] = "cancelled";
}

void SceneGeneration::Fail(const std::string& error)
{
    auto& s = *state_;
    if (!Pending()) return;
    s.active->build.Cancel();
    s.result.update({{"state","failed"},{"finished",true},{"error",error},{"elapsed_ms",Elapsed(s.active->start)}});
    std::shared_ptr<Scene> discarded;
    std::lock_guard<std::mutex> lock(s.active->publication);
    if (s.active->done.load(std::memory_order_acquire)) discarded = std::move(s.active->candidate);
}

std::shared_ptr<Scene> SceneGeneration::Poll(const Scene& live)
{
    auto& s = *state_;
    if (!Pending()) return nullptr;
    auto& job = *s.active;
    if (job.sceneRevision != live.Revision() || job.assetRevision != live.ProceduralAssets().Revision() ||
        (s.server && job.agentRevision != s.server->Revision()))
    {
        Fail("stale_revision: scene or host changed while loading");
        return nullptr;
    }
    if (!job.done.load(std::memory_order_acquire)) return nullptr;
    if (!job.candidate)
    {
        Fail(job.failure);
        return nullptr;
    }
    // A file-backed graph can change independently of the scene revision.
    // Reject the entire candidate before mixing new geometry with old collision.
    for (const auto& file : job.candidate->ProceduralAssets().files_)
        if (!file.second.Current())
        {
            Fail("Procedural mesh changed while loading: " + file.first);
            return nullptr;
        }
    s.result["state"] = "preparing";
    return job.candidate;
}

void SceneGeneration::Report(const json& progress) { state_->result["resources"] = progress; }

bool SceneGeneration::Commit(Scene& live)
{
    auto& s = *state_;
    if (!Poll(live)) return false;
    auto& job = *s.active;
    live.AdoptContents(std::move(*job.candidate));
    job.candidate.reset();
    live.BumpRevision("scene.load_async");
    s.result.update({{"state","ready"},{"finished",true},{"committed",true},
                     {"node_count",live.NodeCount()},{"elapsed_ms",Elapsed(job.start)}});
    return true;
}

void SceneGeneration::Attach(AgentServer& server, Scene& scene)
{
    state_->server = &server;
    server.RegisterCommand({"scene.load_async","scene","Prepare a replacement scene without advancing simulation.",
        R"({"type":"object","properties":{"path":{"type":"string"},"document":{"type":"object"},
        "workers":{"type":"integer","minimum":0,"maximum":16},"max_cpu_bytes":{"type":"integer","minimum":0}}})"_schema,
        AgentPermission::RuntimeMutate,false}, [this,&scene](const json& p,const AgentRequestContext&) {
        std::string error;
        if (!Start(scene,p,error)) return AgentResponse::Fail("invalid_params",error);
        return AgentResponse::Ok(Status());
    });
    for (bool cancel : {false,true})
    {
        server.RegisterCommand({cancel ? "scene.load_cancel" : "scene.load_status","scene",
            cancel ? "Cancel the specified pending load." : "Inspect load progress, timings and errors.",
            R"({"type":"object","properties":{"id":{"type":"integer","minimum":1}}})"_schema,
            cancel ? AgentPermission::RuntimeMutate : AgentPermission::ReadOnly,false},
            [this,cancel](const json& p,const AgentRequestContext&) {
                if ((cancel && !p.contains("id")) ||
                    (p.contains("id") && (!p.at("id").is_number_integer() || p.at("id") <= 0)))
                    return AgentResponse::Fail("invalid_params","Expected a positive load id.");
                const auto id = p.value("id",uint64_t{0});
                if (cancel && id == Id()) Cancel();
                auto result = Status(id);
                if (result.is_null()) return AgentResponse::Fail("not_found","Unknown load id.");
                return AgentResponse::Ok(std::move(result));
            });
    }
}
} // namespace Aurora
