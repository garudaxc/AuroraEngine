#pragma once

#include "Core/AgentTypes.h"
#include "Render/MeshGen/MeshGenTypes.h"
#include "tinygltf/json.hpp"

#include <filesystem>
#include <string>

namespace Aurora::MeshGen
{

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
        const MeshEvalBudget& budget = {}) const;

    // Self-describing schema for Agent discovery (summary or full detail).
    static nlohmann::json DescribeSchema(AgentDetailLevel detail);

private:
    nlohmann::json doc_;
};

} // namespace Aurora::MeshGen
