#include "ShaderAssetsDX11.h"
#include "Core/EngineCVars.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include "tinygltf/json.hpp"
#include "Resource/FileSystem.h"
#include "Resource/PakFile.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <utility>

#pragma comment(lib, "d3dcompiler.lib")

namespace Aurora
{
namespace
{
using nlohmann::json;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

constexpr char IndexName[] = "index.json";
constexpr int PackVersion = 2;
constexpr uint32_t MaxEntrySize = 16 * 1024 * 1024;

std::runtime_error Error(const std::string& message)
{
    return std::runtime_error(message);
}

bool ValidId(const std::string& id)
{
    return !id.empty() && id.size() <= 64 && std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

void ValidateIdentity(const std::string& id, const std::string& pass)
{
    if (!ValidId(id))
        throw Error("invalid Shader ID '" + id + "'");
    if (pass != "Forward" && pass != "Overlay" && pass != ShadowCasterPassDX11 &&
        pass != HdrForwardPassDX11 && pass != FullscreenPassDX11 && pass != ComputePassDX11)
        throw Error("unknown pass '" + pass + "'");
}

fs::path InsideRoot(const fs::path& root, const fs::path& path)
{
    const auto resolved = fs::canonical(path);
    const auto relative = resolved.lexically_relative(root);
    if (relative.empty() || relative.is_absolute() || *relative.begin() == L"..")
        throw Error("source outside Shader asset directory: " + path.u8string());
    return resolved;
}

ShaderScopeDX11 BufferScope(std::string_view name, bool compute)
{
    if (compute)
    {
        if (name == "ComputeParams")
            return ShaderScopeDX11::Draw;
        throw Error("unknown compute constant buffer '" + std::string(name) + "'");
    }
    if (name == "ViewParams" || name.find("ViewParams_") == 0)
        return ShaderScopeDX11::View;
    if (name == "MaterialParams")
        return ShaderScopeDX11::Material;
    if (name == "DrawParams")
        return ShaderScopeDX11::Draw;
    throw Error("unknown constant buffer '" + std::string(name) + "'");
}

ShaderValueType ConstantType(uint32_t width)
{
    switch (width)
    {
    case 1: return ShaderValueType::Float;
    case 2: return ShaderValueType::Float2;
    case 3: return ShaderValueType::Float3;
    case 4: return ShaderValueType::Float4;
    case 16: return ShaderValueType::Matrix4x4;
    default: throw Error("invalid Shader constant width");
    }
}

class Includes final : public ID3DInclude
{
public:
    Includes(const fs::path& root, const fs::path& source) : root_(root), source_(source) {}

    HRESULT __stdcall Open(D3D_INCLUDE_TYPE type, LPCSTR name, LPCVOID parent,
        LPCVOID* data, UINT* size) override
    {
        try
        {
            const auto found = open_.find(parent);
            const auto& parentFile = found == open_.end() ? source_ : found->second->path;
            const auto& directory = type == D3D_INCLUDE_SYSTEM ? root_ : parentFile.parent_path();
            auto entry = std::make_unique<Entry>();
            entry->path = InsideRoot(root_, directory / fs::u8path(name));
            entry->bytes = FileSystem::ReadLocalBytes(entry->path, MaxEntrySize);
            *size = static_cast<UINT>(entry->bytes.size());
            entry->bytes.push_back(0);
            *data = entry->bytes.data();
            open_.emplace(*data, std::move(entry));
            return S_OK;
        }
        catch (const std::exception& e)
        {
            error = e.what();
            return E_FAIL;
        }
    }

    HRESULT __stdcall Close(LPCVOID data) override
    {
        open_.erase(data);
        return S_OK;
    }

    std::string error;

private:
    struct Entry
    {
        fs::path path;
        std::vector<uint8_t> bytes;
    };
    const fs::path& root_;
    const fs::path& source_;
    std::map<LPCVOID, std::unique_ptr<Entry>> open_;
};

struct SignatureField
{
    std::string name;
    UINT semanticIndex;
    UINT shaderRegister;
    D3D_REGISTER_COMPONENT_TYPE type;
    BYTE mask;
};

enum class StageKind { Vertex, Pixel, Compute };

void Reflect(ShaderStageDX11& stage, StageKind kind, std::vector<SignatureField>& signature)
{
    ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(stage.bytecode.data(), stage.bytecode.size(), IID_ID3D11ShaderReflection,
        reinterpret_cast<void**>(reflection.GetAddressOf()))))
        throw Error("cannot reflect compiled Shader");
    D3D11_SHADER_DESC desc{};
    if (FAILED(reflection->GetDesc(&desc)))
        throw Error("cannot read Shader reflection");
    if (kind != StageKind::Compute)
    {
        const bool vertex = kind == StageKind::Vertex;
        const UINT count = vertex ? desc.OutputParameters : desc.InputParameters;
        for (UINT i = 0; i < count; ++i)
        {
            D3D11_SIGNATURE_PARAMETER_DESC parameter{};
            const HRESULT status = vertex ? reflection->GetOutputParameterDesc(i, &parameter) :
                reflection->GetInputParameterDesc(i, &parameter);
            if (FAILED(status))
                throw Error("cannot read Shader signature");
            // Other pixel-shader system values, such as SV_IsFrontFace, come from rasterization.
            if (vertex || parameter.SystemValueType == D3D_NAME_UNDEFINED || parameter.SystemValueType == D3D_NAME_POSITION)
                signature.push_back({parameter.SemanticName, parameter.SemanticIndex, parameter.Register,
                    parameter.ComponentType, parameter.Mask});
        }
    }
    const bool compute = kind == StageKind::Compute;
    for (UINT i = 0; i < desc.BoundResources; ++i)
    {
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        reflection->GetResourceBindingDesc(i, &binding);
        if (binding.BindCount != 1)
            throw Error("resource arrays are unsupported: " + std::string(binding.Name));
        if (binding.Type == D3D_SIT_TEXTURE && binding.Dimension == D3D_SRV_DIMENSION_TEXTURE2D)
            stage.resources.push_back({binding.Name, ShaderResourceKindDX11::Texture, binding.BindPoint});
        else if (binding.Type == D3D_SIT_TEXTURE && binding.Dimension == D3D_SRV_DIMENSION_TEXTURECUBE)
            stage.resources.push_back({binding.Name, ShaderResourceKindDX11::TextureCube, binding.BindPoint});
        else if (binding.Type == D3D_SIT_SAMPLER)
            stage.resources.push_back({binding.Name, ShaderResourceKindDX11::Sampler, binding.BindPoint});
        else if (compute && binding.Type == D3D_SIT_STRUCTURED)
            stage.resources.push_back({binding.Name, ShaderResourceKindDX11::StructuredBuffer, binding.BindPoint});
        else if (compute && binding.Type == D3D_SIT_BYTEADDRESS)
            stage.resources.push_back({binding.Name, ShaderResourceKindDX11::ByteAddressBuffer, binding.BindPoint});
        else if (compute && binding.Type == D3D_SIT_UAV_RWBYTEADDRESS)
            stage.resources.push_back({binding.Name, ShaderResourceKindDX11::RWByteAddressBuffer, binding.BindPoint});
        else if (compute && binding.Type == D3D_SIT_UAV_RWSTRUCTURED)
            stage.resources.push_back({binding.Name, ShaderResourceKindDX11::RWStructuredBuffer, binding.BindPoint});
        else if (binding.Type == D3D_SIT_CBUFFER)
        {
            auto* buffer = reflection->GetConstantBufferByName(binding.Name);
            D3D11_SHADER_BUFFER_DESC bufferDesc{};
            buffer->GetDesc(&bufferDesc);
            ShaderBufferDX11 layout{BufferScope(binding.Name, compute), binding.BindPoint, bufferDesc.Size, {}};
            for (UINT j = 0; j < bufferDesc.Variables; ++j)
            {
                auto* variable = buffer->GetVariableByIndex(j);
                D3D11_SHADER_VARIABLE_DESC field{};
                D3D11_SHADER_TYPE_DESC type{};
                variable->GetDesc(&field);
                if (!(field.uFlags & D3D_SVF_USED))
                    continue;
                variable->GetType()->GetDesc(&type);
                const bool matrix = type.Class == D3D_SVC_MATRIX_ROWS || type.Class == D3D_SVC_MATRIX_COLUMNS;
                const bool scalarOrVector = type.Class == D3D_SVC_SCALAR || type.Class == D3D_SVC_VECTOR;
                if (compute && (type.Type == D3D_SVT_UINT || type.Type == D3D_SVT_INT) && !type.Elements && scalarOrVector)
                    continue;
                if (type.Type != D3D_SVT_FLOAT || type.Elements ||
                    (matrix ? type.Rows != 4 || type.Columns != 4 : !scalarOrVector))
                    throw Error("unsupported parameter type: " + std::string(field.Name));
                layout.fields.push_back({field.Name, field.StartOffset, ConstantType(type.Rows * type.Columns),
                    type.Class == D3D_SVC_MATRIX_ROWS});
            }
            stage.buffers.push_back(std::move(layout));
        }
        else
            throw Error("unsupported resource: " + std::string(binding.Name));
    }
}

struct StageSource
{
    fs::path path;
    std::string entry;
};

struct Manifest
{
    std::string id;
    std::string pass;
    fs::path path;
    std::optional<StageSource> vertex;
    std::optional<StageSource> pixel;
    std::optional<StageSource> compute;
    std::map<std::string, std::vector<float>> defaults;
};

Manifest ReadManifest(const fs::path& path)
{
    try
    {
        const auto source = json::parse(FileSystem::ReadLocalBytes(path, MaxEntrySize));
        const auto stage = [&](const char* key) {
            const auto& item = source.at(key);
            return StageSource{path.parent_path() / fs::u8path(item.at("file").get<std::string>()),
                item.value("entry", std::string("Main"))};
        };
        Manifest result{source.at("id"), source.at("pass"), path, {}, {}, {}, {}};
        ValidateIdentity(result.id, result.pass);
        if (result.pass == ComputePassDX11)
        {
            if (source.contains("vertex") || source.contains("pixel") || source.contains("defaults"))
                throw Error("Compute pass requires only a compute stage");
            result.compute = stage("compute");
        }
        else
        {
            if (source.contains("compute"))
                throw Error("graphics pass cannot declare a compute stage");
            result.vertex = stage("vertex");
            if (result.pass != ShadowCasterPassDX11 || source.contains("pixel"))
                result.pixel = stage("pixel");
            if (source.contains("defaults"))
                result.defaults = source.at("defaults").get<decltype(result.defaults)>();
        }
        return result;
    }
    catch (const std::exception& e)
    {
        throw Error(path.u8string() + ": " + e.what());
    }
}

ShaderStageDX11 Compile(const fs::path& root, const StageSource& source, StageKind kind,
    std::vector<SignatureField>& signature, UINT flags)
{
    const char* profile = kind == StageKind::Vertex ? "vs_4_0" :
        (kind == StageKind::Pixel ? "ps_4_0" : "cs_5_0");
    try
    {
        const auto path = InsideRoot(root, source.path);
        const auto input = FileSystem::ReadLocalBytes(path, MaxEntrySize);
        const auto name = path.lexically_relative(root).generic_u8string();
        Includes includes(root, path);
        ComPtr<ID3DBlob> output, diagnostic;
        if (FAILED(D3DCompile(input.data(), input.size(), name.c_str(), nullptr, &includes,
            source.entry.c_str(), profile, flags, 0,
            output.GetAddressOf(), diagnostic.GetAddressOf())))
        {
            const auto* message = diagnostic ? static_cast<const char*>(diagnostic->GetBufferPointer()) :
                "D3DCompile failed";
            throw Error(std::string(message) + (includes.error.empty() ? "" : "\n" + includes.error));
        }
        ShaderStageDX11 stage;
        const auto* bytes = static_cast<const uint8_t*>(output->GetBufferPointer());
        stage.bytecode.assign(bytes, bytes + output->GetBufferSize());
        Reflect(stage, kind, signature);
        return stage;
    }
    catch (const std::exception& e)
    {
        throw Error(source.path.u8string() + " [" + profile + " / " + source.entry + "]: " + e.what());
    }
}

void ValidateStageLink(const std::vector<SignatureField>& outputs, const std::vector<SignatureField>& inputs)
{
    for (const auto& input : inputs)
    {
        const auto output = std::find_if(outputs.begin(), outputs.end(), [&](const SignatureField& field) {
            return _stricmp(field.name.c_str(), input.name.c_str()) == 0 && field.semanticIndex == input.semanticIndex;
        });
        if (output == outputs.end() || output->shaderRegister != input.shaderRegister ||
            output->type != input.type || output->mask != input.mask)
            throw Error("VS/PS signature mismatch at " + input.name + std::to_string(input.semanticIndex));
    }
}

void ValidateLayout(const ShaderAssetDX11& asset)
{
    ValidateIdentity(asset.id, asset.pass);
    const bool computeOnly = asset.pass == ComputePassDX11;
    const bool pixelOptional = asset.pass == ShadowCasterPassDX11;
    if (computeOnly)
    {
        if (asset.compute.bytecode.empty() || !asset.vertex.bytecode.empty() || !asset.pixel.bytecode.empty() ||
            !asset.materialDefaults.empty())
            throw Error("invalid Shader stages for Compute pass");
    }
    else if (asset.vertex.bytecode.empty() || (!pixelOptional && asset.pixel.bytecode.empty()) ||
        !asset.compute.bytecode.empty())
    {
        throw Error("invalid Shader stages for pass '" + asset.pass + "'");
    }
    std::map<std::pair<ShaderScopeDX11, std::string>, ShaderValueType> fields;
    std::map<std::string, ShaderResourceKindDX11> resources;
    const std::array<const ShaderStageDX11*, 3> stages{&asset.vertex, &asset.pixel, &asset.compute};
    for (const auto* stage : stages)
    {
        const bool isComputeStage = stage == &asset.compute;
        std::array<bool, 14> buffers{};
        std::array<bool, 128> srvs{};
        std::array<bool, 8> uavs{};
        std::array<bool, 16> samplers{};
        for (const auto& buffer : stage->buffers)
        {
            if (static_cast<unsigned>(buffer.scope) > static_cast<unsigned>(ShaderScopeDX11::Draw) ||
                buffer.slot >= buffers.size() || buffers[buffer.slot] ||
                !buffer.size || buffer.size % 16 || buffer.size > 65536)
                throw Error("invalid constant buffer layout");
            buffers[buffer.slot] = true;
            for (const auto& field : buffer.fields)
            {
                const uint32_t bytes = ShaderFloatCount(field.type) * sizeof(float);
                if (field.name.empty() || !bytes ||
                    field.offset % 4 || field.offset > buffer.size || bytes > buffer.size - field.offset)
                    throw Error("invalid layout for parameter '" + field.name + "'");
                const auto inserted = fields.emplace(std::make_pair(buffer.scope, field.name), field.type);
                if (inserted.first->second != field.type)
                    throw Error("incompatible stages for parameter '" + field.name + "'");
            }
        }
        for (const auto& resource : stage->resources)
        {
            if (resource.name.empty())
                throw Error("resource name is missing");
            const bool isSrv = resource.kind == ShaderResourceKindDX11::Texture ||
                resource.kind == ShaderResourceKindDX11::TextureCube ||
                (isComputeStage && (resource.kind == ShaderResourceKindDX11::StructuredBuffer ||
                    resource.kind == ShaderResourceKindDX11::ByteAddressBuffer));
            const bool isUav = isComputeStage && (resource.kind == ShaderResourceKindDX11::RWByteAddressBuffer ||
                resource.kind == ShaderResourceKindDX11::RWStructuredBuffer);
            if (isSrv && resource.slot < srvs.size() && !srvs[resource.slot])
                srvs[resource.slot] = true;
            else if (isUav && resource.slot < uavs.size() && !uavs[resource.slot])
                uavs[resource.slot] = true;
            else if (resource.kind == ShaderResourceKindDX11::Sampler && resource.slot < samplers.size() &&
                !samplers[resource.slot])
                samplers[resource.slot] = true;
            else
                throw Error("invalid slot for resource '" + resource.name + "'");
            const auto inserted = resources.emplace(resource.name, resource.kind);
            if (inserted.first->second != resource.kind)
                throw Error("incompatible stages for resource '" + resource.name + "'");
        }
    }
    for (const auto& item : asset.materialDefaults)
    {
        const auto it = fields.find({ShaderScopeDX11::Material, item.first});
        if (it == fields.end() || ShaderFloatCount(it->second) != item.second.size() ||
            !std::all_of(item.second.begin(), item.second.end(), [](float value) { return std::isfinite(value); }))
            throw Error("invalid default for material parameter '" + item.first + "'");
    }
}

json EncodeStage(const ShaderStageDX11& stage)
{
    json buffers = json::array(), resources = json::array();
    for (const auto& buffer : stage.buffers)
    {
        json fields = json::array();
        for (const auto& field : buffer.fields)
            fields.push_back({field.name, field.offset, ShaderFloatCount(field.type), field.rowMajor});
        buffers.push_back({static_cast<int>(buffer.scope), buffer.slot, buffer.size, std::move(fields)});
    }
    for (const auto& resource : stage.resources)
        resources.push_back({resource.name, static_cast<int>(resource.kind), resource.slot});
    return {{"buffers", std::move(buffers)}, {"resources", std::move(resources)}};
}

template<class T>
T ReadIndex(const json& value, uint32_t max)
{
    if (!value.is_number_unsigned() || value.get<uint64_t>() > max)
        throw Error("invalid number in Shader index");
    return static_cast<T>(value.get<uint32_t>());
}

ShaderStageDX11 DecodeStage(const json& meta, std::vector<uint8_t> bytecode)
{
    if (bytecode.empty())
        throw Error("empty Shader bytecode in pack");
    ShaderStageDX11 stage;
    stage.bytecode = std::move(bytecode);
    for (const auto& entry : meta.at("buffers"))
    {
        ShaderBufferDX11 buffer{ReadIndex<ShaderScopeDX11>(entry.at(0), 2),
            ReadIndex<uint32_t>(entry.at(1), 13), ReadIndex<uint32_t>(entry.at(2), 65536), {}};
        for (const auto& field : entry.at(3))
            buffer.fields.push_back({field.at(0), ReadIndex<uint32_t>(field.at(1), 65536),
                ConstantType(ReadIndex<uint32_t>(field.at(2), 16)), field.at(3)});
        stage.buffers.push_back(std::move(buffer));
    }
    for (const auto& entry : meta.at("resources"))
        stage.resources.push_back({entry.at(0), ReadIndex<ShaderResourceKindDX11>(entry.at(1),
            static_cast<uint32_t>(ShaderResourceKindDX11::RWStructuredBuffer)),
            ReadIndex<uint32_t>(entry.at(2), 127)});
    return stage;
}

} // namespace

