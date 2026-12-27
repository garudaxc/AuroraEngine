#include "SurfaceGraph.h"
#include "Core/DeterministicRandom.h"
#include <algorithm>
#include <stdexcept>

namespace Aurora::MeshGen
{
namespace
{
using nlohmann::json;

// Lower each preset to ordinary graph nodes. All masks are scalar and shared by the
// affected channels. Generated names occupy a namespace reserved by the compiler.
struct Layers
{
    json& nodes;
    std::string prefix;
    std::string Node(const std::string& id,json def)
    {
        const auto key=prefix+id;
        if(nodes.size()>=2048 || nodes.contains(key))
            throw std::invalid_argument("layer expansion overflow or duplicate node: "+key);
        nodes[key]=std::move(def);
        return key;
    }
    std::string Constant(const std::string& name,const json& value)
    {
        return Node(name,{{"op","Constant"},{"value",value}});
    }
    std::string Noise(const std::string& id,int f,int oct=4)
    {
        return Node(id,{{"op","FBM"},{"frequency",f},{"octaves",oct},{"gain",.56},
                        {"offset",uint32_t(HashString64(prefix+id))}});
    }
    std::string Range(const std::string& id,const std::string& src,float lo,float hi)
    {
        return Node(id,{{"op","Remap"},{"source",src},{"min",lo},{"max",hi}});
    }
    std::string Mix(const std::string& id,const std::string& a,const std::string& b,float weight,
                    const std::string& mask={})
    {
        json op={{"op","Blend"},{"base",a},{"layer",b},{"strength",weight}};
        if(!mask.empty()) op["mask"]=mask;
        return Node(id,std::move(op));
    }
    std::string Mask(const json& mask)
    {
        if(mask.is_string()) return mask.get<std::string>();
        if(mask.is_number()) return Constant("mask",SurfaceNumber(json{{"weight",mask}},"weight",1));
        CheckFields(mask,{"preset","amount"},prefix+"mask");
        auto preset=mask.at("preset").get<std::string>();
        const float amount=SurfaceNumber(mask,"amount",.35f);
        if(preset=="scratches")
        {
            auto scratches=Node("scratch",{{"op","Scatter"},{"frequency",16},{"radius",.018},{"stretch",49},
                {"angle",-12},{"offset",uint32_t(HashString64(prefix+"scratch"))}});
            return Range("mask",scratches,0,amount);
        }
        if(preset!="paint_coverage" && preset!="rust_patches" && preset!="dust")
            throw std::invalid_argument("unknown mask preset "+preset);
        if(amount==0 || amount==1) return Constant("mask",amount);
        auto patches=Noise("patches",preset=="dust"?3:6,6);
        auto grain=Noise("grit",64,3);
        auto edge=Node("edge",{{"op","Voronoi"},{"frequency",12},{"edges",true},
                               {"offset",uint32_t(HashString64(prefix+"edge"))}});
        auto field=Mix("eroded",Mix("fractal",patches,grain,.24f),edge,.11f);
        float width=preset=="dust"?.30f:.052f;
        float center=.465f+(.5f-amount)*.64f;
        return Node("mask",{{"op","Levels"},{"source",field},{"low",center-width},{"high",center+width}});
    }
    json Preset(const std::string& preset)
    {
        if(preset.empty()) return json::object();
        bool paint=preset=="neutral_paint", rust=preset=="oxidized_steel", steel=preset=="bare_steel",
             wood=preset=="wood", stone=preset=="stone", rubber=preset=="rubber";
        if(!paint && !rust && !steel && !wood && !stone && !rubber)
            throw std::invalid_argument("unknown surface preset "+preset);
        auto grit=Noise("grain",rust?81:128,3);
        auto field=Noise("broad",wood?3:5,5);
        if(wood || steel)
        {
            auto fiber=Noise("fiber",wood?12:32,3);
            auto streak=Node("grain_lines",{{"op","Transform"},{"source",fiber},{"sx",1},{"sy",wood?11:6}});
            if(wood)
            {
                auto lines=Node("rings",{{"op","Stripes"},{"x",0},{"y",19}});
                lines=Node("warped",{{"op","Warp"},{"source",lines},{"field",field},{"x",0},{"y",.089}});
                auto grain=Mix("wood",lines,streak,.69f);
                field=Mix("growth",grain,field,.38f);
            }
            else field=Mix("brush",field,streak,.58f);
        }
        if(stone || rust)
        {
            auto cells=Node("gravel",{{"op","Voronoi"},{"frequency",stone?9:31},{"edges",true},
                {"offset",uint32_t(HashString64(prefix+"gravel"))}});
            auto eroded=Node("veins",{{"op","Warp"},{"source",cells},{"field",field},{"x",.115},{"y",.068}});
            field=Mix("flecks",field,eroded,stone?.19f:.29f);
        }
        auto tone=Mix("tone",field,grit,paint?.5f:.23f);
        json out;
        if(paint)
            out["base_color"]=Range("primer",tone,.69f,.94f);
        else
        {
            json colors=steel?json::array({"#595f68","#a6aeb0","#d9dde0"}):
                rust?json::array({"#381a12","#783215","#b95a26","#edaf65"}):
                rubber?json::array({"#111216","#242527","#484649"}):
                wood?json::array({"#3f2513","#8b5431","#daa968","#ffe2a3"}):
                     json::array({"#303640","#6f716e","#aaada4","#dbd3be"});
            out["base_color"]=Node("pigment",{{"op","GradientMap"},{"source",tone},{"colors",colors}});
        }
        out["roughness"]=Range("finish",tone,steel?.17f:paint?.23f:wood?.43f:.63f,
                                               steel?.48f:paint?.51f:wood?.76f:.98f);
        out["metallic"]=Constant("metal",steel?.98f:0.f);
        out["height"]=Range("relief",tone,paint?.48f:rust?.20f:.30f,paint?.526f:rust?.69f:stone?.56f:.42f);
        out["ao"]=Range("cavities",tone,rust?.52f:stone?.6f:.94f,1);
        return out;
    }
};
} // namespace

nlohmann::json ExpandSurfaceLayers(const json& surface,json& nodes)
{
    const auto& layers=surface.at("layers");
    if(!layers.is_array() || layers.empty() || layers.size()>16)
        throw std::invalid_argument("surface_graph.layers expects 1..16 layers");
    std::set<std::string> ids;
    Layers l{nodes,{}};
    json channels=json::object();
    bool paint=false;
    for(auto& layer:layers)
    {
        CheckFields(layer,{"id","preset","channels","mask","tintable"},"layer");
        auto id=layer.at("id").get<std::string>();
        if(id.empty() || id.size()>64 || id.find_first_of("/.")!=std::string::npos || !ids.insert(id).second)
            throw std::invalid_argument("invalid or duplicate layer "+id);
        l.prefix="$"+id+"/";
        auto fields=l.Preset(layer.value("preset",std::string{}));
        if(layer.contains("channels"))
        {
            CheckFields(layer.at("channels"),{"base_color","metallic","roughness","height","ao","opacity","emissive"},id);
            for(auto& entry:layer.at("channels").items())
            {
                const auto& v=entry.value();
                fields[entry.key()]=(v.is_string() && !v.get<std::string>().empty() && v.get<std::string>()[0]!='#')?
                    v.get<std::string>():l.Constant("value/"+entry.key(),v);
            }
        }
        if(fields.empty()) throw std::invalid_argument(id+": no layer channels");
        const bool tint=layer.value("tintable",false);
        if(tint && !fields.contains("base_color")) throw std::invalid_argument(id+": tintable layer needs neutral base_color");
        if(tint) paint=true;
        if(layer.contains("mask") && channels.empty()) throw std::invalid_argument(id+": base layer cannot have a mask");
        auto mask=layer.contains("mask")?l.Mask(layer["mask"]):std::string();
        if(fields.contains("base_color"))
            fields["paint_contribution"]=tint?fields["base_color"].get<std::string>():l.Constant("no_paint",0);
        for(auto& field:fields.items())
        {
            const auto& k=field.key();
            auto value=field.value().get<std::string>();
            if(!mask.empty())
            {
                float neutral=k=="roughness"?.5f:k=="ao" || k=="opacity"?1.f:0.f;
                auto prev=channels.contains(k)?channels[k].get<std::string>():l.Constant("neutral/"+k,neutral);
                value=l.Mix("blend/"+k,prev,value,1,mask);
            }
            channels[k]=value;
        }
    }
    if(!paint) channels.erase("paint_contribution");
    return channels;
}
} // namespace Aurora::MeshGen
