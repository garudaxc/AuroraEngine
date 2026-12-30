#pragma once
#include "Render/MeshGen/MeshGenTypes.h"
#include "tinygltf/json.hpp"
#include <string>
#include <vector>

namespace Aurora
{
class ProceduralAssetLibrary;
class ModelComponent;
struct PrefabGeometry;
struct MaterialInput
{
    std::string part,source,slot;
    unsigned masks=0;
    bool uv=true, tangent=true;
    nlohmann::json Describe() const;
};
void RecordMaterialInputs(const MeshGen::RawTriangleMesh& mesh, const std::string& part, const std::string& replacement,
                          std::vector<MaterialInput>& inputs);
bool CheckGroupInputs(const PrefabGeometry& group,const ProceduralAssetLibrary& library,std::string& error,
                      const std::string& variant={});
bool CheckModelInputs(const ModelComponent& model,const ProceduralAssetLibrary& library,std::string& error);
bool CheckMeshSlots(const nlohmann::json& slots,const ProceduralAssetLibrary& library,std::string& error);
} // namespace Aurora
