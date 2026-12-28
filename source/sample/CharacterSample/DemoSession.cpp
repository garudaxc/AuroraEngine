#include "DemoSession.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace CharacterSample
{
using namespace Aurora;
using json = nlohmann::json;
namespace
{
json Read(const std::filesystem::path& file)
{
    std::ifstream stream(file, std::ios::binary);
    if (!stream)
        throw std::runtime_error("Missing demo asset: " + file.u8string());
    return json::parse(stream);
}

Vector3f Point(const json& value)
{
    const auto a = value.get<std::array<float, 3>>();
    if (value.size() != 3 || !std::isfinite(a[0]) || !std::isfinite(a[1]) || !std::isfinite(a[2]))
        throw std::runtime_error("Invalid demo position.");
    return {a[0], a[1], a[2]};
}

void ReadViews(DemoSession& demo, const json& views, const json& index)
{
    if (!views.is_array() || !index.is_number_integer() || index < 0 || index > views.size())
        throw std::runtime_error("Invalid demo camera index.");
    for (const auto& view : views)
    {
        const float fov = view.at("fov").get<float>();
        if (!(fov > 0 && fov < 180))
            throw std::runtime_error("Invalid demo field of view.");
        demo.views.push_back({view.at("name").get<std::string>(), Point(view.at("eye")), Point(view.at("target")), fov});
    }
    demo.view = index.get<size_t>();
}

// Load only the procedural library for the active scene. The original SDK
// example files remain the source of the assembly, surface and motion definitions.
void AddLibrary(json& scene, const json& source)
{
    for (const char* key : {"materials", "meshes", "prefabs"})
        scene["procedural_assets"][key].update(source.at(key));
    if (source.contains("motions"))
        scene["motions"].update(source.at("motions"));
}

json PrefabNode(json source)
{
    json node = {{"name", source.at("name")}};
    for (const char* key : {"position", "rotation_euler_deg", "scale"})
        if (source.contains(key))
            node["transform"][key] = source.at(key);
    for (const char* key : {"name", "op", "position", "rotation_euler_deg", "scale"})
        source.erase(key);
    node["components"]["PrefabInstance"] = std::move(source);
    return node;
}

// Match the 40 x 25 stress layout from tools/agent/p2_freight.py without
// shipping a thousand expanded rows in the normal interactive scene.
json DepotYard(json source)
{
    static constexpr unsigned colors[] = {
        0x138EC4, 0xE5961E, 0xC84A35, 0x287764, 0xF1E6C9, 0x444D66, 0x749DAB, 0xAE5A31};
    static constexpr const char* variants[] = {"medium", "light", "heavy"};
    auto rows = json::array();
    for (unsigned i = 0; i != 1000; ++i)
    {
        const unsigned x = i % 40, y = i / 40;
        const unsigned rgb = colors[(x * 5 + y * 3 + x / 4) % 8];
        const double px = i == 1 ? 3.77 : 3.1 * x + 2.6 * (x / 4) + (i >= 2 && i < 40 ? 2.9 : 0.0);
        json row = {
            {"position", {px, 3.15 * y + 3.6 * (y / 2), 0}},
            {"color_tint", {(rgb >> 16) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, 1}},
            {"placement_id", "C" + std::to_string(10000 + i).substr(1)},
            {"variant", variants[(x + 2 * y) % 3]}};
        if (i == 0)
        {
            row["color_tint"] = {0.96, 0.62, 0.09, 1};
            row["labels"] = {{"id_plate.line", "DEPOT 07"}};
        }
        if (i == 1) row["color_tint"] = {0.048, 0.49, 0.73, 1};
        if (i == 2) row["color_tint"] = {0.79, 0.18, 0.065, 1};
        rows.push_back(std::move(row));
    }
    source["name"] = "Yard";
    source["position"] = {10, 5, 0};
    source["params"]["paint"] = "#FFFFFF";
    source["instances"] = {{"mode", "explicit"}, {"explicit_instances", std::move(rows)}};
    return PrefabNode(std::move(source));
}

void AddRidge(json& children, const json& recipe)
{
    for (const auto& op : recipe.at("ops"))
    {
        json node = {{"name", op.at("name")}};
        auto& components = node["components"];
        if (op.contains("terrain"))
            components["Terrain"] = op.at("terrain");
        else
        {
            node["transform"]["position"] = op.at("position");
            components = op.value("components", json::object());
            components["LODGroup"] = op.at("lod_group");
            components["Model"] = {{"source", "primitive"}, {"primitive_kind", op.at("primitive")},
                {"primitive_size", op.at("size")}, {"primitive_segments", op.value("segments", 24)},
                {"base_color", op.at("base_color")}, {"roughness", op.at("roughness")}, {"override_material", true}};
        }
        children.push_back(std::move(node));
    }
}
}

bool DemoSession::IsKnown(std::string_view name)
{
    return std::find(std::begin(Names), std::end(Names), name) != std::end(Names);
}

bool DemoSession::Load(const std::filesystem::path& directory, const std::string& name,
    const json& baseline, Scene& scene, DemoSession& result, std::string& error)
{
    if (!IsKnown(name))
    {
        error = "Unknown demo: " + name;
        return false;
    }
    try
    {
        DemoSession next;
        next.id = name;
        json doc = baseline;
        auto& children = doc.at("root").at("children");
        if (name != "baseline")
        {
            // Keep the cargo, apron and terrain identical to the legacy station.
            const bool outdoor = name == "outdoor-lighting";
            auto recipe = Read(directory / (name + ".json"));
            if (outdoor)
            {
                auto yard = Read(directory / "station.json");
                yard.merge_patch(recipe);
                recipe = std::move(yard);
                // Stable row-major names allow the Agent to edit any single lamp.
                for (unsigned i = 0; i < 128; ++i)
                {
                    const float x = (float(i % 8) - 3.5f) * 3.4f;
                    const float y = float(i / 8) * 3.0f - 4.0f;
                    const bool spot = (i + i / 8) % 2 == 0;
                    json lamp = {{"light_type", spot ? "spot" : "point"}, {"intensity", spot ? 5.0 : 1.75},
                        {"range", spot ? 7.0 : 4.0}, {"cast_shadows", false},
                        {"color", spot ? json::array({1,0.62,0.32}) : json::array({0.22,0.55,1})}};
                    if (spot) lamp["direction_to_light"] = {0,0,1};
                    recipe["nodes"].push_back({{"name", "WorkLight" + std::to_string(i)},
                        {"transform", {{"position", {x,y,spot ? 4.0f : 2.3f}}}}, {"components", {{"Light", lamp}}}});
                }
            }
            next.spawn = Point(recipe.at("spawn"));
            next.yaw = recipe.value("yaw_deg", -90.0f) * (Mathf::PI / 180);
            ReadViews(next, recipe.at("views"), recipe.value("initial_view", 0u));
            // Allow only presentation settings to override the five locked host nodes.
            for (auto& child : children)
                for (const char* key : {"Light", "Environment", "PostProcess"})
                    if (child.at("components").contains(key) && recipe.contains(key))
                        child["components"][key].merge_patch(recipe.at(key));

            if (name == "particles")
                for (auto& child : children)
                    if (child.at("name") == "Character")
                        child.at("components").at("Model")["visible"] = false;
            if (outdoor || name == "station" || name == "depot" || name == "inspection")
            {
                auto cargo = Read(directory / "p2_cargo.json");
                auto props = Read(directory / "p2_depot.json");
                if (name == "depot")
                {
                    children.push_back(DepotYard(cargo.at("ops").at(0)));
                    for (const auto& op : props.at("ops"))
                        children.push_back(PrefabNode(op));
                }
                else
                {
                    props.at("prefabs")["inspection_pad"] = recipe.at("inspection_pad");
                    for (auto* library : {&cargo, &props})
                        for (auto& material : library->at("materials"))
                            if (material.contains("surface_graph"))
                                material["surface_graph"]["resolution"] = 128;
                    if (outdoor || name == "station")
                    {
                        auto terrain = Read(directory / "nordic_terrain.json");
                        terrain.merge_patch(recipe.at("terrain"));
                        children.push_back({{"name", "Terrain"}, {"components", {{"Terrain", std::move(terrain)}}}});
                    }
                    else
                        AddLibrary(doc, Read(directory / "p4_motion.json"));
                }
                AddLibrary(doc, cargo);
                AddLibrary(doc, props);
            }
            if (name == "ridge")
                AddRidge(children, Read(directory / "nordic_boulder_field.json"));

            if (recipe.contains("prefabs"))
                for (const auto& item : recipe.at("prefabs"))
                    children.push_back(PrefabNode(item));
            if (recipe.contains("nodes"))
                for (const auto& node : recipe.at("nodes"))
                    children.push_back(node);
            if ((name == "station" || name == "particles") && !std::filesystem::is_regular_file(directory / "clouds.json"))
                throw std::runtime_error("Missing particle density recipe clouds.json.");
        }
        // Scene::Deserialize preserves the previous scene on a failed prefab link.
        if (!scene.Deserialize(doc, error))
            return false;
        result = std::move(next);
        return true;
    }
    catch (const std::exception& e)
    {
        error = "Demo " + name + ": " + e.what();
        return false;
    }
}

json DemoSession::Capture() const
{
    auto xyz = [](const Vector3f& p) { return json::array({p.x, p.y, p.z}); };
    auto presets = json::array();
    for (const auto& v : views)
        presets.push_back({{"name", v.name}, {"eye", xyz(v.eye)}, {"target", xyz(v.target)}, {"fov", v.fov}});
    return {{"id", id}, {"spawn", xyz(spawn)}, {"yaw", yaw}, {"views", std::move(presets)}, {"view", view}};
}

bool DemoSession::Restore(const json& data, std::string& error)
{
    // The scene checkpoint owns the live camera transform and the loaded assets.
    try
    {
        DemoSession next;
        next.id = data.at("id").get<std::string>();
        next.spawn = Point(data.at("spawn"));
        next.yaw = data.at("yaw").get<float>();
        if (!IsKnown(next.id) || !std::isfinite(next.yaw))
            throw std::runtime_error("Invalid demo id or heading.");
        ReadViews(next, data.at("views"), data.at("view"));
        *this = std::move(next);
        return true;
    }
    catch (const std::exception& e)
    {
        error = std::string("Demo checkpoint: ") + e.what();
        return false;
    }
}

void DemoSession::ApplyView(CameraComponent& camera, size_t index)
{
    view = index;
    if (view == 0)
    {
        camera.rigMode_ = CameraRigMode::Follow;
        camera.fovDeg_ = 60;
        camera.SyncNodeFromRig();
        return;
    }
    const auto& preset = views.at(index - 1);
    camera.rigMode_ = CameraRigMode::Free;
    camera.fovDeg_ = preset.fov;
    camera.Owner()->SetWorldPosition(preset.eye);
    camera.Owner()->LookAt(preset.target);
}
} // namespace CharacterSample
