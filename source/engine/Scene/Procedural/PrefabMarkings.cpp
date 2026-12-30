#include "Scene/Procedural/ProceduralPrefab.h"
#include "Scene/InstanceComponent.h"
#include "Scene/Procedural/ProceduralAssetLibrary.h"
#include "Scene/Scene.h"
#include "Render/TextureGen/SurfacePlan.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace Aurora
{
namespace
{
using nlohmann::json;
using namespace TextureGen;

struct Glyph
{
    std::array<GltfStaticVertex,4> vertices;
    int last;
};
struct Chunk
{
    std::string ink, owner;
    std::shared_ptr<const MarkingPage> page;
    Transform local;
    std::vector<Glyph> glyphs;
    AABB centers;
    float radius=0;
};
void Append(Chunk& dst,const Marking& mark,const Transform& transform,float offset,uint32_t glyph,
            const std::array<float,4>& visibility)
{
    const float h=mark.height, halfWidth=h*(mark.icon.empty()?0.405f:0.54f);
    const auto columns=dst.page->size/MarkingPage::Cell;
    const auto cell=glyph%MarkingPage::Capacity;
    const float cx=float(cell%columns)*64+32, cy=float(cell/columns)*64+32;
    auto& quad=dst.glyphs.emplace_back();
    quad.last=mark.lastLod;
    const auto normal=transform.TransformDirection({0,-1,0});
    for (size_t i=0;i<4;++i)
    {
        const float x=i==0 || i==3 ? -1.f : 1.f, y=i<2 ? -1.f : 1.f;
        const auto p=transform.TransformPoint({offset+x*halfWidth,0,y*h*.54f});
        auto& v=quad.vertices[i];
        v.position={p.x,p.y,p.z};
        v.normal={normal.x,normal.y,normal.z};
        // In a batched ink mesh there is no normal map. Reuse the tangent
        // attribute for the placement center and maximum projected distance.
        v.tangent=visibility;
        v.uv0={(cx+x*(mark.icon.empty()?22.f:30.f))/dst.page->size,1-(cy-y*30.f)/dst.page->size};
    }
}
std::shared_ptr<const PrefabGeometry> Geometry(Chunk& chunk,const PrefabAssembly& plan,
                                               ProceduralAssetLibrary& library)
{
    // Coarser levels see a prefix of the same index buffer.
    std::stable_sort(chunk.glyphs.begin(),chunk.glyphs.end(),
        [](const Glyph& a,const Glyph& b) { return a.last>b.last; });
    std::string signature="ink-2/"+chunk.page->key+chunk.ink;
    signature.reserve(signature.size()+chunk.glyphs.size()*sizeof(Glyph)+16);
    const auto& lods=plan.groups.front().geometry->levels;
    for (auto& level:lods) signature.append(reinterpret_cast<const char*>(&level.threshold),sizeof(float));
    for (auto& glyph:chunk.glyphs)
    {
        signature.append(reinterpret_cast<const char*>(glyph.vertices.data()),sizeof(glyph.vertices));
        signature.push_back(char(glyph.last));
    }
    const auto key="marking/"+ContentKey(signature);
    if (auto cached=library.FindGeometry(key)) return cached;
    auto geometry=std::make_shared<PrefabGeometry>();
    geometry->markingPage=chunk.page;
    const auto rgb=std::stoul(chunk.ink.substr(1),nullptr,16);
    geometry->ink={float(rgb>>16)/255.f,float((rgb>>8)&255)/255.f,float(rgb&255)/255.f,1};
    for (size_t level=0;level<lods.size();++level)
    {
        auto& target=geometry->levels.emplace_back();
        target.threshold=lods[level].threshold;
        auto& mesh=target.mesh;
        if (level)
        {
            const auto end=std::partition_point(chunk.glyphs.begin(),chunk.glyphs.end(),
                [level](const Glyph& g) { return g.last>=int(level); });
            target.sharedIndexCount=static_cast<uint32_t>(end-chunk.glyphs.begin())*6;
            mesh.bounds=geometry->bounds;
            continue;
        }
        mesh.vertices.reserve(chunk.glyphs.size()*4);
        mesh.indices.reserve(chunk.glyphs.size()*6);
        for (auto& glyph:chunk.glyphs)
        {
            auto base=uint32_t(mesh.vertices.size());
            for (auto& v:glyph.vertices)
            {
                mesh.vertices.push_back(v);
                mesh.bounds.Merge({v.position[0],v.position[1],v.position[2]});
            }
            mesh.indices.insert(mesh.indices.end(),{base,base+1,base+2,base,base+2,base+3});
        }
        if (!mesh.indices.empty())
        {
            mesh.subMeshes.push_back({"ink",0,uint32_t(mesh.indices.size()),mesh.bounds});
            geometry->bounds.Merge(mesh.bounds);
        }
        else mesh.bounds=geometry->bounds;
    }
    library.CacheGeometry(key,geometry);
    return geometry;
}
void Check(bool ok,const std::string& message)
{
    if (!ok) throw std::invalid_argument(message);
}

std::string Text(const Marking& mark,const PrefabPlacement& placement)
{
    if (auto it=placement.labels.find(mark.path); it!=placement.labels.end()) return it->second;
    auto text=mark.text;
    if (mark.digits)
    {
        auto digits=std::to_string(placement.serial);
        Check(digits.size()<=mark.digits,mark.path+": serial exceeds reserved digits");
        text+=std::string(mark.digits-digits.size(),'0')+digits;
    }
    return text;
}
} // namespace

bool PrefabInstance::PrepareAppearance(PrefabAssembly& plan,const std::vector<InstanceRecord>& records,
                                       ProceduralAssetLibrary& library,std::string& error)
try
{
    std::map<std::string,json> icons;
    std::set<std::string> editable;
    bool needsSerial=false;
    for (auto& mark:plan.markings)
    {
        if (!mark.icon.empty()) icons.emplace(mark.icon,mark.paths);
        else editable.insert(mark.path);
        needsSerial |= mark.digits>0;
    }
    auto* explicitRows=instances.contains("explicit_instances")?&instances.at("explicit_instances"):nullptr;
    if (plan.markings.empty() && materialVariant.empty() && !serialStart &&
        (!explicitRows || std::none_of(explicitRows->begin(),explicitRows->end(),[](const auto& row) {
            return row.contains("variant") || row.contains("placement_id") || row.contains("serial") || row.contains("labels");
        })))
        return true;

    Check(records.size()<=100000 && records.size()*plan.markings.size()<=100000,
          "Prefab appearance exceeds 100000 placements or labels");
    if (!sourceId) sourceId=Owner()?Owner()->Id():1;
    plan.sourceId=sourceId;
    std::set<uint32_t> occupied;
    std::set<std::string> usedIds;
    if (auto* scene=OwnerScene())
        for (const auto* other:scene->FindComponents<PrefabInstance>(false))
        {
            if (other==this || !other->LastBuild()) continue;
            for (const auto& row:other->LastBuild()->placements)
            {
                if (other->sourceId==sourceId) usedIds.insert(row.id);
                if (row.serial) occupied.insert(row.serial);
            }
        }
    if (needsSerial && !serialStart)
        serialStart=occupied.empty()?1:*occupied.rbegin()+1;
    // Replacing a distribution may change its order. For an explicit ID the
    // assigned serial belongs to the ID. Save only exceptions to start+index.
    if (needsSerial && explicitRows && lastBuild_ && sourceId==lastBuild_->sourceId)
    {
        std::map<std::string,uint32_t> existing;
        for (const auto& item:lastBuild_->placements)
            if (item.serial) existing.emplace(item.id,item.serial);
        auto reserved=occupied;
        for (auto& row:*explicitRows)
        {
            if (row.contains("serial"))
            {
                if (row["serial"].is_number_unsigned()) reserved.insert(row["serial"].get<uint32_t>());
                continue;
            }
            if (row.contains("placement_id"))
            {
                auto match=existing.find(row.at("placement_id").get<std::string>());
                if (match!=existing.end()) reserved.insert(match->second);
            }
        }
        for (uint32_t i=0;i<explicitRows->size();++i)
        {
            auto& row=explicitRows->at(i);
            if (!row.contains("placement_id") || row.contains("serial")) continue;
            auto match=existing.find(row.at("placement_id").get<std::string>());
            uint32_t serial=serialStart+i;
            if (match!=existing.end()) serial=match->second;
            else if (reserved.count(serial)) serial=*reserved.rbegin()+1;
            if (serial!=serialStart+i) row["serial"]=serial;
            reserved.insert(serial);
        }
    }
    std::set<std::string> declared;
    for (auto& g:plan.groups)
        for (auto& ref:g.geometry->materials)
        {
            auto* def=&ref;
            if (ref.is_string())
            {
                auto* named=library.FindMaterial(ref.get<std::string>());
                if (!named) throw std::invalid_argument("Unknown placement material");
                def=&named->definition;
            }
            if (def->contains("variants"))
                for (auto& v:def->at("variants").items()) declared.insert(v.key());
        }
    const json empty=json::object();
    for (uint32_t i=0;i<records.size();++i)
    {
        if (excluded.count(i)) continue;
        const auto& row=explicitRows && i<explicitRows->size()?explicitRows->at(i):empty;
        auto& p=plan.placements.emplace_back();
        p.index=i;
        p.id=row.value("placement_id",std::to_string(seed)+"-"+std::to_string(i));
        Check(!p.id.empty() && p.id.size()<=80 && usedIds.insert(p.id).second,
              "Duplicate or invalid placement_id "+p.id);
        p.variant=row.value("variant",materialVariant);
        Check(p.variant.empty() || declared.count(p.variant),"Unknown material variant "+p.variant);
        ++plan.variants[p.variant];
        if (row.contains("serial"))
            Check(row.at("serial").is_number_integer() && row.at("serial")>0 && row.at("serial")<=999999999,
                  "Invalid serial for "+p.id);
        p.serial=row.value("serial",serialStart?serialStart+i:0u);
        if (p.serial) Check(p.serial<=999999999 && occupied.insert(p.serial).second,
                            "Duplicate or invalid serial "+std::to_string(p.serial));
        if (row.contains("labels"))
        {
            Check(row.at("labels").is_object(),"Expected label overrides");
            p.labels=row.at("labels").get<std::map<std::string,std::string>>();
            for (auto& label:p.labels)
            {
                Check(editable.count(label.first)!=0,"Unknown text marking "+label.first);
                MarkingAtlas::ValidateText(label.second);
            }
        }
        for (auto& mark:plan.markings)
            if (mark.icon.empty()) p.labels[mark.path]=Text(mark,p);
    }
    for (auto& item:plan.variants)
        if (!item.first.empty())
            for (auto& g:plan.groups)
                if (!CheckGroupInputs(*g.geometry,library,error,item.first)) return false;
    if (plan.markings.empty()) return true;
    auto atlas=MarkingAtlas::Build(icons);
    std::map<std::string,Chunk> chunks;
    size_t quads=0;
    const auto& lods=plan.groups.front().geometry->levels;
    const auto& sphere=plan.lodSphere;
    const Vector3f center(sphere.x,sphere.y,sphere.z);
    const bool separate=plan.placements.size()==1;
    for (const auto& placement:plan.placements)
    {
        const auto& record=records.at(placement.index);
        const auto placementMatrix=BuildInstanceLocalMatrix(record);
        for (auto& mark:plan.markings)
        {

            const auto parent=mark.parent.GetMatrix()*placementMatrix;
            auto pose=separate?mark.local:Transform::FromMatrix(mark.local.GetMatrix()*parent);
            auto pos=record.position;
            auto cell=[](float v){return std::to_string(int64_t(std::floor(v/48.f)));};
            const auto chunk=separate?mark.root:cell(pos.x)+"_"+cell(pos.y)+"_"+cell(pos.z);
            auto emit=[&](const std::string& key,float offset) {
                auto glyph=atlas.glyphs.at(key);
                auto& block=chunks[chunk+"_"+mark.color.substr(1)+"_"+std::to_string(glyph/MarkingPage::Capacity)];
                block.ink=mark.color;
                block.page=atlas.pages.at(glyph/MarkingPage::Capacity);
                if (separate) { block.local=Transform::FromMatrix(parent); block.owner=mark.root; }
                Check(++quads<=100000 && chunks.size()<=512,"Exceeded 100000 marking quads or 512 blocks");
                std::array<float,4> visibility{};
                if (!separate)
                {
                    auto localCenter=center*placementMatrix;
                    const float radius=sphere.w*record.scale.x;
                    block.centers.Merge(localCenter);
                    block.radius=(std::max)(block.radius,radius);
                    const size_t after=size_t(mark.lastLod)+1;
                    if (after<lods.size() && lods[after].threshold>0)
                        visibility={localCenter.x,localCenter.y,localCenter.z,radius/lods[after].threshold};
                }
                Append(block,mark,pose,offset,glyph,visibility);
            };
            if (!mark.icon.empty()) emit(mark.icon,0);
            else
            {
                const auto& text=placement.labels.at(mark.path);
                for (size_t i=0;i<text.size();++i)
                    if (text[i]!=' ') emit(std::string(1,text[i]),(float(i)-.5f*(text.size()-1))*mark.height*.86f);
            }
        }
    }
    for (auto& [key,chunk]:chunks)
    {
        std::string name="mark_"+key;
        std::replace(name.begin(),name.end(),'/','.');
        // Conservative CPU block selection, followed by per-placement clipping
        // in the vertex shader. A separate movable marking follows its owner.
        const auto local=separate?chunk.local.Inverse().TransformPoint(center):
            (chunk.centers.vMin+chunk.centers.vMax)*.5f;
        const float radius=separate?sphere.w:chunk.radius+(chunk.centers.vMax-local).Length();
        plan.blocks.push_back({name,chunk.local,Geometry(chunk,plan,library),chunk.glyphs.size(),
                               {local.x,local.y,local.z,radius},chunk.owner});
    }
    return true;
}
catch (const std::exception& e)
{
    error=e.what();
    return false;
}
} // namespace Aurora