struct ShaderAssetsDX11::Storage
{
    fs::path path;
    std::map<std::string, Manifest> manifest;
    json indexed;
    std::unique_ptr<PakReader> archive;
    std::map<std::string, std::shared_ptr<const ShaderAssetDX11>> loaded;
    UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS;

};

ShaderAssetsDX11::ShaderAssetsDX11() = default;
ShaderAssetsDX11::~ShaderAssetsDX11() = default;

bool ShaderAssetsDX11::OpenSources(const fs::path& root, std::string& error)
{
    return OpenSources(root, error, DX11ShaderDebugInfoEnabled(false));
}

bool ShaderAssetsDX11::OpenSources(const fs::path& root, std::string& error, bool debugInfo)
{
    try
    {
        auto next = std::make_unique<Storage>();
        next->path = fs::canonical(root);
        if (debugInfo)
            next->compileFlags |= D3DCOMPILE_DEBUG;
        for (const auto& entry : fs::recursive_directory_iterator(next->path))
        {
            if (!entry.is_regular_file() || entry.path().extension() != L".shader")
                continue;
            auto manifest = ReadManifest(InsideRoot(next->path, entry.path()));
            const auto id = manifest.id;
            if (!next->manifest.emplace(id, std::move(manifest)).second)
                throw Error("duplicate Shader ID '" + id + "': " + entry.path().u8string());
        }
        if (next->manifest.empty())
            throw Error("no .shader manifests under " + next->path.u8string());
        storage_ = std::move(next);
        return true;
    }
    catch (const std::exception& e)
    {
        error = root.u8string() + ": " + e.what();
        return false;
    }
}

