#include "SurfaceGraph.h"
#include "ProceduralMaterial.h"
#include "Render/TextureGen/TextureGraphSchema.h"
#include "Resource/AssetCatalog.h"
#include "Resource/Ktx2Loader.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace Aurora::MeshGen
{
using nlohmann::json;
using namespace TextureGen;

void CheckFields(const json& doc,std::initializer_list<const char*> fields,const std::string& path)
{
    if(!doc.is_object()) throw std::invalid_argument(path+": expected object");
    for(auto& item:doc.items())
        if(std::find(fields.begin(),fields.end(),item.key())==fields.end())
            throw std::invalid_argument(path+"."+item.key()+": unknown field");
}
float SurfaceNumber(const json& doc,const char* field,float fallback,float lo,float hi)
{
    if(!doc.contains(field)) return fallback;
    const auto& v=doc.at(field);
    if(!v.is_number() || !std::isfinite(v.get<float>()) || v.get<double>()<lo || v.get<double>()>hi)
        throw std::invalid_argument(std::string("invalid ")+field);
    return v.get<float>();
}
namespace
{
uint32_t UInt(const json& doc,const char* field,uint32_t fallback,uint32_t lo,uint32_t hi)
{
    if(!doc.contains(field)) return fallback;
    const auto& v=doc.at(field);
    if(!v.is_number_integer() || v<lo || v>hi)
        throw std::invalid_argument(std::string("invalid ")+field);
    return v.get<uint32_t>();
}
struct Domain
{
    uint32_t width=512,height=512,seed=42;
    bool tile=true;
    void Read(const json& spec)
    {
        if(spec.contains("resolution")) width=height=UInt(spec,"resolution",512,16,2048);
        width=UInt(spec,"width",width,16,2048);
        height=UInt(spec,"height",height,16,2048);
        seed=UInt(spec,"seed",seed,0,UINT32_MAX);
        tile=spec.value("tileable",tile);
    }
};
using Roots=std::map<std::string,std::string>;
using Ids=std::map<std::string,size_t>;
const json Empty=json::object();
void CheckChannel(const std::string& name)
{
    static const std::set<std::string> names={"base_color","height","normal","ao","roughness","metallic","opacity",
        "emissive","paint_contribution"};
    if(!names.count(name)) throw std::invalid_argument("unknown surface output "+name);
}

struct Builder
{
    SurfacePlan plan;
    Ids unique;
    std::set<std::string> activeInputs;
    json bindings=json::object();

    size_t Intern(Step step,const Domain& domain,const std::filesystem::path& external={})
    {
        auto& p=step.params;
        p.width=domain.width;
        p.height=domain.height;
        if(p.op==Op::Constant) p.width=p.height=1;
        if(p.op==Op::FBM || p.op==Op::Noise || p.op==Op::Voronoi || p.op==Op::Scatter || p.op==Op::Tile)
            p.seed+=domain.seed;
        std::string key(reinterpret_cast<const char*>(&p),sizeof(p));
        key+=step.scalar?'S':'V';
        for(auto src:step.sources) key+=std::to_string(src)+"/";
        key+=':';
        key+=step.slot;
        const auto [it,added]=unique.emplace(key,plan.nodes.size());
        if(added)
        {
            if(plan.nodes.size()>=2048) throw std::invalid_argument("surface exceeds 2048 expanded nodes");
            plan.nodes.push_back({std::move(step),{},NoStep,external});
        }
        return it->second;
    }
    json Recipe(const std::string& name)
    {
        plan.recipes.insert(name);
        return BuiltinTextureRecipe(name);
    }
    size_t Input(const std::string& slot,const Domain& domain,Step step)
    {
        plan.required.insert(slot);
        if(!bindings.contains(slot))
        {
            plan.missing.insert(slot);
            return Intern(std::move(step),domain);
        }
        if(activeInputs.size()>=8 || !activeInputs.insert(slot).second)
            throw std::invalid_argument("input cycle or nesting exceeds eight at "+slot);
        const auto& b=bindings.at(slot);
        CheckFields(b,{"constant","recipe","output_node","asset","channel","slot","color_space","seed"},"inputs."+slot);
        const auto space=b.value("color_space",std::string("linear"));
        if(space!="linear" && space!="srgb") throw std::invalid_argument("invalid input color_space: "+slot);
        if(b.contains("constant")+b.contains("recipe")+b.contains("asset")!=1)
            throw std::invalid_argument(slot+": expected exactly one constant, recipe or catalog asset");
        size_t id;
        if(b.contains("asset"))
        {
            CheckFields(b,{"asset","channel","slot","color_space"},"inputs."+slot);
            AssetCatalogEntry entry;
            auto ix=UInt(b,"slot",0,0,4095);
            if(!AssetCatalog::Global().CopyById(b.at("asset").get<std::string>(),entry) || ix>=entry.materials.size())
                throw std::invalid_argument("missing asset texture slot: "+slot);
            const auto& mat=entry.materials[ix];
            const auto role=b.value("channel",std::string("base_color"));
            const auto path=role=="base_color"?mat.albedoTex:role=="normal"?mat.normalTex:role=="orm"?mat.ormTex:
                           role=="height"?mat.heightTex:role=="emissive"?mat.emissiveTex:std::string();
            if(path.empty() || ((role!="base_color" && role!="emissive") && space=="srgb"))
                throw std::invalid_argument(slot+": missing channel or non-linear data");
            auto file=entry.ResolveAssetFile(path);
            if(file.extension()!=".ktx2" || !std::filesystem::is_regular_file(file))
                throw std::invalid_argument(slot+": requires an available catalog KTX2");
            if(std::filesystem::file_size(file)>(256ull<<20))
                throw std::invalid_argument(slot+": catalog KTX2 exceeds 256 MiB");
            Ktx2ImageData texture;
            std::string why;
            if(!LoadKtx2File(file,texture,why))
                throw std::invalid_argument(slot+": "+why);
            const bool srgb=texture.format==Surface::FMT_R8G8B8A8_SRGB ||
                texture.format==Surface::FMT_BC1_SRGB || texture.format==Surface::FMT_BC7_SRGB ||
                texture.format==Surface::FMT_ASTC_4x4_SRGB || texture.format==Surface::FMT_ASTC_6x6_SRGB;
            if((srgb && role!="base_color" && role!="emissive") ||
               (b.contains("color_space") && srgb!=(space=="srgb")))
                throw std::invalid_argument(slot+": catalog format disagrees with color_space or channel");
            // The operation samples mip zero. File times, development paths and
            // a re-packed container must not invalidate the packaged result.
            const auto& base=texture.mips.front();
            const auto digest=ContentKey({reinterpret_cast<const char*>(base.data()),base.size()});
            step.slot=json::array({entry.id,ix,role,texture.width,texture.height,int(texture.format),digest}).dump();
            step.unresolved=false;
            step.scalar=role=="height";
            id=Intern(std::move(step),domain,file);
        }
        else
        {
            json g;
            auto d=domain;
            d.seed=UInt(b,"seed",domain.seed,0,UINT32_MAX);
            if(b.contains("recipe"))
            {
                CheckFields(b,{"recipe","output_node","seed","color_space"},"inputs."+slot);
                if(space!="linear") throw std::invalid_argument(slot+": recipe values are linear");
                g=Recipe(b.at("recipe").get<std::string>());
            }
            else
            {
                CheckFields(b,{"constant","color_space"},"inputs."+slot);
                if(b.contains("color_space") && ((space=="srgb")!=b["constant"].is_string()))
                    throw std::invalid_argument(slot+": use an sRGB hex string");
                g={{"nodes",{{"v",{{"op","Constant"},{"value",b["constant"]}}}}},{"output","v"}};
            }
            auto root=b.value("output_node",g.at("output").get<std::string>());
            id=Append(g.at("nodes"),{{"value",root}},d,false,false).at("value");
        }
        activeInputs.erase(slot);
        return id;
    }
    Ids Append(const json& nodes,const Roots& roots,const Domain& d,bool expanded,bool strict)
    {
        auto graph=CompileGraph(nodes,roots,d.tile,expanded?2048:512,strict);
        std::vector<size_t> remap;
        for(auto& step:graph.steps)
        {
            auto name=step.name;
            for(auto& src:step.sources) src=remap.at(src);
            try
            {
                ResolveType(step,[&](size_t i) -> const Step& {return plan.nodes.at(i).step;},strict);
            }
            catch(const std::exception& e) {throw std::invalid_argument(name+": "+e.what());}
            const auto slot=step.slot;
            auto id=step.params.op==Op::Input?Input(slot,d,std::move(step)):Intern(std::move(step),d);
            remap.push_back(id);
            if(activeInputs.empty()) plan.named.emplace(name,id);
        }
        Ids out;
        for(const auto& [channel,root]:graph.roots)
            out[channel]=remap.at(root);
        return out;
    }
    void Bind(const std::string& channel,size_t id,const std::string& label,const Domain& d,bool strict)
    {
        CheckChannel(channel);
        auto& node=plan.nodes.at(id).step;
        if(strict && !node.unresolved && channel!="base_color" && channel!="normal" && channel!="emissive" && !node.scalar)
            throw std::invalid_argument(channel+": expected scalar output");
        if(strict && !node.unresolved && channel=="normal" && node.scalar)
            throw std::invalid_argument("normal: expected tangent vector");
        if(strict && node.params.op==Op::Constant)
        {
            const auto width=node.scalar?1u:channel=="base_color"?4u:3u;
            for(unsigned i=0;i<width;++i)
                if(node.params.colors[0][i]<0 || (node.params.colors[0][i]>1 && !(channel=="emissive" && plan.hdr)))
                    throw std::invalid_argument(channel+": constant outside output range");
        }
        if(!plan.channels.emplace(channel,SurfaceChannel{id,label,d.width,d.height}).second)
            throw std::invalid_argument(channel+": duplicate output");
    }
    void Multi(const json& spec,bool surface)
    {
        if(surface)
        {
            CheckFields(spec,{"schema_version","width","height","resolution","seed","tileable","layers","nodes",
                              "inputs","outputs","normal_from_height","tint_mode","emissive_format"},"surface_graph");
            if(UInt(spec,"schema_version",0,1,1)!=1) throw std::invalid_argument("expected surface_graph.schema_version=1");
            if(spec.contains("layers")==spec.contains("outputs"))
                throw std::invalid_argument("surface_graph requires either layers or outputs");
            auto mode=spec.value("tint_mode",std::string("none"));
            if(mode!="paint" && mode!="none") throw std::invalid_argument("expected none or paint tint_mode");
            plan.paint=mode=="paint";
            auto fmt=spec.value("emissive_format",std::string("rgba8"));
            if(fmt!="rgba8" && fmt!="rgba16f") throw std::invalid_argument("expected rgba8 or rgba16f emissive_format");
            plan.hdr=fmt=="rgba16f";
        }
        else
        {
            CheckFields(spec,{"resolution","height","width","seed","tileable","nodes","recipe","outputs",
                              "normal_strength","flip_y","inputs"},"shared_graph");
            if(spec.contains("recipe")==spec.contains("nodes"))
                throw std::invalid_argument("shared_graph requires either recipe or nodes");
        }
        Domain d;
        d.Read(spec);
        auto label=surface?std::string("surface_graph"):std::string("shared_graph");
        json nodes=spec.value("nodes",Empty);
        if(spec.contains("recipe"))
        {
            label=spec.at("recipe").get<std::string>();
            nodes=Recipe(label).at("nodes");
        }
        CheckNodes(nodes);
        json outputs=spec.contains("layers")?ExpandSurfaceLayers(spec,nodes):spec.at("outputs");
        if(!outputs.is_object() || outputs.empty()) throw std::invalid_argument(label+": missing outputs");
        if(outputs.contains("height") && outputs.contains("normal"))
            throw std::invalid_argument("height and normal both supply normal");
        if(!outputs.contains("height") && spec.contains("normal_from_height"))
            throw std::invalid_argument("normal_from_height requires height");
        Roots roots;
        for(auto& entry:outputs.items())
        {
            auto channel=entry.key();
            CheckChannel(channel);
            const auto& value=entry.value();
            if(value.is_string() && value.get<std::string>().find('#')!=0)
                roots[channel]=value.get<std::string>();
            else
            {
                auto name="$value/"+channel;
                nodes[name]={{"op","Constant"},{"value",value}};
                roots[channel]=name;
            }
        }
        if(roots.count("height"))
        {
            const auto options=spec.value("normal_from_height",Empty);
            CheckFields(options,{"strength","flip_y","tile_size_m","amplitude_m"},"normal_from_height");
            const float strength=surface?SurfaceNumber(options,"strength",2,0,64):SurfaceNumber(spec,"normal_strength",2.5f,0,64);
            nodes["$normal"]={{"op","NormalFromHeight"},{"source",roots.at("height")},{"strength",strength},
                              {"mode","tangent_unorm"},{"flip_y",surface?options.value("flip_y",false):spec.value("flip_y",false)}};
            roots.erase("height");
            roots["normal"]="$normal";
        }
        const auto ids=Append(nodes,roots,d,true,surface);
        if(roots.count("normal") && spec.contains("normal_from_height"))
        {
            const auto& conf=spec.at("normal_from_height");
            if(conf.contains("tile_size_m") || conf.contains("amplitude_m"))
            {
                const auto& tile=conf.at("tile_size_m");
                if(!tile.is_array() || tile.size()!=2 || !tile[0].is_number() || !tile[1].is_number() ||
                   !(tile[0]>0 && tile[1]>0) || !conf.contains("amplitude_m") || conf.contains("strength"))
                    throw std::invalid_argument("normal_from_height expects positive tile_size_m[2] and amplitude_m");
                auto& params=plan.nodes.at(ids.at("normal")).step.params;
                float amplitude=SurfaceNumber(conf,"amplitude_m",0,0,1000);
                params.p[0]=amplitude*d.width/(8.f*tile[0].get<float>());
                params.p[2]=amplitude*d.height/(8.f*tile[1].get<float>());
                if(!std::isfinite(params.p[0]) || !std::isfinite(params.p[2]))
                    throw std::invalid_argument("invalid physical texture scale");
            }
        }
        for(const auto& [channel,id]:ids)
        {
            Bind(channel,id,label+":"+roots.at(channel),d,surface);
            if(!surface && channel=="emissive") plan.hdr=true;
        }
        if(surface && plan.Has("paint_contribution")!=plan.paint)
            throw std::invalid_argument("paint tint_mode and neutral paint_contribution must be provided together");
    }
    static void CheckNodes(const json& nodes)
    {
        if(!nodes.is_object() || nodes.size()>512) throw std::invalid_argument("expected up to 512 declared nodes");
        for(auto& entry:nodes.items())
            if(entry.key().empty() || entry.key()[0]=='$' || entry.key().size()>128)
                throw std::invalid_argument("invalid or reserved texture node "+entry.key());
    }
    void Textures(const json& textures)
    {
        CheckFields(textures,{"seed","resolution","width","height","tileable","base_color","metallic","roughness",
                              "normal","ao","emissive","opacity","inputs"},"textures");
        Domain defaults;
        defaults.Read(textures);
        for(auto channel:{"base_color","normal","roughness","metallic","ao","emissive","opacity"})
        {
            if(!textures.contains(channel)) continue;
            auto spec=textures[channel];
            if(spec.is_string()) spec=json{{"recipe",spec}};
            CheckFields(spec,{"recipe","graph","nodes","output","output_node","from_height","width","height",
                         "resolution","seed","tileable","range"},channel);
            Domain d=defaults;
            d.Read(spec);
            const bool height=spec.contains("from_height");
            if(height && std::string(channel)!="normal") throw std::invalid_argument("from_height requires normal");
            const auto& src=height?spec["from_height"]:spec;
            auto label=src.value("recipe",std::string("inline"));
            if(src.contains("graph")+src.contains("nodes")+src.contains("recipe")!=1)
                throw std::invalid_argument(std::string(channel)+": expected one graph source");
            auto g=src.contains("recipe")?Recipe(label):src.contains("graph")?src.at("graph"):src;
            auto id=src.value("output_node",g.at("output").get<std::string>());
            auto nodes=g.at("nodes");
            CheckNodes(nodes);
            if(height)
            {
                auto strength=SurfaceNumber(src,"strength",2,0,64);
                nodes["$normal"]={{"op","NormalFromHeight"},{"source",id},{"strength",strength},
                    {"mode","tangent_unorm"},{"flip_y",src.value("flip_y",false)}};
                id="$normal";
            }
            if(spec.contains("range"))
            {
                auto& range=spec["range"];
                if(!range.is_array() || range.size()!=2) throw std::invalid_argument("expected range[min,max]");
                nodes["$range"]={{"op","Remap"},{"source",id},{"min",range.at(0)},{"max",range.at(1)}};
                id="$range";
            }
            auto ids=Append(nodes,{{channel,id}},d,true,false);
            Bind(channel,ids.at(channel),label,d,false);
            if(std::string(channel)=="emissive") plan.hdr=true;
        }
    }
};
} // namespace

json MaterialVariant(const json& material,const std::string& name)
{
    if(name.empty()) return material;
    if(!material.contains("variants") || !material.at("variants").contains(name))
        throw std::invalid_argument("unknown shared material variant "+name);
    auto out=material;
    const auto& overrides=material.at("variants").at(name);
    CheckFields(overrides,{"seed","layers","geometry_effects"},"variants."+name);
    out.erase("variants");
    auto& g=out.at("surface_graph");
    if(overrides.contains("seed")) g["seed"]=overrides["seed"];
    if(overrides.contains("geometry_effects")) out["geometry_effects"]=overrides["geometry_effects"];
    if(overrides.contains("layers"))
    {
        const auto& changes=overrides.at("layers");
        if(!changes.is_object()) throw std::invalid_argument("expected variant layer dictionary");
        for(auto& item:changes.items())
        {
            auto& layers=g.at("layers");
            auto it=std::find_if(layers.begin(),layers.end(),[&](const json& l){return l.at("id")==item.key();});
            if(it==layers.end() || !it->contains("mask") || !it->at("mask").is_object())
                throw std::invalid_argument("unknown layer mask: "+item.key());
            CheckFields(item.value(),{"amount"},item.key());
            (*it)["mask"]["amount"]=item.value().at("amount");
        }
    }
    return out;
}

void CompileSurface(const json& material,ProceduralMaterialDesc& desc)
{
    CheckFields(material,{"base_color","roughness","metallic","emissive","alpha_cutoff","textures","shared_graph",
                           "surface_graph","geometry_effects","variants","paint_tint","inputs","name"},"material");
    if(material.contains("geometry_effects"))
    {
        const auto& fx=material["geometry_effects"];
        CheckFields(fx,{"axis","convex","concave","occlusion","optional"},"geometry_effects");
        std::set<std::string> optional;
        if(fx.contains("optional")) optional=fx.at("optional").get<std::set<std::string>>();
        unsigned i=0;
        for(auto channel:{"axis","convex","concave","occlusion"})
        {
            float strength=SurfaceNumber(fx,channel,0,i==0?-1.f:0.f,1.f);
            desc.effects[i]=strength;
            if(!optional.erase(channel) && strength!=0) desc.requiredMasks|=1u<<i;
            ++i;
        }
        if(!optional.empty()) throw std::invalid_argument("unknown optional geometry channel "+*optional.begin());
    }
    Builder builder;
    auto& plan=builder.plan;
    for(auto container:{"","surface_graph","shared_graph","textures"})
    {
        if(*container && !material.contains(container)) continue;
        const auto& spec=*container?material.at(container):material;
        if(!spec.contains("inputs")) continue;
        const auto& inputs=spec.at("inputs");
        if(!inputs.is_object() || inputs.size()>64) throw std::invalid_argument("expected up to 64 input bindings");
        for(auto& input:inputs.items())
        {
            if(input.key().empty() || builder.bindings.contains(input.key()))
                throw std::invalid_argument("duplicate or unnamed input: "+input.key());
            builder.bindings[input.key()]=input.value();
        }
    }
    if(material.contains("textures")) builder.Textures(material.at("textures"));
    if(material.contains("shared_graph")) builder.Multi(material.at("shared_graph"),false);
    if(material.contains("surface_graph")) builder.Multi(material.at("surface_graph"),true);
    desc.paintTint.w=plan.paint?1.f:0.f;
    if(material.contains("paint_tint"))
    {
        if(!plan.paint) throw std::invalid_argument("paint_tint requires paint tint_mode");
        const json color={{"tint",{{"op","Constant"},{"value",material.at("paint_tint")}}}};
        auto tint=CompileGraph(color,{{"tint","tint"}},true);
        const auto& step=tint.steps.front();
        if(step.scalar) throw std::invalid_argument("paint_tint expects linear RGB or sRGB hex");
        for(unsigned i=0;i<3;++i)
        {
            float v=step.params.colors[0][i];
            if(v<0 || v>1) throw std::invalid_argument("paint_tint must be in [0,1]");
            desc.paintTint[i]=v;
        }
    }
    if(plan.paint && !plan.Has("base_color")) throw std::invalid_argument("paint requires base_color");
    if (plan.paint)
    {
        const auto& base=plan.nodes[plan.channels.at("base_color").node].step.params;
        const auto& paint=plan.nodes[plan.channels.at("paint_contribution").node].step.params;
        if (base.op==Op::Constant && paint.op==Op::Constant &&
            paint.colors[0][0]>(std::min)({base.colors[0][0],base.colors[0][1],base.colors[0][2]}))
            throw std::invalid_argument("paint_contribution exceeds neutral base");
    }
    if(plan.Has("base_color") && !material.contains("base_color")) desc.baseColor=Vector4f(1,1,1,1);
    if(plan.Has("roughness") && !material.contains("roughness")) desc.roughness=1;
    if(plan.Has("metallic") && !material.contains("metallic")) desc.metallic=1;
    if(plan.Has("emissive") && !material.contains("emissive")) desc.emissive=Vector3f(1,1,1);
    if(desc.alphaCutoff>0) plan.cutoff=desc.baseColor.w>0?desc.alphaCutoff/desc.baseColor.w:2.f;
    for(auto& binding:builder.bindings.items())
        if(!plan.required.count(binding.key())) throw std::invalid_argument("unused input binding "+binding.key());
    if(!plan.channels.empty())
    {
        plan.Finalize();
        desc.surface=std::make_shared<const SurfacePlan>(std::move(plan));
    }
    if(material.contains("variants"))
    {
        auto& variants=material.at("variants");
        if(!variants.is_object() || variants.size()>8) throw std::invalid_argument("expected up to 8 shared variants");
        for(auto& item:variants.items())
        {
            if(item.key().empty() || item.key().size()>64 ||
               item.key().find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=std::string::npos) throw std::invalid_argument("invalid variant name");
            auto variant=std::make_shared<ProceduralMaterialDesc>();
            std::string error;
            if(!ParseProceduralMaterial(desc.name,MaterialVariant(material,item.key()),*variant,error))
                throw std::invalid_argument(error);
            variant->variant=item.key();
            desc.variants.emplace(item.key(),std::move(variant));
        }
    }
}
json SurfaceSchema()
{
    static const json schema = json::parse(R"({
        "channel_types":{
            "ao":"scalar",
            "base_color":"linear_rgb",
            "emissive":"linear_rgb",
            "height":"scalar",
            "metallic":"scalar",
            "normal":"tangent_xyz",
            "opacity":"scalar",
            "paint_contribution":"scalar",
            "roughness":"scalar"
        },
        "default_resolution":512,
        "example":{
            "paint_tint":"#c25629",
            "surface_graph":{
                "layers":[
                    {"id":"metal","preset":"bare_steel"},
                    {
                        "id":"paint",
                        "mask":{"amount":0.85,"preset":"paint_coverage"},
                        "preset":"neutral_paint",
                        "tintable":true
                    },
                    {"id":"rust","mask":{"amount":0.38,"preset":"rust_patches"},"preset":"oxidized_steel"}
                ],
                "schema_version":1,
                "tint_mode":"paint"
            }
        },
        "forms":["nodes + outputs","layers"],
        "geometry_effects":["axis","convex","concave","occlusion","optional"],
        "inputs":["constant","recipe","asset"],
        "mask_presets":["paint_coverage","rust_patches","scratches","dust"],
        "max_dispatches":4096,
        "max_expanded_nodes":2048,
        "max_layers":16,
        "physical_outputs":["base","normal","orm","emissive"],
        "presets":["bare_steel","neutral_paint","oxidized_steel","rubber","wood","stone"],
        "resolution_range":[16,2048],
        "schema_version":1,
        "tint_mode":["none","paint"]
    })");
    return schema;
}
} // namespace Aurora::MeshGen
