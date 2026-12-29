#pragma once

#include "tinygltf/json.hpp"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace Aurora
{
class AgentServer;
class Scene;
bool SaveSceneDocument(const std::string& path, const nlohmann::json& document, std::string& error);

// Host-thread facade. The coordinator owns the detached scene until Poll returns it.
// Only one running and one queued build are retained, even while scrubbing edits.
class SceneGeneration
{
public:
    SceneGeneration();
    ~SceneGeneration();
    SceneGeneration(const SceneGeneration&) = delete;
    SceneGeneration& operator=(const SceneGeneration&) = delete;

    void Attach(AgentServer& server, Scene& scene);
    void SetHostFiles(nlohmann::json files, std::filesystem::path effectDirectory = {});
    bool Finalize(const Scene& scene, const std::string& path, const nlohmann::json& context, std::string& error) const;
    const nlohmann::json& Context() const;
    void Shutdown();
    bool Start(const Scene& scene, const nlohmann::json& request, std::string& error);
    bool Pending() const;
    std::uint64_t Id() const;
    nlohmann::json Status(std::uint64_t id = 0) const;
    void Cancel();
    void Fail(const std::string& error);
    std::shared_ptr<Scene> Poll(const Scene& live);
    void Report(const nlohmann::json& progress);
    // Caller has checked dependencies, submitted the last resource frame and
    // prepared host bindings. It is responsible for publishing the matching resources.
    bool Commit(Scene& live);

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace Aurora
