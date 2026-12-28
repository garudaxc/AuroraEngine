#include "PortraitStudio.h"
#define TINYGLTF_NO_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include "tiny_gltf.h"
#include "stb/stb_image.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <stdexcept>

namespace DigitalHuman
{
using namespace Aurora;
using nlohmann::json;
namespace
{
// TinyGLTF treats missing external images as warnings. Inspect the metadata
// and image headers here, leaving all mesh and pixel decoding to the renderer.
void CheckModelAssets(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::string ext = path.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    json model;
    if (ext == ".glb")
    {
        // GLB 2.0 header and first chunk (JSON), little endian on Windows.
        std::array<std::uint32_t, 5> h{};
        if (!stream.read(reinterpret_cast<char*>(h.data()), sizeof(h)) ||
            h[0] != 0x46546c67u || h[1] != 2 || h[2] != std::filesystem::file_size(path) ||
            h[4] != 0x4e4f534au || h[3] > h[2] - sizeof(h))
            throw std::runtime_error("Invalid studio GLB header: " + path.u8string());
        std::string chunk(h[3], ' ');
        if (!stream.read(chunk.data(), h[3]))
            throw std::runtime_error("Incomplete studio GLB metadata: " + path.u8string());
        model = json::parse(chunk);
    }
    else stream >> model;
    if (!model.contains("meshes") || !model.at("meshes").is_array() || model.at("meshes").empty())
        throw std::runtime_error("No meshes in studio model: " + path.u8string());

    for (const std::string key : {"images", "buffers"})
    {
        if (!model.contains(key)) continue;
        for (const auto& item : model.at(key))
        {
            if (!item.contains("uri"))
            {
                if (key == "images" && !item.contains("bufferView"))
                    throw std::runtime_error("Missing image source in " + path.u8string());
                continue;
            }
            const auto uri = item.at("uri").get<std::string>();
            if (uri.rfind("data:", 0) == 0) continue;
            std::string name;
            if (!tinygltf::URIDecode(uri, &name, nullptr) || name.empty())
                throw std::runtime_error("Invalid external URI in " + path.u8string());
            const auto file = path.parent_path() / std::filesystem::u8path(name);
            if (!std::filesystem::is_regular_file(file) || !std::filesystem::file_size(file))
                throw std::runtime_error("Missing or empty studio dependency: " + file.u8string());
            if (key == "buffers" && std::filesystem::file_size(file) != item.at("byteLength").get<std::uintmax_t>())
                throw std::runtime_error("Unexpected studio buffer size: " + file.u8string());
            if (key == "images")
            {
                std::FILE* image = nullptr;
                int w = 0, h = 0, channels = 0;
                if (_wfopen_s(&image, file.c_str(), L"rb") != 0)
                    throw std::runtime_error("Unreadable studio image: " + file.u8string());
                const bool valid = stbi_info_from_file(image, &w, &h, &channels) != 0;
                std::fclose(image);
                if (!valid || w <= 0 || h <= 0)
                    throw std::runtime_error("Invalid studio image header: " + file.u8string());
            }
        }
    }
}

Vector3f ReadVector(const json& data, const char* key)
{
    const auto& v = data.at(key);
    if (!v.is_array() || v.size() != 3) throw std::runtime_error(std::string("Expected three values in ") + key);
    return Vector3f(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
}

void NormalizeView(Vector3f& forward, Vector3f& up)
{
    if (forward.LengthSQ() < 1e-8f || forward.Cross(up).LengthSQ() < 1e-8f)
        throw std::runtime_error("Invalid camera or light orientation.");
    forward.Normalize();
    up -= forward * forward.Dot(up);
    up.Normalize();
}
} // namespace

PortraitStudio::Lamp PortraitStudio::ParseLight(const json& data)
{
    Lamp lamp{};
    lamp.position = ReadVector(data, "position");
    lamp.direction = ReadVector(data, "forward");
    lamp.up = ReadVector(data, "up");
    NormalizeView(lamp.direction, lamp.up);
    lamp.color = ReadVector(data, "color");
    lamp.intensity = data.at("intensity").get<float>();
    lamp.radius = data.value("radius", 0.025f);
    lamp.range = data.value("range", 10.0f);
    lamp.width = data.value("width", 0.0f);
    lamp.height = data.value("height", 0.0f);
    lamp.inner = data.value("inner", 0.0f);
    lamp.outer = data.value("outer", 45.0f);
    lamp.mask = data.value("mask", 0xffffu);
    lamp.castsShadow = data.value("shadow", false);
    lamp.bias = data.value("bias", 0.00025f);
    if (lamp.range <= 0 || lamp.intensity < 0 || (lamp.width > 0) != (lamp.height > 0))
        throw std::runtime_error("Invalid light range, intensity or box dimensions.");
    return lamp;
}

bool PortraitStudio::Load(const std::filesystem::path& path, std::string& error)
{
    error.clear();
    shots_.clear();
    if (path.empty()) { error = "Missing studio path."; return false; }
    try
    {
        std::ifstream stream(path);
        if (!stream) throw std::runtime_error("Studio file not found.");
        json doc;
        stream >> doc;
        const auto asset = [&](const char* key) -> std::string {
            const auto name = doc.value(key, std::string{});
            if (name.empty()) return {};
            const auto file = path.parent_path() / std::filesystem::u8path(name);
            if (!std::filesystem::is_regular_file(file))
                throw std::runtime_error("Missing studio asset: " + name);
            return file.u8string();
        };
        costume_ = asset("costume");
        diffuse_ = asset("diffuse");
        backdrop_ = asset("backdrop");
        if (!costume_.empty()) CheckModelAssets(std::filesystem::u8path(costume_));
        if (!backdrop_.empty()) CheckModelAssets(std::filesystem::u8path(backdrop_));
        backdropMask_ = doc.value("backdropMask", 0xffffu);
        diffuseGain_ = doc.value("diffuseGain", 1.0f);
        specularGain_ = doc.value("specularGain", 1.0f);
        shadowSize_ = doc.value("shadowSize", 0u);
        layers_ = doc.value("layers", 0xffffu);
        initial_ = doc.value("defaultShot", 1);
        background_ = ReadVector(doc, "background");
        tintBackdrop_ = doc.contains("backdropTint");
        if (tintBackdrop_) backdropColor_ = ReadVector(doc, "backdropTint");
        exposure_ = doc.value("exposureEv", 0.0f);
        bloom_ = doc.value("bloom", 0.0f);
        threshold_ = doc.value("threshold", 1.0f);
        material_ = doc.value("material", json::object());
        std::vector<Lamp> fixed;
        for (const auto& l : doc.at("lights")) fixed.push_back(ParseLight(l));
        for (const auto& item : doc.at("shots"))
        {
            Shot shot{};
            shot.name = item.at("name").get<std::string>();
            shot.eye = ReadVector(item, "eye");
            shot.forward = ReadVector(item, "forward");
            shot.up = ReadVector(item, "up");
            NormalizeView(shot.forward, shot.up);
            shot.fov = item.at("fov").get<float>();
            shot.distance = item.at("distance").get<float>();
            shot.nearPlane = item.value("near", 0.01f);
            if (shot.fov < 1 || shot.fov > 150 || shot.distance <= shot.nearPlane || shot.nearPlane < .001f)
                throw std::runtime_error("Invalid lens or target distance.");
            auto& image = shot.image;
            image.renderScale = doc.value("renderScale", 1.0f);
            image.lift = doc.value("lift", image.lift);
            image.gain = doc.value("gain", image.gain);
            image.sampleDepth = doc.value("sampleDepth", false);
            image.aces = doc.value("aces", true);
            image.contrast = doc.value("contrast", 0.0f);
            image.saturation = doc.value("saturation", 0.0f);
            image.vignette = doc.value("vignette", 0.0f);
            image.vignetteSmoothness = doc.value("vignetteSmoothness", 0.25f);
            if (item.contains("focus"))
            {
                const auto& f = item.at("focus");
                image.nearBlurStart = f.at(0).get<float>();
                image.nearBlurEnd = f.at(1).get<float>();
                image.farBlurStart = f.at(2).get<float>();
                image.farBlurEnd = f.at(3).get<float>();
                image.blurRadius = item.value("blur", 0.0f);
            }
            image = image.Sanitized();
            shot.lights = fixed;
            for (const auto& l : item.at("lights")) shot.lights.push_back(ParseLight(l));
            if (!shots_.empty() && shots_.front().lights.size() != shot.lights.size())
                throw std::runtime_error("Each shot must define the same number of light slots.");
            shots_.push_back(std::move(shot));
        }
        if (Count() > 64 || initial_ < 1 || initial_ > Count()) throw std::runtime_error("Invalid shot list.");
        return true;
    }
    catch (const std::exception& e)
    {
        shots_.clear();
        error = path.u8string() + ": " + e.what();
        return false;
    }
}

void PortraitStudio::Mount(Scene& scene, DigitalHumanMaterialComponent& mat) const
{
    auto& subject = *mat.Owner();
    auto* model = subject.GetComponent<ModelComponent>();
    model->lightMask_ = model->shadowMask_ = layers_;
    if (!costume_.empty())
    {
        auto& node = scene.CreateNode("Costume", &subject, SceneNodeFlags::Locked);
        auto& pbr = node.AddComponent<ModelComponent>();
        pbr.source_ = ModelSource::GltfStatic;
        pbr.assetPath_ = costume_;
        pbr.lightMask_ = pbr.shadowMask_ = layers_;
        pbr.overrideMaterial_ = false;
    }
    if (!backdrop_.empty())
    {
        auto& node = scene.CreateNode("Backdrop", &scene.Root(), SceneNodeFlags::Locked);
        auto& pbr = node.AddComponent<ModelComponent>();
        pbr.source_ = ModelSource::GltfStatic;
        pbr.assetPath_ = backdrop_;
        pbr.lightMask_ = pbr.shadowMask_ = backdropMask_;
        pbr.castShadow_ = false;
        if (tintBackdrop_)
        {
            pbr.overrideMaterial_ = true;
            pbr.baseColor_ = Vector4f(backdropColor_.x, backdropColor_.y, backdropColor_.z, 1);
            pbr.roughness_ = 1.0f;
        }
    }
    auto& lights = scene.CreateNode("Lights", &scene.Root(), SceneNodeFlags::Locked);
    for (size_t i = 0; i < shots_.front().lights.size(); ++i)
        scene.CreateNode("Studio" + std::to_string(i+1), &lights, SceneNodeFlags::Locked).AddComponent<LightComponent>();

    auto& env = *scene.FindFirstComponent<EnvironmentComponent>();
    env.diffuseHdrPath_ = diffuse_;
    env.diffuseGain_ = diffuseGain_;
    env.radianceGain_ = specularGain_;
    env.showSky_ = false;
    env.MarkEnvironmentDirty();
    auto& post = *scene.FindFirstComponent<PostProcessComponent>();
    post.forwardPlus_.enabled = true;
    post.localShadowSize_ = shadowSize_;
    post.exposureEv_ = exposure_;
    post.bloom_.enabled = bloom_ > 0;
    post.bloom_.intensity = bloom_;
    post.bloom_.threshold = threshold_;
    mat.sssStrength_ = material_.value("sss", mat.sssStrength_);
    mat.detailNormalScale_ = material_.value("detail", mat.detailNormalScale_);
    mat.roughnessMultiplier_ = material_.value("roughness", mat.roughnessMultiplier_);
    mat.oilLobeWeight_ = material_.value("oil", mat.oilLobeWeight_);
    mat.transmissionStrength_ = material_.value("transmission", mat.transmissionStrength_);
    mat.sheenStrength_ = material_.value("sheen", mat.sheenStrength_);
    mat.refractionDepth_ = material_.value("refraction", mat.refractionDepth_);
    mat.causticsStrength_ = material_.value("caustics", mat.causticsStrength_);
    mat.corneaCatchlight_ = material_.value("catchlight", mat.corneaCatchlight_);
    mat.hairAlphaCutoff_ = material_.value("alphaCutoff", mat.hairAlphaCutoff_);
    mat.hairSpecular_ = material_.value("hairSpecular", mat.hairSpecular_);
    mat.hairTransmission_ = material_.value("hairTransmission", mat.hairTransmission_);
}

void PortraitStudio::Select(Scene& scene, int number, bool lockLights) const
{
    const auto* selected = ResolveShot(number);
    auto* camera = scene.FindPrimaryCamera();
    if (!selected || !camera) return;
    const auto& shot = *selected;
    auto& cam = *camera;
    cam.rigMode_ = CameraRigMode::Orbit;
    cam.fovDeg_ = shot.fov;
    cam.nearPlane_ = shot.nearPlane;
    cam.farPlane_ = 30.0f;
    cam.minDistance_ = 0.01f;
    cam.maxDistance_ = 15.0f;
    cam.clearColor_ = Vector4f(background_.x, background_.y, background_.z, 1);
    cam.orbitTarget_ = cam.orbitGoalTarget_ = shot.eye + shot.forward * shot.distance;
    cam.orbitDistance_ = cam.orbitTargetDistance_ = shot.distance;
    cam.orbitYaw_ = cam.orbitGoalYaw_ = std::atan2(shot.forward.y, shot.forward.x);
    cam.orbitPitch_ = cam.orbitGoalPitch_ = -std::asin(std::clamp(shot.forward.z, -1.0f, 1.0f));
    Vector3f right = shot.forward.Cross(Vector3f::UNIT_Z);
    right.Normalize();
    cam.orbitRoll_ = std::atan2(shot.up.Dot(right), shot.up.Dot(right.Cross(shot.forward)));
    cam.SyncNodeFromRig();
    if (lockLights) return;
    for (size_t i = 0; i < shot.lights.size(); ++i)
    {
        const auto& lamp = shot.lights[i];
        auto* node = scene.FindByPath("/Lights/Studio" + std::to_string(i+1));
        if (!node) continue;
        auto* light = node->GetComponent<LightComponent>();
        if (!light) continue;
        Transform pose;
        pose.LookAt(lamp.position, lamp.position + lamp.direction, lamp.up);
        node->SetWorldTransform(pose);
        light->lightType_ = lamp.width > 0 ? LightType::Box : LightType::Spot;
        light->range_ = lamp.range;
        light->intensity_ = lamp.intensity;
        light->color_ = lamp.color;
        light->sourceRadius_ = lamp.radius;
        light->boxWidth_ = lamp.width > 0 ? lamp.width : 1.0f;
        light->boxHeight_ = lamp.height > 0 ? lamp.height : 1.0f;
        light->innerConeDeg_ = lamp.inner;
        light->outerConeDeg_ = lamp.outer;
        light->castShadows_ = lamp.castsShadow;
        light->shadowBias_ = lamp.bias;
        light->lightMask_ = light->shadowMask_ = lamp.mask;
    }
}
} // namespace DigitalHuman
