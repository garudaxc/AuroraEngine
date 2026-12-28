#include "NightLighting.h"

#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace CharacterSample
{
namespace
{
using json = nlohmann::json;
using Triple = std::array<float, 3>;
constexpr float Pitch = 3.0f;

struct Surface
{
    Triple color;
    float metal, roughness;
    Triple emission{};
};
constexpr Surface Dark{{0.16f,0.19f,0.25f}, 0.64f, 0.32f};
constexpr Surface Alloy{{0.76f,0.78f,0.82f}, 0.85f, 0.22f};
constexpr Surface Satin{{0.78f,0.79f,0.83f}, 0.15f, 0.42f};

Surface Lens(Triple color, float intensity)
{
    for (float& channel : color) channel *= intensity;
    return {{0.14f,0.14f,0.14f}, 0.0f, 0.34f, color};
}

void Shape(json& children, const std::string& name, const char* kind, Triple position,
    Triple size, const Surface& surface, int segments = 20, Triple rotation = {})
{
    const auto& c = surface.color;
    json model = {{"source","primitive"}, {"primitive_kind",kind}, {"primitive_size",size},
        {"primitive_segments",segments}, {"surface_mode","solid"}, {"override_material",true},
        {"base_color",{c[0],c[1],c[2],1}}, {"metallic",surface.metal}, {"roughness",surface.roughness},
        {"emissive",surface.emission}, {"cast_shadow",false}};
    json transform = {{"position",position}};
    if (rotation != Triple{}) transform["rotation_euler_deg"] = rotation;
    children.push_back({{"name",name}, {"transform",std::move(transform)},
        {"components",{{"Model",std::move(model)}}}});
}

// The backdrop has no analytical lights. Switching an individual Light off leaves
// all geometry and emissive surfaces unchanged for pixel contribution tests.
void Arcade(json& children)
{
    Shape(children,"Foundation","box",{0,0,-0.21f},{55,36,0.34f},Dark);
    const auto rim = Lens({0.25f,0.64f,1},1.35f);
    for (int side : {-1,1})
    {
        const auto suffix = side > 0 ? "East" : "West";
        Shape(children,suffix,"box",{side*24.2f,0,0},{0.045f,24.4f,0.024f},rim);
        Shape(children,side > 0 ? "North" : "South","box",{0,side*12.2f,0},{48.44f,0.045f,0.024f},rim);
    }
    // Graduated lights around a metal gateway beyond the last row.
    constexpr int sections = 48;
    constexpr float radius = 7.5f, step = 3.14159265f / sections;
    for (int i = 0; i < sections; ++i)
    {
        const float a = (i + 0.5f) * step;
        const float x = radius * std::cos(a), z = radius * std::sin(a);
        const auto suffix = std::to_string(i);
        const auto tint = Lens({0.025f + 0.94f*i/sections, 0.32f, 1.0f}, 3.6f);
        const Triple rotation{0,-(i + 0.5f) * 180.0f / sections,0};
        Shape(children,"Arch"+suffix,"box",{x,14,z},{0.54f,0.6f,0.515f},Alloy,8,rotation);
        Shape(children,"Arc"+suffix,"box",{x,13.62f,z},{0.16f,0.055f,0.45f},tint,8,rotation);
    }
    for (int i = 0; i < 45; ++i)
    {
        const float x = (i-22)*2.3f, y = 24.0f + (i*13)%9;
        const float h = 2.0f + ((i*17+i*i*3)%19)*0.37f;
        const auto suffix = std::to_string(i);
        Shape(children,"Tower"+suffix,"box",{x,y,h*0.5f-1},{2.26f,4,h+2},Dark);
        const auto windows = Lens(i%3 ? Triple{0.20f,0.43f,1} : Triple{1,0.45f,0.20f},0.7f);
        for (int j = 0; j < 5 && h-j*0.8f > 1.5f; ++j)
            if ((i*11+j*7)%5 != 0)
                Shape(children,"Windows"+suffix+"_"+std::to_string(j),"box",
                    {x,y-2.08f,h-0.44f-j*0.8f},{1.54f,0.05f,0.082f},windows);
        if (i%4 == 1)
        {
            Shape(children,"Spire"+suffix,"box",{x,y,h+1},{0.1f,0.1f,2},Alloy);
            Shape(children,"Marker"+suffix,"box",{x,y,h+2},{0.13f,0.13f,0.18f},Lens({1,0.05f,0.1f},3));
        }
    }
}
}

void AddNightLighting(json& children, const json& rig)
{
    const auto palette = rig.at("palette").get<std::vector<Triple>>();
    if (palette.size() != NightColumns)
        throw std::runtime_error("Night lighting requires one RGB color per column.");
    Arcade(children);
    for (int row = 0; row < NightRows; ++row)
    {
        const float y = (row - (NightRows-1)*0.5f) * Pitch;
        const auto rowId = std::to_string(row);
        Shape(children,"Rail"+rowId,"box",{0,y+0.92f,4.18f},{49,0.036f,0.035f},Dark);
        for (int side : {-1,1})
            Shape(children,(side > 0 ? "Right" : "Left")+rowId,"box",
                {side*24.45f,y+0.92f,2.09f},{0.14f,0.14f,4.18f},Alloy);
        for (int col = 0; col < NightColumns; ++col)
        {
            const float x = (col - (NightColumns-1)*0.5f) * Pitch;
            const auto id = std::to_string(row*NightColumns + col);
            const bool spot = (row + col) % 2 == 0;
            const auto& color = palette[col];
            const Triple pos = spot ? Triple{x,y+0.85f,3.84f} : Triple{x,y,1.12f};
            json lamp = rig.at(spot ? "spot" : "point");
            lamp["light_type"] = spot ? "spot" : "point";
            lamp["color"] = color;
            lamp["cast_shadows"] = false;
            if (spot) lamp["direction_to_light"] = {0,0.85f,3.84f};
            children.push_back({{"name",NightLightPrefix+id}, {"transform",{{"position",pos}}},
                {"components",{{"Light",std::move(lamp)}}}});

            Shape(children,"Tile"+id,"box",{x,y,-0.018f},{2.975f,2.975f,0.036f},
                {{0.64f,0.66f,0.7f},0.27f,spot ? 0.4f : 0.31f});
            if (spot)
            {
                const Triple tilt{-12.48f,0,0}; // Aim down the same axis as the cone.
                Shape(children,"Can"+id,"cylinder",{x,pos[1]+0.04f,4.02f},{0.43f,0.43f,0.32f},Alloy,24,tilt);
                Shape(children,"Lens"+id,"cylinder",pos,{0.38f,0.38f,0.06f},Lens(color,5),24,tilt);
                if ((row + col) % 4 == 0)
                {
                    Shape(children,"Plinth"+id,"cylinder",{x,y,0.09f},{1.18f,1.18f,0.18f},Dark,40);
                    Shape(children,"Band"+id,"cylinder",{x,y,0.055f},{1.19f,1.19f,0.025f},Lens(color,1.1f),40);
                    Shape(children,"Specimen"+id,"sphere",{x,y,0.72f},{1.08f,1.08f,1.08f},
                        row%2 == 0 ? Satin : Alloy,40);
                }
            }
            else
            {
                Shape(children,"Foot"+id,"cylinder",{x,y,0.065f},{0.60f,0.60f,0.13f},Dark);
                Shape(children,"Stem"+id,"cylinder",{x,y,0.53f},{0.19f,0.19f,0.9f},Alloy);
                Shape(children,"Globe"+id,"sphere",pos,{0.36f,0.36f,0.36f},Lens(color,6),24);
            }
        }
    }
}
} // namespace CharacterSample