bool ShaderAssetsDX11::OpenPack(const fs::path& path, std::string& error)
{
    try
    {
        auto next = std::make_unique<Storage>();
        next->path = path;
        next->archive = std::make_unique<PakReader>(path);
        auto index = json::parse(next->archive->Read(IndexName, MaxEntrySize));
        if (index.at("version") != PackVersion || index.at("backend") != "dx11")
            throw Error("unsupported Shader pack version or backend");
        next->indexed = std::move(index.at("shaders"));
        if (!next->indexed.is_object() || next->indexed.empty())
            throw Error("Shader pack index is empty or invalid");
        storage_ = std::move(next);
        return true;
    }
    catch (const std::exception& e)
    {
        error = path.u8string() + ": " + e.what();
        return false;
    }
}

bool ShaderAssetsDX11::Contains(const std::string& id) const
{
    return storage_ && (storage_->archive ? storage_->indexed.contains(id) : storage_->manifest.count(id) != 0);
}

std::shared_ptr<const ShaderAssetDX11> ShaderAssetsDX11::Load(const std::string& id, std::string& error)
{
    try
    {
        if (!storage_ || !ValidId(id))
            throw Error("invalid Shader ID or unopened asset source");
        const auto cached = storage_->loaded.find(id);
        if (cached != storage_->loaded.end())
            return cached->second;
        auto asset = std::make_shared<ShaderAssetDX11>();
        asset->id = id;
        if (storage_->archive)
        {
            if (!storage_->indexed.contains(id))
                throw Error("Shader not in pack index");
            const auto& meta = storage_->indexed.at(id);
            asset->pass = meta.at("pass");
            asset->materialDefaults = meta.at("defaults").get<decltype(asset->materialDefaults)>();
            if (asset->pass == ComputePassDX11)
            {
                asset->compute = DecodeStage(meta.at("compute"), storage_->archive->Read(id + ".cs.cso", MaxEntrySize));
            }
            else
            {
                asset->vertex = DecodeStage(meta.at("vertex"), storage_->archive->Read(id + ".vs.cso", MaxEntrySize));
                if (meta.contains("pixel"))
                    asset->pixel = DecodeStage(meta.at("pixel"), storage_->archive->Read(id + ".ps.cso", MaxEntrySize));
            }
        }
        else
        {
            const auto found = storage_->manifest.find(id);
            if (found == storage_->manifest.end())
                throw Error("Shader manifest not found");
            const auto& manifest = found->second;
            asset->pass = manifest.pass;
            asset->materialDefaults = manifest.defaults;
            std::vector<SignatureField> outputs, inputs;
            if (manifest.compute)
            {
                asset->compute = Compile(storage_->path, *manifest.compute, StageKind::Compute, outputs, storage_->compileFlags);
            }
            else
            {
                asset->vertex = Compile(storage_->path, *manifest.vertex, StageKind::Vertex, outputs, storage_->compileFlags);
                if (manifest.pixel)
                {
                    asset->pixel = Compile(storage_->path, *manifest.pixel, StageKind::Pixel, inputs, storage_->compileFlags);
                    ValidateStageLink(outputs, inputs);
                }
            }
        }
        ValidateLayout(*asset);
        storage_->loaded.emplace(id, asset);
        return asset;
    }
    catch (const std::exception& e)
    {
        error = (storage_ ? storage_->path.u8string() + ": " : "") + "Shader '" + id + "': " + e.what();
        return {};
    }
}

