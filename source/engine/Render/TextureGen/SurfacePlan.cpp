#include "SurfacePlan.h"
#include "Core/DeterministicRandom.h"
#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace Aurora::TextureGen
{
using nlohmann::json;
std::string ContentKey(std::string_view data)
{
    char hex[17]{};
    std::snprintf(hex,sizeof(hex),"%016llx",static_cast<unsigned long long>(HashString64(data)));
    return hex;
}
uint32_t ImageSize::Levels() const
{
    uint32_t levels=1;
    for(uint32_t edge=(std::max)(width,height);edge>1;edge>>=1) ++levels;
    return levels;
}
uint64_t ImageSize::Bytes(bool mips) const
{
    uint64_t pixels=0;
    auto w=width,h=height;
    for(uint32_t i=0;i<(mips?Levels():1);++i)
    {
        pixels+=uint64_t(w)*h;
        w=(std::max)(w/2,1u);
        h=(std::max)(h/2,1u);
    }
    return pixels*(format==TextureOutput::RGBA8?4:format==TextureOutput::R16F?2:8);
}
ImageSize SurfaceNode::Size() const
{
    return {step.params.width,step.params.height,step.scalar ? TextureOutput::R16F : TextureOutput::RGBA16F};
}
uint32_t SurfacePlan::MaxEdge() const
{
    uint32_t edge=1;
    for(auto& out:maps)
        if(out.Active()) edge=(std::max)({edge,out.size.width,out.size.height});
    return edge;
}

std::vector<bool> SurfacePlan::RequiredNodes(unsigned targets) const
{
    std::vector<bool> used(nodes.size());
    for(size_t i=0;i<MapCount;i++)
        if(targets & (1u<<i))
            for(auto id:maps[i].sources)
                if(id!=NoStep) used.at(id)=true;
    for(size_t i=nodes.size();i-->0;)
        if(used[i])
            for(auto src:nodes[i].step.sources) used.at(src)=true;
    return used;
}

void SurfacePlan::Finalize()
{
    if(nodes.size()>2048) throw std::invalid_argument("material exceeds 2048 expanded steps");
    maps={};
    scratch.clear();
    temporaryBytes=residentBytes=0;
    dispatches=sharedNodes=mipDispatches=packDispatches=0;
    auto bind=[&](Map target, size_t lane,const char* ch)
    {
        auto it=channels.find(ch);
        if(it==channels.end()) return;
        auto& out=maps[size_t(target)];
        out.sources[lane]=it->second.node;
        out.size.width=(std::max)(out.size.width,it->second.width);
        out.size.height=(std::max)(out.size.height,it->second.height);
    };
    bind(Map::Base,0,"base_color");
    bind(Map::Base,1,"opacity");
    bind(Map::Normal,0,"normal");
    bind(Map::Orm,0,"ao");
    bind(Map::Orm,1,"roughness");
    bind(Map::Orm,2,"metallic");
    bind(Map::Orm,3,"paint_contribution");
    bind(Map::Emissive,0,"emissive");
    if(hdr) maps[size_t(Map::Emissive)].size.format=TextureOutput::RGBA16F;

    // The alpha-weighted paint contribution must use the same footprint as the base.
    if(paint)
    {
        auto& base=maps[size_t(Map::Base)];
        auto& orm=maps[size_t(Map::Orm)];
        orm.size.width=base.size.width;
        orm.size.height=base.size.height;
    }
    auto live=RequiredNodes(~0u);
    std::vector<size_t> consumers(nodes.size());
    for(size_t i=0;i<nodes.size();++i)
    {
        auto& n=nodes[i];
        n.scratch=NoStep;
        n.step.lastRead=i;
        if(!live[i]) continue;
        auto& p=n.step.params;
        std::string identity(reinterpret_cast<const char*>(&p),sizeof(p));
        identity+=n.step.scalar?'S':'V';
        identity+=n.step.slot;
        for(auto src:n.step.sources)
        {
            if(src>=i) throw std::invalid_argument("invalid surface graph order");
            nodes[src].step.lastRead=i;
            ++consumers[src];
            identity+=nodes[src].key;
        }
        n.key=ContentKey(identity);
    }
    key.clear();
    for(size_t i=0;i<MapCount;++i)
    {
        auto& out=maps[i];
        std::string signature=std::string("surface-v1/")+MapNames[i];
        bool any=false;
        for(auto src:out.sources)
        {
            if(src==NoStep) {signature+="-";continue;}
            any=true;
            ++consumers[src];
            nodes[src].step.lastRead=nodes.size()+i;
            signature+=nodes[src].key;
        }
        if(!any) continue;
        auto& size=out.size;
        if(i==size_t(Map::Normal))
        {
            const auto& p=nodes[out.sources[0]].step.params;
            out.signedNormal=p.op==Op::NormalFromHeight && p.mode==0;
        }
        if(i==size_t(Map::Base)) signature.append(reinterpret_cast<const char*>(&cutoff),sizeof(cutoff));
        if(i==size_t(Map::Orm) && paint)
            signature+=maps[size_t(Map::Base)].key;
        signature+=json::array({size.width,size.height,int(size.format),out.signedNormal}).dump();
        out.key=ContentKey(signature);
        key+=out.key;
        residentBytes+=size.Bytes(true);
        ++packDispatches;
        mipDispatches+=size.Levels()-1;
    }
    key=ContentKey(key);
    // Slot lifetime ends *after* its final consumer has executed. Never alias a pass input and output.
    std::vector<size_t> busy;
    for(size_t i=0;i<nodes.size();++i)
    {
        auto& n=nodes[i];
        if(!live[i] || n.step.params.op==Op::Input) continue;
        if(consumers[i]>1) ++sharedNodes;
        ++dispatches;
        const auto spec=n.Size();
        size_t slot=0;
        while(slot<busy.size() && (busy[slot]>=i || !(scratch[slot]==spec))) ++slot;
        if(slot==busy.size())
        {
            busy.push_back(0);
            scratch.push_back(spec);
            temporaryBytes+=spec.Bytes(false);
        }
        busy[slot]=n.step.lastRead;
        n.scratch=slot;
    }
    if(Work()>4096) throw std::invalid_argument("surface plan exceeds 4096 passes");
}

SurfacePlan SurfacePlan::Preview(uint32_t edge) const
{
    if(!edge || edge>2048) throw std::invalid_argument("invalid preview size");
    auto preview=*this;
    auto resize=[&](uint32_t& w,uint32_t& h)
    {
        const uint32_t largest=(std::max)(w,h);
        if(largest<=edge) return;
        w=(std::max)(1u,(edge*w+largest/2)/largest);
        h=(std::max)(1u,(edge*h+largest/2)/largest);
    };
    for(auto& node:preview.nodes)
    {
        auto& p=node.step.params;
        if(p.op==Op::NormalFromHeight)
        {
            auto w=p.width,h=p.height;
            resize(p.width,p.height);
            p.p[0]*=float(p.width)/w;
            if(p.p[2]!=0) p.p[2]*=float(p.height)/h;
        }
        else resize(p.width,p.height);
    }
    for(auto& channel:preview.channels) resize(channel.second.width,channel.second.height);
    preview.Finalize();
    return preview;
}
SurfacePlan SurfacePlan::Branch(const std::string& name) const
{
    auto it=named.find(name);
    if(it==named.end()) throw std::invalid_argument("unknown surface node: "+name);
    auto branch=*this;
    branch.channels.clear();
    branch.hdr=branch.paint=false;
    branch.cutoff=0;
    const auto& p=nodes.at(it->second).step.params;
    branch.channels.emplace(p.op==Op::NormalFromHeight?"normal":"base_color",
                            SurfaceChannel{it->second,name,p.width,p.height});
    branch.Finalize();
    // An inspection branch may be complete even if a sibling root is not.
    const auto used=branch.RequiredNodes(~0u);
    branch.missing.clear();
    for(size_t i=0;i<used.size();++i)
        if(used[i] && nodes[i].step.params.op==Op::Input && nodes[i].external.empty())
            branch.missing.insert(nodes[i].step.slot);
    return branch;
}
json SurfacePlan::Describe(bool full) const
{
    json outputs=json::object(),details=json::array();
    for(size_t i=0;i<MapCount;++i)
    {
        const auto& out=maps[i];
        if(!out.Active()) continue;
        outputs[MapNames[i]]={{"key",out.key},{"width",out.size.width},{"height",out.size.height},
            {"format",out.size.format==TextureOutput::RGBA8?"rgba8":"rgba16f"},{"levels",out.size.Levels()},
            {"bytes",out.size.Bytes(true)}};
    }
    json result={{"key",key},{"outputs",outputs},{"graph_dispatches",dispatches},{"shared_nodes",sharedNodes},
        {"pack_dispatches",packDispatches},{"mip_dispatches",mipDispatches},{"dispatches",Work()},
        {"resident_bytes",residentBytes},{"temporary_bytes",temporaryBytes},{"peak_bytes",residentBytes+temporaryBytes},
        {"required_inputs",required},{"missing_inputs",missing},{"recipes",recipes}};
    if(full)
    {
        for(size_t i=0;i<nodes.size();++i)
        {
            const auto& n=nodes[i];
            if(n.scratch==NoStep && n.step.params.op!=Op::Input) continue;
            details.push_back({{"id",i},{"name",n.step.name},{"op",int(n.step.params.op)},{"sources",n.step.sources},
              {"key",n.key},{"last_read",n.step.lastRead},{"scratch",n.scratch==NoStep?json(nullptr):json(n.scratch)}});
        }
        result["steps"]=std::move(details);
    }
    return result;
}
} // namespace Aurora::TextureGen
