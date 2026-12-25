#pragma once

#include "Render/MeshGen/MeshGraph.h"

namespace Aurora
{
AgentResponse PreviewMeshNode(MeshGen::MeshNodeValue& node, const nlohmann::json& params);
}
