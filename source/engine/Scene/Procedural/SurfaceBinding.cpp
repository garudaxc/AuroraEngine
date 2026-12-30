#include "Scene/Procedural/SurfaceBinding.h"
#include "Render/MeshGen/ProceduralMaterial.h"
#include "Render/MeshGen/MeshGraph.h"
#include "Render/MeshGen/SurfaceGraph.h"
#include "Scene/Procedural/ProceduralAssetLibrary.h"
#include "Scene/Procedural/ProceduralPrefab.h"
#include "Scene/SceneComponents.h"

namespace Aurora
{
using nlohmann::json;
json MaterialInput::Describe() const
{
    json names=json::array();
    for(unsigned i=0;i<MeshGen::MaskCount;++i)
        if(masks & (1u<<i)) names.push_back(MeshGen::MaskNames[i]);
    return {{"part",part},{"source_slot",source},{"slot",slot},{"masks",names},{"uv",uv},{"tangent",tangent}};
}

void RecordMaterialInputs(const MeshGen::RawTriangleMesh& mesh,const std::string& part,const std::string& replacement,
                          std::vector<MaterialInput>& inputs)
{
    std::map<uint16_t,size_t> lookup;
    for(auto& tri:mesh.triangles)
    {
        auto [it,added]=lookup.emplace(tri.matId,inputs.size());
        if(added)
        {
            const auto& name=mesh.materials.NameOf(tri.matId);
            inputs.push_back({part,name,replacement.empty()?name:replacement,
                mesh.masks.size()==mesh.positions.size()?mesh.processing.channels:0u});
        }
        auto& info=inputs[it->second];
        if(mesh.uvs.size()!=mesh.positions.size())
        {
            info.tangent=info.uv=false;
            continue;
        }
        const auto [a,b,c]=tri.idx;
        const auto u=mesh.uvs.at(b)-mesh.uvs.at(a), v=mesh.uvs.at(c)-mesh.uvs.at(a);
        float det=u.x*v.y-u.y*v.x;
        if(!std::isfinite(det)) info.uv=false;
        if(!info.uv || std::abs(det)<1e-12f) info.tangent=false;
    }
}

namespace
{
using BindingDesc=MeshGen::ProceduralMaterialDesc;
bool Resolve(const json& slots,const ProceduralAssetLibrary& library,const std::string& variant,
             std::map<std::string,BindingDesc>& materials,std::string& error)
try
{
    if(!slots.is_object()) throw std::invalid_argument("expected material slots");
    for(auto& item:slots.items())
    {
        const json* def=&item.value();
        if(def->is_string())
        {
            auto* named=library.FindMaterial(def->get<std::string>());
            if(!named) throw std::invalid_argument(item.key()+": unknown material "+def->dump());
            if(named->parsed)
            {
                const auto& desc=*named->parsed;
                if (!variant.empty() && !desc.variants.empty())
                {
                    if (!desc.variants.count(variant))
                        throw std::invalid_argument(item.key()+": unknown variant "+variant);
                    materials[item.key()]=*desc.variants.at(variant);
                }
                else materials[item.key()]=desc;
                continue;
            }
            def=&named->definition;
        }
        auto& parsed=materials[item.key()];
        if(!MeshGen::ParseProceduralMaterial(item.key(),
            variant.empty() || !def->contains("variants") ? *def : MeshGen::MaterialVariant(*def,variant),parsed,error))
            return false;
        if(parsed.surface && !parsed.surface->missing.empty())
        {
            error=item.key()+": missing inputs "+json(parsed.surface->missing).dump();
            return false;
        }
    }
    return true;
}
catch(const std::exception& e) {error=e.what();return false;}

bool Check(const std::vector<MaterialInput>& inputs,const std::map<std::string,BindingDesc>& materials,
           unsigned lod,std::string& error)
{
    for(const auto& item:inputs)
    {
        auto it=materials.find(item.slot);
        if(it==materials.end()) it=materials.find("default");
        if(it==materials.end()) continue;
        const auto& mat=it->second;
        std::string reason;
        if(mat.HasAnyTexture() && !item.uv) reason="missing UV";
        if(mat.surface && mat.surface->Has("normal") && !item.tangent) reason="invalid tangent UV";
        for(unsigned channel=0;channel<MeshGen::MaskCount;++channel)
            if((mat.requiredMasks & ~item.masks) & (1u<<channel))
                reason=std::string("missing mask ")+MeshGen::MaskNames[channel];
        if(!reason.empty())
        {
            error=item.part+" LOD "+std::to_string(lod)+" slot "+item.slot+": "+reason;
            return false;
        }
    }
    return true;
}
} // namespace
bool CheckMeshSlots(const json& slots,const ProceduralAssetLibrary& library,std::string& error)
{
    std::map<std::string,BindingDesc> materials;
    return Resolve(slots,library,{},materials,error);
}
bool CheckGroupInputs(const PrefabGeometry& group,const ProceduralAssetLibrary& library,std::string& error,
                      const std::string& variant)
{
    std::map<std::string,BindingDesc> materials;
    if(!Resolve(group.materials,library,variant,materials,error)) return false;
    for(unsigned i=0;i<group.levels.size();++i)
        if(!Check(group.levels[i].inputs,materials,i,error)) return false;
    return true;
}
bool CheckModelInputs(const ModelComponent& model,const ProceduralAssetLibrary& library,std::string& error)
{
    if(model.prefabGeometry_) return CheckGroupInputs(*model.prefabGeometry_,library,error,model.prefabMaterialVariant_);
    if(model.source_!=ModelSource::Procedural && model.source_!=ModelSource::Primitive) return true;
    const auto* mesh=model.source_==ModelSource::Procedural?library.FindModelMesh(model.proceduralAsset_):nullptr;
    json slots=mesh?mesh->materials:json::object();
    if(!model.proceduralMaterial_.empty()) slots["default"]=model.proceduralMaterial_;
    for(auto& item:model.proceduralMaterialOverrides_.items()) slots[item.key()]=item.value();
    if(slots.empty()) return true;
    std::map<std::string,BindingDesc> materials;
    if(!Resolve(slots,library,{},materials,error)) return false;
    if(std::none_of(materials.begin(),materials.end(),[](auto& m){return m.second.HasAnyTexture() || m.second.requiredMasks;}))
        return true;
    if(!mesh)
    {
        if(model.source_==ModelSource::Primitive)
            return Check({{"primitive","default","default",0,true,true}},materials,0,error);
        return true; // Standalone file meshes are linked by the renderer when the file opens.
    }
    const auto key = model.proceduralParams_.dump();
    auto cached = mesh->inputs.find(key);
    if(cached != mesh->inputs.end()) return Check(cached->second,materials,0,error);
    MeshGen::MeshNodeValue raw;
    auto* source=mesh->PreparedRaw(model.proceduralParams_);
    if(!source)
    {
        if(!MeshGen::MeshGraph::EvaluateNode(mesh->meshGraph,"",raw,error,model.proceduralParams_)) return false;
        source=&raw.mesh;
    }
    std::vector<MaterialInput> inputs;
    RecordMaterialInputs(*source,model.proceduralAsset_,"",inputs);
    if(mesh->inputs.size()>=64) mesh->inputs.erase(mesh->inputs.begin());
    mesh->inputs.emplace(key,inputs);
    return Check(inputs,materials,0,error);
}
} // namespace Aurora
