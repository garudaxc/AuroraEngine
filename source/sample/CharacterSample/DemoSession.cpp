#include "DemoSession.h"
#include "Render/RHI/RenderProfile.h"
#include "NightLighting.h"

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
constexpr char kValley[] = "terrain-valley";
constexpr char kClassicValley[] = "terrain-valley-classic";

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

void AddPrefabs(json& children, const json& rows)
{
    for (const auto& row : rows)
        children.push_back(PrefabNode(row));
}

void AddFreight(const std::filesystem::path& directory, DemoLayout layout, const json& recipe,
    json& doc, json& children)
{
    auto cargo = Read(directory / "p2_cargo.json");
    auto props = Read(directory / "p2_depot.json");
    if (layout == DemoLayout::Depot)
    {
        children.push_back(DepotYard(cargo.at("ops").at(0)));
        AddPrefabs(children, props.at("ops"));
    }
    else
    {
        // The three interactive yard modes share the same cargo and material budget.
        props.at("prefabs")["inspection_pad"] = recipe.at("inspection_pad");
        for (auto* library : {&cargo, &props})
            for (auto& material : library->at("materials"))
                if (material.contains("surface_graph"))
                    material["surface_graph"]["resolution"] = 128;
        if (layout == DemoLayout::Inspection)
            AddLibrary(doc, Read(directory / "p4_motion.json"));
        else
        {
            auto terrain = Read(directory / "nordic_terrain.json");
            terrain.merge_patch(recipe.at("terrain"));
            children.push_back({{"name", "Terrain"}, {"components", {{"Terrain", std::move(terrain)}}}});
        }
    }
    AddLibrary(doc, cargo);
    AddLibrary(doc, props);
}

void AddWorkLights(json& children)
{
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
        children.push_back({{"name", "WorkLight" + std::to_string(i)},
            {"transform", {{"position", {x,y,spot ? 4.0f : 2.3f}}}}, {"components", {{"Light", lamp}}}});
    }
}

json ReadRecipe(const std::filesystem::path& directory, const DemoMode& mode)
{
    const bool classicValley = std::string_view(mode.id) == kClassicValley;
    auto recipe = Read(directory / (std::string(classicValley ? kValley : mode.id) + ".json"));
    if (classicValley)
    {
        // Both views of the valley use the same seed, controls, lighting and cameras.
        for (auto& node : recipe.at("nodes"))
            if (node.at("name") == "Terrain")
            {
                node.at("components").at("Terrain")["landform_mode"] = "classic";
                return recipe;
            }
        throw std::runtime_error("Valley demo requires a Terrain node.");
    }
    if (mode.layout != DemoLayout::Daylight)
        return recipe;
    // Daylight inherits the yard's terrain and prefabs. The replacement arrays
    // provide its own cameras and calibration spheres in place of the beacon.
    auto yard = Read(directory / "station.json");
    yard.merge_patch(recipe);
    return yard;
}

void Assemble(const std::filesystem::path& directory, DemoLayout layout, const json& recipe, json& doc)
{
    auto& children = doc.at("root").at("children");
    for (auto& child : children)
    {
        // Recipe overrides are restricted to presentation settings on host nodes.
        auto& components = child.at("components");
        for (const char* key : {"Camera", "Light", "Environment", "PostProcess"})
            if (components.contains(key) && recipe.contains(key))
                components[key].merge_patch(recipe.at(key));
        if (layout == DemoLayout::Ocean && components.contains("Terrain"))
            components["Terrain"]["enabled"] = false;
        if ((layout == DemoLayout::Particles || layout == DemoLayout::Ocean) && child.at("name") == "Character")
            components.at("Model")["visible"] = false;
    }

    switch (layout)
    {
    case DemoLayout::Station:
    case DemoLayout::Daylight:
    case DemoLayout::Inspection:
    case DemoLayout::Depot:
        AddFreight(directory, layout, recipe, doc, children);
        break;
    case DemoLayout::Ridge:
        AddRidge(children, Read(directory / "nordic_boulder_field.json"));
        break;
    case DemoLayout::Night:
        AddNightLighting(children, recipe.at("rig"));
        break;
    case DemoLayout::Character:
    case DemoLayout::Particles:
    case DemoLayout::Ocean:
        break;
    }

    if (recipe.contains("effects"))
        doc["procedural_assets"]["effects"] = recipe.at("effects");
    if (recipe.contains("prefabs"))
        AddPrefabs(children, recipe.at("prefabs"));
    if (recipe.contains("nodes"))
        for (const auto& node : recipe.at("nodes"))
        {
            if (node.contains("components") && node.at("components").contains("ParticleSystem") &&
                !std::filesystem::is_regular_file(directory / "clouds.json"))
                throw std::runtime_error("Missing particle density recipe clouds.json.");
            children.push_back(node);
        }
    if (layout == DemoLayout::Daylight)
        AddWorkLights(children);
}
} // namespace

