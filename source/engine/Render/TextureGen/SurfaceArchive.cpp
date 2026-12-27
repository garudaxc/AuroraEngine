#include "Core/stdheader.h"
#include "SurfaceArchive.h"
#include "Resource/Ktx2Loader.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <stdexcept>

namespace Aurora::TextureGen
{
namespace
{
using nlohmann::json;
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
constexpr auto Folder="surfaces-v1";
constexpr auto Manifest="manifest.json";

void Check(bool ok,const std::string& why)
{
    if (!ok) throw std::runtime_error(why);
}

bool IsKey(const std::string& name)
{
    return name.size()==16 && name.find_first_not_of("0123456789abcdef")==std::string::npos;
}
std::string Digest(const std::vector<uint8_t>& bytes)
{
    return ContentKey({reinterpret_cast<const char*>(bytes.data()),bytes.size()});
}
fs::path Directory(const fs::path& root,const SurfacePlan& plan)
{
    Check(!root.empty() && IsKey(plan.key) && plan.missing.empty(),"Missing archive root or invalid surface plan");
    return root/Folder/plan.key;
}

std::vector<uint8_t> ReadFileBytes(const fs::path& path,uint64_t limit)
{
    auto size=fs::file_size(path);
    Check(size>0 && size<=limit,"Unexpected file size: "+path.filename().u8string());
    std::ifstream in(path,std::ios::binary);
    std::vector<uint8_t> data(static_cast<size_t>(size));
    Check(bool(in.read(reinterpret_cast<char*>(data.data()),std::streamsize(size))) &&
          in.peek()==std::char_traits<char>::eof(),"Incomplete file: "+path.filename().u8string());
    return data;
}

void Publish(const fs::path& path,const void* bytes,size_t size)
{
    static std::atomic<uint64_t> serial{0};
    auto tmp=path;
    tmp+=".tmp-"+std::to_string(Clock::now().time_since_epoch().count())+"-"+std::to_string(++serial);
    try
    {
        std::ofstream out(tmp,std::ios::binary|std::ios::trunc);
        out.write(static_cast<const char*>(bytes),std::streamsize(size));
        out.close();
        Check(bool(out),"Cannot write "+path.filename().u8string());
        fs::rename(tmp,path);
    }
    catch (...)
    {
        std::error_code ec;
        fs::remove(tmp,ec);
        throw;
    }
}

json Metadata(const SurfacePlan& plan)
{
    auto outputs=plan.Describe(false).at("outputs");
    const char* roles[MapCount]={"linear_rgb_opacity","tangent_normal_unorm","ao_roughness_metallic_paint","linear_emission"};
    for (size_t i=0;i<MapCount;++i)
    {
        if (!plan.maps[i].Active()) continue;
        const auto& size=plan.maps[i].size;
        auto& map=outputs.at(MapNames[i]);
        map["role"]=roles[i];
        ImageSize mip=size;
        for (uint32_t l=0;l<size.Levels();++l)
        {
            map["mip_bytes"].push_back(mip.Bytes(false));
            mip.width=(std::max)(mip.width>>1,1u);
            mip.height=(std::max)(mip.height>>1,1u);
        }
    }
    std::set<std::string> inputs;
    auto live=plan.RequiredNodes(~0u);
    for (size_t i=0;i<live.size();++i)
        if (live[i] && plan.nodes[i].step.params.op==Op::Input) inputs.insert(plan.nodes[i].key);
    return {{"schema","aurora.surface/1"},{"compiler",1},{"presets",1},{"packing",1},
            {"quality","target"},{"key",plan.key},{"inputs",inputs},{"outputs",outputs},
            {"normal_y","engine"},{"cutoff",plan.cutoff},{"paint",plan.paint},{"hdr",plan.hdr}};
}

SurfaceArchive ReadGroup(const SurfacePlan& plan,const fs::path& dir,bool local)
{
    const auto bytes=ReadFileBytes(dir/Manifest,64*1024);
    const json manifest=json::parse(bytes.begin(),bytes.end());
    Check(manifest.at("surface")==Metadata(plan),"Outdated or mismatched surface manifest");
    const auto& files=manifest.at("files");
    Check(files.is_object() && files.size()==plan.packDispatches,"Incomplete surface file list");
    SurfaceArchive result;
    result.fileBytes=bytes.size();
    for (size_t i=0;i<MapCount;++i)
    {
        const auto& expected=plan.maps[i];
        if (!expected.Active()) continue;
        const auto& file=files.at(MapNames[i]);
        const auto hash=file.at("checksum").get<std::string>();
        const auto name=std::string(MapNames[i])+"-"+hash+".ktx2";
        Check(IsKey(hash) && file.at("file")==name,"Invalid surface filename");
        const auto& size=expected.size;
        const bool hdr=size.format==TextureOutput::RGBA16F;
        const auto format=hdr?Surface::FMT_A16B16G16R16F:Surface::FMT_R8G8B8A8;
        const auto data=ReadFileBytes(dir/name,size.Bytes(true)+1024);
        Check(data.size()==file.at("bytes") && Digest(data)==hash,"Size or checksum mismatch: "+name);
        // Check the untrusted header against the already bounded plan before
        // letting the common decoder allocate individual mip payloads.
        auto field=[&](size_t offset) {
            uint32_t v=0;
            std::memcpy(&v,data.data()+offset,4);
            return v;
        };
        Check(data.size()>=80 && field(12)==(hdr?97u:37u) && field(16)==(hdr?2u:1u) &&
              field(20)==size.width && field(24)==size.height && field(40)==size.Levels(),
              "Unexpected KTX2 layout: "+name);
        Ktx2ImageData image;
        std::string error;
        if (!ParseKtx2Memory(data.data(),data.size(),image,error)) throw std::runtime_error(name+": "+error);
        auto& out=result.images[i];
        out={image.width,image.height,image.mipLevels,image.format,std::move(image.mips)};
        Check(out.format==format && out.IsValid() && out.TotalBytes()==size.Bytes(true),"Invalid mip chain: "+name);
        result.fileBytes+=data.size();
    }
    if (local)
    {
        std::error_code ec;
        fs::last_write_time(dir/Manifest,fs::file_time_type::clock::now(),ec);
    }
    result.source=local?"disk":"prebaked";
    return result;
}

// Only evict complete, engine-owned groups. Never traverse symlinks or
// recursively remove a directory supplied by the caller.
size_t TrimCache(const fs::path& current,uint64_t limit)
{
    struct Entry
    {
        fs::path path;
        fs::file_time_type access;
        uint64_t bytes;
        std::vector<fs::path> files;
    };
    uint64_t total=0;
    std::vector<Entry> idle;
    for (const auto& item:fs::directory_iterator(current.parent_path()))
    {
        const auto& dir=item.path();
        if (!IsKey(dir.filename().string()) || item.is_symlink() || !item.is_directory() ||
            !fs::is_regular_file(dir/Manifest)) continue;
        Entry entry{dir,fs::last_write_time(dir/Manifest),fs::file_size(dir/Manifest),{}};
        for (const auto& f:fs::directory_iterator(dir))
        {
            if (f.is_symlink() || !f.is_regular_file() || f.path().extension()!=".ktx2") continue;
            const auto stem=f.path().stem().string();
            auto separator=stem.find('-');
            if (separator==std::string::npos || !IsKey(stem.substr(separator+1)) ||
                std::find(std::begin(MapNames),std::end(MapNames),stem.substr(0,separator))==std::end(MapNames)) continue;
            entry.files.push_back(f.path());
            entry.bytes+=f.file_size();
        }
        total+=entry.bytes;
        if (dir!=current) idle.push_back(std::move(entry));
    }
    std::sort(idle.begin(),idle.end(),[](const auto& a,const auto& b){return a.access<b.access;});
    size_t count=0;
    for (const auto& item:idle)
    {
        if (total<=limit) break;
        fs::remove(item.path/Manifest);
        for (const auto& file:item.files) fs::remove(file);
        std::error_code ec;
        fs::remove(item.path,ec);
        total-=item.bytes;
        ++count;
    }
    return count;
}
} // namespace

SurfaceArchive LoadSurfaceArchive(const SurfacePlan& plan,const SurfaceStorage& paths)
{
    const auto start=Clock::now();
    SurfaceArchive result;
    std::string warning;
    for (bool local:{true,false})
    {
        const auto& root=local?paths.cache:paths.library;
        if (root.empty()) continue;
        try
        {
            const auto dir=Directory(root,plan);
            if (!fs::exists(dir/Manifest)) continue;
            result=ReadGroup(plan,dir,local);
            break;
        }
        catch (const std::exception& e)
        {
            if (!warning.empty()) warning+=" / ";
            warning+=(local?"disk: ":"prebaked: ")+std::string(e.what());
        }
    }
    result.warning=std::move(warning);
    result.ioMs=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    return result;
}

json SaveSurfaceArchive(const SurfacePlan& plan,const SurfacePayload& images,const fs::path& root,uint64_t cacheBytes)
{
    const auto start=Clock::now();
    const auto dir=Directory(root,plan);
    Check(!cacheBytes || plan.residentBytes<cacheBytes,"Surface exceeds disk cache limit");
    fs::create_directories(dir);
    Check(!fs::is_symlink(dir),"Cannot publish through a surface directory link");
    json manifest={{"surface",Metadata(plan)},{"files",json::object()}};
    uint64_t total=0;
    std::vector<uint8_t> data;
    std::string error;
    for (size_t i=0;i<MapCount;++i)
    {
        const auto& expected=plan.maps[i];
        if (!expected.Active()) continue;
        const auto& size=expected.size;
        const auto& payload=images[i];
        Check(payload.width==size.width && payload.height==size.height &&
              payload.mipLevels==size.Levels() && payload.format==(size.format==TextureOutput::RGBA16F?
              Surface::FMT_A16B16G16R16F:Surface::FMT_R8G8B8A8),"Wrong payload for "+std::string(MapNames[i]));
        if (!EncodeLinearKtx2(payload,data,error)) throw std::runtime_error(error);
        const auto hash=Digest(data);
        const auto name=std::string(MapNames[i])+"-"+hash+".ktx2";
        Publish(dir/name,data.data(),data.size());
        manifest["files"][MapNames[i]]={{"file",name},{"bytes",data.size()},{"checksum",hash}};
        total+=data.size();
    }
    // Content-addressed payloads first. This is the only commit point.
    const auto index=manifest.dump(2);
    total+=index.size();
    Check(!cacheBytes || total<=cacheBytes,"Surface with metadata exceeds disk cache limit");
    Publish(dir/Manifest,index.data(),index.size());
    size_t evicted=cacheBytes?TrimCache(dir,cacheBytes):0;
    return {{"key",plan.key},{"manifest",(dir/Manifest).u8string()},{"bytes",total},{"evicted",evicted},
            {"io_ms",std::chrono::duration<double,std::milli>(Clock::now()-start).count()}};
}
} // namespace Aurora::TextureGen