bool PublishShaderPackDX11(const fs::path& root, const fs::path& output, std::string& error)
{
    ShaderAssetsDX11 sources;
    if (!sources.OpenSources(root, error, false))
        return false;
    try
    {
        FileReplacement replacement(output);
        PakWriter archive(replacement.TemporaryPath());
        json shaders = json::object();
        for (const auto& item : sources.storage_->manifest)
        {
            const auto& id = item.first;
            const auto asset = sources.Load(id, error);
            if (!asset)
                throw Error(error);
            auto& metadata = shaders[id];
            if (asset->pass == ComputePassDX11)
            {
                archive.Write(id + ".cs.cso", asset->compute.bytecode.data(), asset->compute.bytecode.size());
                metadata = {{"pass", asset->pass}, {"defaults", asset->materialDefaults},
                    {"compute", EncodeStage(asset->compute)}};
            }
            else
            {
                archive.Write(id + ".vs.cso", asset->vertex.bytecode.data(), asset->vertex.bytecode.size());
                metadata = {{"pass", asset->pass}, {"defaults", asset->materialDefaults},
                    {"vertex", EncodeStage(asset->vertex)}};
                if (!asset->pixel.bytecode.empty())
                {
                    archive.Write(id + ".ps.cso", asset->pixel.bytecode.data(), asset->pixel.bytecode.size());
                    metadata["pixel"] = EncodeStage(asset->pixel);
                }
            }
        }
        const auto index = json{{"version", PackVersion}, {"backend", "dx11"}, {"shaders", std::move(shaders)}}.dump();
        archive.Write(IndexName, index.data(), index.size());
        archive.Finish();
        {
            ShaderAssetsDX11 check;
            if (!check.OpenPack(replacement.TemporaryPath(), error))
                throw Error(error);
            for (const auto& item : sources.storage_->manifest)
            {
                if (!check.Load(item.first, error))
                    throw Error(error);
            }
        }
        replacement.Commit();
        return true;
    }
    catch (const std::exception& e)
    {
        error = output.u8string() + ": " + e.what();
        return false;
    }
}
} // namespace Aurora
