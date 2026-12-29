#pragma once

#include "Core/AgentTypes.h"
#include "Render/MeshGen/MeshGenTypes.h"
#include "Render/MeshGen/Sdf3D.h"
#include "tinygltf/json.hpp"

#include <filesystem>
#include <string>

namespace Aurora::MeshGen
{

struct MeshNodeSample
{
    bool hit = false;
    float value = 0.0f; // Local Z (mesh/height2d) or signed distance (sdf2d/sdf3d).
    Vector3f position = Vector3f::ZERO;
    Vector3f normal = Vector3f::ZERO;
    Vector2f uv = Vector2f::ZERO;
    VertexMasks masks{};
    std::uint16_t matId = 0;
    std::uint32_t triangle = 0;
};

// Owns only the requested result and its live field dependencies, never the full DAG.
struct MeshNodeValue
{
    std::string id;
    std::string type;
    RawTriangleMesh mesh;
    Height2DPtr height2d;
    Sdf2DPtr sdf2d;
    Sdf3DPtr sdf3d;
    MaterialSlotTable materials;
    float creaseAngleDeg = 45.0f;

    // In graph-local coordinates. For mesh queries, project along -Z from above the
    // entire mesh. Return the uppermost face at each XY, preserving misses and order.
    bool Sample(const std::vector<Vector3f>& points, std::vector<MeshNodeSample>& out,
        std::string& error, float epsilon = 0.001f) const;
};

class MeshGraph
{
public:
    MeshGraph() = default;

    static bool FromJson(const nlohmann::json& doc, MeshGraph& outGraph, std::string& error);
    static bool Load(const std::filesystem::path& file, MeshGraph& outGraph, std::string& error);

    const nlohmann::json& RawJson() const { return doc_; }

    // Substitutes {"$param": "<name>"} references using defaults merged with paramOverrides.
    bool ResolveWithParams(const nlohmann::json& paramOverrides, nlohmann::json& outResolved, std::string& error) const;

    // Pure CPU validation: checks cycles, port types, unknown fields, ranges, and budgets.
    bool Validate(std::string& error,
        const nlohmann::json& paramOverrides = nlohmann::json::object(),
        const MeshEvalBudget& budget = {}) const;

    // Evaluates reachable DAG nodes and emits finalized multi-SubMesh ProceduralModelData.
    bool Evaluate(ProceduralModelData& outModel,
        std::string& error,
        const nlohmann::json& paramOverrides = nlohmann::json::object(),
        const MeshEvalBudget& budget = {},
        RawTriangleMesh* keepRaw = nullptr) const;

    // Evaluates only the requested node and its dependencies. Empty node selects output.
    // Unlike the model path this accepts a field as the result, without meshing it.
    static bool EvaluateNode(const nlohmann::json& doc, const std::string& node, MeshNodeValue& out,
        std::string& error,
        const nlohmann::json& paramOverrides = nlohmann::json::object(),
        const MeshEvalBudget& budget = {});

    // Self-describing schema for Agent discovery (summary or full detail).
    static nlohmann::json DescribeSchema(AgentDetailLevel detail);

private:
    nlohmann::json doc_;
};

} // namespace Aurora::MeshGen