const std::vector<DemoGroup>& DemoSession::Groups()
{
    static const std::vector<DemoGroup> groups{
        {"yard", "Freight yard", {
            {"station", "standard", "Standard", DemoLayout::Station},
            {"outdoor-lighting", "daylight", "Daylight", DemoLayout::Daylight},
            {"inspection", "inspection", "Inspection", DemoLayout::Inspection}}},
        {"character", "Character", {
            {"baseline", "standard", "Standard", DemoLayout::Character},
            {"rt-flat", "rt", "Ray tracing", DemoLayout::Character},
            {"projectors", "projectors", "Box and cone lights", DemoLayout::Character},
            {"studio-reflections", "reflections", "Studio reflections", DemoLayout::Character}}},
        {"stress", "Stress tests", {
            {"ridge", "ridge", "Ridge", DemoLayout::Ridge},
            {"depot", "depot", "Depot", DemoLayout::Depot}}},
        {kValley, "Alpine valley", {
            {kValley, "standard", "Watershed", DemoLayout::Character},
            {kClassicValley, "classic", "Classic", DemoLayout::Character}}},
        {"particles", "Particles", {{"particles", "standard", "Standard", DemoLayout::Particles}}},
#if defined(_WIN32)
        {"vfx", "GPU effects", {{"vfx", "standard", "Impact and fire", DemoLayout::Particles}}},
#endif
        {"night-lighting", "Night lighting", {{"night-lighting", "standard", "Standard", DemoLayout::Night}}},
        {"ocean", "Open ocean", {{"ocean", "standard", "Standard", DemoLayout::Ocean}}},
    };
#if defined(_WIN32)
    if (Aurora::IsMobileRender())
    {
        // The VFX sample uses Windows-only runtime TextureGen masks.
        static const auto mobileGroups = [] {
            auto result = groups;
            result.erase(std::remove_if(result.begin(), result.end(), [](const auto& group) {
                return std::string_view(group.id) == "vfx";
            }), result.end());
            return result;
        }();
        return mobileGroups;
    }
#endif
    return groups;
}

const DemoMode* DemoSession::Find(std::string_view id, const DemoGroup** group)
{
    for (const auto& entry : Groups())
        for (const auto& mode : entry.modes)
            if (id == mode.id)
            {
                if (group) *group = &entry;
                return &mode;
            }
    return nullptr;
}

bool DemoSession::Load(const std::filesystem::path& directory, const std::string& name,
    const json& baseline, Scene& scene, DemoSession& result, std::string& error)
{
    DemoSession next;
    next.mode_ = Find(name, &next.group_);
    if (!next.mode_)
    {
        error = "Unknown demo: " + name;
        return false;
    }
    try
    {
        // Build each demo from the unmodified host scene.
        json doc = baseline;
        if (name != "baseline")
        {
            auto recipe = ReadRecipe(directory, next.Mode());
            next.spawn = Point(recipe.at("spawn"));
            next.yaw = recipe.value("yaw_deg", -90.0f) * (Mathf::PI / 180);
            ReadViews(next, recipe.at("views"), recipe.value("initial_view", 0u));
            // Keep the selected viewpoint for direct A/B comparisons. Reload still resets it.
            if (next.group_ == result.group_ && next.mode_ != result.mode_ &&
                std::string_view(next.Group().id) == kValley && result.view <= next.views.size())
                next.view = result.view;
            Assemble(directory, next.Mode().layout, recipe, doc);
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
    return {{"id", Mode().id}, {"spawn", xyz(spawn)}, {"yaw", yaw}, {"views", std::move(presets)}, {"view", view}};
}

bool DemoSession::Restore(const json& data, std::string& error)
{
    // The scene checkpoint owns the live camera transform and the loaded assets.
    try
    {
        DemoSession next;
        next.mode_ = Find(data.at("id").get<std::string>(), &next.group_);
        next.spawn = Point(data.at("spawn"));
        next.yaw = data.at("yaw").get<float>();
        if (!next.mode_ || !std::isfinite(next.yaw))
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
