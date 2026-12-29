#pragma once

#include "tinygltf/json.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace Aurora
{
class Scene;
namespace MeshGen { struct RawTriangleMesh; struct ProceduralModelData; }

// One private scene per build. Only Cancel, Cancelled and Stats may be called
// concurrently with preparation. No scene or device pointers outlive a batch.
class ProceduralBuild
{
public:
    ProceduralBuild(unsigned workers, std::uint64_t maxBytes);
    ~ProceduralBuild();
    bool Prepare(Scene& candidate, std::string& error);
    void Cancel();
    bool Cancelled() const;
    nlohmann::json Stats() const;
    void Finish();

    // Called by CPU compilers on the loader thread. Batches join before returning
    // and propagate exceptions to the loader. Workers never wait on other tasks.
    void Run(std::size_t count, const std::function<void(std::size_t)>& job);
    void AccountPart(const MeshGen::RawTriangleMesh& mesh);
    void AccountLevel(const MeshGen::ProceduralModelData& mesh);
    void PrepareInstances(Scene& candidate, bool derived);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace Aurora
