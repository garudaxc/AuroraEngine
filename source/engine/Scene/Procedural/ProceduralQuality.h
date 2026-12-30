#pragma once
#include "Render/MeshGen/MeshGraph.h"
#include "Render/MeshGen/MeshQuality.h"
namespace Aurora::ProceduralQuality
{
void DescribeProcessing(const MeshGen::MeshProcessingStats&, nlohmann::json&);
void ReadCompiledMesh(const MeshGen::ProceduralModelData&, MeshGen::MeshNodeValue&);
bool Analyze(const MeshGen::MeshNodeValue&, const nlohmann::json&, MeshGen::MeshQuality&, std::string&);
AgentResponse QualityReport(const MeshGen::MeshNodeValue&, const nlohmann::json&, const MeshGen::MeshQuality&,
                            AgentDetailLevel);
} // namespace Aurora::ProceduralQuality
