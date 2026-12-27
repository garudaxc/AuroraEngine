#include "MarkingAtlas.h"
#include "SurfacePlan.h"
#include <algorithm>
#include <cmath>
#include <mutex>
#include <stdexcept>

namespace Aurora::TextureGen
{
using nlohmann::json;
namespace
{
using Rows = std::array<uint8_t,7>;
// Original square-ended industrial lettering, five columns by seven rows.
const std::map<char,Rows> Type = {
    {'0',{14,17,19,21,25,17,14}}, {'1',{4,12,4,4,4,4,14}},
    {'2',{30,1,1,14,16,16,31}}, {'3',{30,1,1,14,1,1,30}},
    {'4',{2,6,10,18,31,2,2}}, {'5',{31,16,16,30,1,1,30}},
    {'6',{14,16,16,30,17,17,14}}, {'7',{31,1,2,4,8,8,8}},
    {'8',{14,17,17,14,17,17,14}}, {'9',{14,17,17,15,1,1,14}},
    {'A',{14,17,17,31,17,17,17}}, {'B',{30,17,17,30,17,17,30}},
    {'C',{15,16,16,16,16,16,15}}, {'D',{30,17,17,17,17,17,30}},
    {'E',{31,16,16,30,16,16,31}}, {'F',{31,16,16,30,16,16,16}},
    {'G',{15,16,16,23,17,17,15}}, {'H',{17,17,17,31,17,17,17}},
    {'I',{14,4,4,4,4,4,14}}, {'J',{7,2,2,2,2,18,12}},
    {'K',{17,18,20,24,20,18,17}}, {'L',{16,16,16,16,16,16,31}},
    {'M',{17,27,21,21,17,17,17}}, {'N',{17,25,25,21,19,19,17}},
    {'O',{14,17,17,17,17,17,14}}, {'P',{30,17,17,30,16,16,16}},
    {'Q',{14,17,17,17,21,18,13}}, {'R',{30,17,17,30,20,18,17}},
    {'S',{15,16,16,14,1,1,30}}, {'T',{31,4,4,4,4,4,4}},
    {'U',{17,17,17,17,17,17,14}}, {'V',{17,17,17,17,10,10,4}},
    {'W',{17,17,17,21,21,27,17}}, {'X',{17,17,10,4,10,17,17}},
    {'Y',{17,17,10,4,4,4,4}}, {'Z',{31,1,2,4,8,16,31}},
    {'-',{0,0,0,31,0,0,0}}, {'.',{0,0,0,0,0,6,6}}, {'/',{1,1,2,4,8,16,16}},
    {':',{0,6,6,0,6,6,0}}, {'+',{0,4,4,31,4,4,0}}, {'#',{10,10,31,10,31,10,10}},
    {'_',{0,0,0,0,0,0,31}}, {' ',{}}
};

const std::map<std::string,json> Symbols = {
    {"arrow",json::parse(R"([{"polygon":[[0.06,0.39],[0.55,0.39],[0.55,0.1],[0.96,0.5],[0.55,0.9],[0.55,0.61],[0.06,0.61]]}])")},
    {"warning",json::parse(R"([{"line":[[0.5,0.09],[0.94,0.89],[0.06,0.89],[0.5,0.09]],"width":0.09},{"rect":[0.45,0.35,0.55,0.61]},{"rect":[0.45,0.67,0.55,0.77]}])")},
    {"up",json::parse(R"([{"line":[[0.06,0.35],[0.26,0.11],[0.46,0.35]],"width":0.09},{"line":[[0.54,0.35],[0.74,0.11],[0.94,0.35]],"width":0.09},{"rect":[0.21,0.16,0.31,0.76]},{"rect":[0.69,0.16,0.79,0.76]},{"rect":[0.06,0.83,0.94,0.93]}])")}
};
struct Point { float x,y; };
struct Path
{
    std::vector<Point> points;
    float radius = 0;
    bool Contains(Point p) const
    {
        bool inside=false;
        for (size_t i=0,j=points.size()-1;i<points.size();j=i++)
        {
            auto a=points[j],b=points[i];
            float dx=b.x-a.x, dy=b.y-a.y;
            if (radius>0)
            {
                if (i==0) continue;
                const auto u=std::clamp(((p.x-a.x)*dx+(p.y-a.y)*dy)/(std::max)(1e-8f,dx*dx+dy*dy),0.f,1.f);
                const float x=p.x-(a.x+u*dx), y=p.y-(a.y+u*dy);
                if (x*x+y*y<=radius*radius) return true;
            }
            else if ((a.y>p.y)!=(b.y>p.y) && p.x<a.x+dx*(p.y-a.y)/dy)
                inside=!inside;
        }
        return inside;
    }
};
std::vector<Path> Paths(const json& spec)
{
    const json* items=&spec;
    if (spec.is_string())
    {
        auto it=Symbols.find(spec.get<std::string>());
        if (it==Symbols.end()) throw std::invalid_argument("Unknown marking symbol "+spec.dump());
        items=&it->second;
    }
    if (!items->is_array() || items->empty() || items->size()>64) throw std::invalid_argument("Expected 1..64 paths");
    auto coord=[](const json& n) {
        if (!n.is_number() || !std::isfinite(n.get<float>()) || n<0 || n>1)
            throw std::invalid_argument("Marking coordinates must be in [0,1]");
        return n.get<float>();
    };
    std::vector<Path> paths;
    size_t segments=0;
    for (const auto& shape:*items)
    {
        auto& path=paths.emplace_back();
        if (shape.contains("rect"))
        {
            const auto& r=shape.at("rect");
            if (shape.size()!=1 || !r.is_array() || r.size()!=4 || r[2]<=r[0] || r[3]<=r[1])
                throw std::invalid_argument("Expected rect [left,top,right,bottom]");
            path.points={{coord(r[0]),coord(r[1])},{coord(r[2]),coord(r[1])},
                         {coord(r[2]),coord(r[3])},{coord(r[0]),coord(r[3])}};
        }
        else
        {
            const bool line=shape.contains("line");
            if (!shape.is_object() || shape.size()!=(line?2:1) ||
                (line?!shape.contains("width"):!shape.contains("polygon")))
                throw std::invalid_argument("Expected polygon, rect or line with width");
            if (line)
            {
                path.radius=coord(shape.at("width"))*.5f;
                if (path.radius<.005f) throw std::invalid_argument("Minimum marking line width is 0.01");
            }
            const auto& points=shape.at(line?"line":"polygon");
            if (!points.is_array() || points.size()<(line?2:3) || points.size()>256)
                throw std::invalid_argument("Invalid marking path length");
            for (auto& p:points)
            {
                if (!p.is_array() || p.size()!=2) throw std::invalid_argument("Expected [x,y]");
                path.points.push_back({coord(p[0]),coord(p[1])});
            }
        }
        segments+=path.points.size()-(path.radius>0?1u:0u);
        if (segments>256) throw std::invalid_argument("Icon exceeds 256 segments");
    }
    return paths;
}

void Draw(std::vector<uint8_t>& image,uint32_t size,uint32_t cell,const std::string& key,const json* icon)
{
    const auto columns=size/MarkingPage::Cell;
    const auto x0=(cell%columns)*MarkingPage::Cell, y0=(cell/columns)*MarkingPage::Cell;
    auto set=[&](int x,int y,uint8_t v){image[(y0+y)*size+x0+x]=v;};
    if (!icon)
    {
        const auto& glyph=Type.at(key[0]);
        auto filled=[&](int i,int j) {
            return i>=0 && i<5 && j>=0 && j<7 && (glyph[j] & (16>>i));
        };
        // Join diagonal strokes with a chamfer instead of a single touching
        // corner. The thin parts of A, X and digits then survive minification.
        for (int y=0;y<56;++y)
            for (int x=0;x<40;++x)
            {
                const int i=x/8, j=y/8;
                bool ink=filled(i,j);
                for (int dy : {-1,1})
                    for (int dx : {-1,1})
                    {
                        const int d=(dx<0 ? x%8 : 7-x%8)+(dy<0 ? y%8 : 7-y%8);
                        if (d<5 && filled(i+dx,j) && filled(i,j+dy) && !filled(i+dx,j+dy))
                            ink=true;
                    }
                if (ink) set(x+12,y+4,255);
            }
        return;
    }
    const auto paths=Paths(*icon);
    for (int y=0;y<56;++y)
        for (int x=0;x<56;++x)
        {
            int area=0;
            for (int v=0;v<2;++v) for (int u=0;u<2;++u)
            {
                Point pt{(x+.25f+u*.5f)/56.f,(y+.25f+v*.5f)/56.f};
                if (std::any_of(paths.begin(),paths.end(),[&](auto& path){return path.Contains(pt);})) ++area;
            }
            set(x+4,y+4,uint8_t((255*area+2)/4));
        }
}
} // namespace

void MarkingAtlas::ValidateText(const std::string& text)
{
    if (text.empty() || text.size()>32 || text.find_first_not_of(' ')==std::string::npos)
        throw std::invalid_argument("Expected 1..32 visible characters");
    for (char c:text)
        if (!Type.count(c)) throw std::invalid_argument("Missing glyph in marking: "+text);
}
std::string MarkingAtlas::Icon(const json& spec)
{
    Paths(spec);
    return "@"+ContentKey(spec.dump());
}
uint64_t MarkingPage::Bytes() const
{
    uint64_t n=0;
    for (auto& pixels:mips) n+=pixels.size();
    return n;
}
MarkingAtlas MarkingAtlas::Build(const std::map<std::string,json>& icons)
{
    MarkingAtlas atlas;
    std::vector<std::string> keys;
    for (auto& entry:Type) keys.emplace_back(1,entry.first);
    for (auto& entry:icons) keys.push_back(entry.first);
    constexpr size_t capacity=MarkingPage::Capacity;
    if (keys.size()>4*capacity) throw std::invalid_argument("Marking atlas exceeds four pages");
    static std::mutex mutex;
    static std::map<std::string,std::weak_ptr<const MarkingPage>> pages;
    std::lock_guard<std::mutex> guard(mutex);
    for (auto it=pages.begin(); it!=pages.end(); )
        if (it->second.expired()) it=pages.erase(it); else ++it;
    for (size_t first=0;first<keys.size();first+=capacity)
    {
        const auto stop=(std::min)(first+capacity,keys.size());
        std::string version="glyphs-2/";
        for (size_t k=first;k<stop;++k)
        {
            version+=keys[k];
            atlas.glyphs[keys[k]]=uint32_t(k);
        }
        const auto hash=ContentKey(version);
        auto& cached=pages[hash];
        if (auto page=cached.lock())
        {
            atlas.pages.push_back(std::move(page));
            continue;
        }
        auto page=std::make_shared<MarkingPage>();
        page->key=hash;
        uint32_t columns=1;
        while (columns*columns<stop-first) columns*=2;
        page->size=columns*MarkingPage::Cell;
        page->mips.emplace_back(page->size*page->size);
        for (size_t i=first;i<stop;++i)
            Draw(page->mips.front(),page->size,uint32_t(i-first),keys[i],keys[i].size()==1?nullptr:&icons.at(keys[i]));
        for (uint32_t edge=page->size/2;edge>=columns*4;edge>>=1)
        {
            const auto& previous=page->mips.back();
            std::vector<uint8_t> pixels(edge*edge);
            for (uint32_t y=0;y<edge;++y)
                for (uint32_t x=0;x<edge;++x)
                {
                    auto i=(y*2*edge+x)*2;
                    pixels[y*edge+x]=uint8_t((previous[i]+previous[i+1]+previous[i+2*edge]+previous[i+2*edge+1]+2)/4);
                }
            page->mips.push_back(std::move(pixels));
        }
        cached=page;
        atlas.pages.push_back(std::move(page));
    }
    return atlas;
}
} // namespace Aurora::TextureGen
