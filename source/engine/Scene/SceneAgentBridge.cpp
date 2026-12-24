#include "Scene/SceneAgentBridge.h"
#include "Scene/SceneComponents.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <unordered_map>

namespace Aurora
{
namespace
{

using nlohmann::json;

std::string LowerExt(const std::filesystem::path& path)
{
    std::string ext = path.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

bool ParseNodeFlags(const json& v, SceneNodeFlags& out, std::string& error)
{
    if (!v.is_array())
    {
        error = "Expected flags array.";
        return false;
    }
    SceneNodeFlags flags = SceneNodeFlags::None;
    for (const auto& item : v)
    {
        if (!item.is_string())
        {
            error = "Expected string flag name.";
            return false;
        }
        const auto& s = item.get_ref<const std::string&>();
        if (s == "locked") flags |= SceneNodeFlags::Locked;
        else if (s == "transient") flags |= SceneNodeFlags::Transient;
        else
        {
            error = "Unknown node flag: " + s;
            return false;
        }
    }
    out = flags;
    return true;
}

} // namespace

SceneAgentBridge::SceneAgentBridge(Scene& scene, SceneAgentHooks hooks)
    : scene_(scene), hooks_(std::move(hooks))
{
    if (hooks_.onSceneRestored)
        scene_.SetOnRestoredCallback(hooks_.onSceneRestored);
}

SceneAgentBridge::~SceneAgentBridge()
{
    Detach();
}

void SceneAgentBridge::PushUndoSnapshot(const json& snapshot)
{
    undoStack_.push_back(snapshot);
    while (undoStack_.size() > MaxHistoryDepth)
        undoStack_.pop_front();
    redoStack_.clear();
}

void SceneAgentBridge::NotifyMutated(std::string_view reason)
{
    if (server_)
        server_->BumpRevision(reason);
    if (hooks_.onSceneMutated)
        hooks_.onSceneMutated(reason);
}

bool SceneAgentBridge::Undo(std::string& error)
{
    if (undoStack_.empty())
    {
        error = "Undo stack is empty.";
        return false;
    }
    const json current = scene_.Serialize(AgentDetailLevel::Full);
    const json previous = std::move(undoStack_.back());
    undoStack_.pop_back();
    if (!scene_.Deserialize(previous, error))
        return false;
    redoStack_.push_back(current);
    NotifyMutated("scene.undo");
    return true;
}

bool SceneAgentBridge::Redo(std::string& error)
{
    if (redoStack_.empty())
    {
        error = "Redo stack is empty.";
        return false;
    }
    const json current = scene_.Serialize(AgentDetailLevel::Full);
    const json next = std::move(redoStack_.back());
    redoStack_.pop_back();
    if (!scene_.Deserialize(next, error))
        return false;
    undoStack_.push_back(current);
    NotifyMutated("scene.redo");
    return true;
}

bool SceneAgentBridge::ApplyTransformPatch(SceneNode& node, const json& txJson, bool dryRun, std::string& error)
{
    if (!txJson.is_object())
    {
        error = "transform must be a JSON object.";
        return false;
    }

    const std::string space = txJson.value("space", std::string("local"));
    if (space != "local" && space != "world")
    {
        error = "transform.space must be 'local' or 'world'.";
        return false;
    }

    const bool hasPos = txJson.contains("position");
    const bool hasEuler = txJson.contains("rotation_euler_deg");
    const bool hasQuat = txJson.contains("rotation_quat");
    const bool hasScale = txJson.contains("scale");
    const bool hasLookAt = txJson.contains("look_at");

    for (auto it = txJson.begin(); it != txJson.end(); ++it)
    {
        const std::string& k = it.key();
        if (k != "space" && k != "position" && k != "rotation_euler_deg" &&
            k != "rotation_quat" && k != "scale" && k != "look_at")
        {
            error = "Unknown transform field: " + k;
            return false;
        }
    }

    Vector3f pos, euler, scale, lookAtTarget;
    Quaternionf quat;
    if (hasPos && !ReflectionDetail::ParseVec3(txJson["position"], pos, std::nullopt, std::nullopt, error))
        return false;
    if (hasEuler && !ReflectionDetail::ParseVec3(txJson["rotation_euler_deg"], euler, std::nullopt, std::nullopt, error))
        return false;
    if (hasQuat && !ReflectionDetail::ParseQuat(txJson["rotation_quat"], quat, error))
        return false;
    if (hasScale && !ReflectionDetail::ParseVec3(txJson["scale"], scale, 1e-4, 1e5, error))
        return false;
    if (hasLookAt && !ReflectionDetail::ParseVec3(txJson["look_at"], lookAtTarget, std::nullopt, std::nullopt, error))
        return false;

    if (dryRun)
        return true;

    if (space == "world")
    {
        if (hasPos)
            node.SetWorldPosition(pos);
        if (hasEuler)
        {
            Transform t;
            t.SetEulerDegrees(euler);
            node.SetWorldRotation(t.GetRotation());
        }
        if (hasQuat)
            node.SetWorldRotation(quat);
        if (hasScale)
            node.SetLocalScale(scale);
        if (hasLookAt)
            node.LookAt(lookAtTarget, Vector3f::UNIT_Z);
    }
    else
    {
        Transform local = node.LocalTransform();
        if (hasPos)
            local.SetTranslation(pos);
        if (hasEuler)
            local.SetEulerDegrees(euler);
        if (hasQuat)
            local.SetRotation(quat);
        if (hasScale)
            local.SetScale(scale);
        node.SetLocalTransform(local);
        if (hasLookAt)
            node.LookAt(lookAtTarget, Vector3f::UNIT_Z);
    }
    if (auto* cam = node.GetComponent<CameraComponent>())
    {
        if (hasLookAt)
        {
            cam->orbitTarget_ = cam->orbitGoalTarget_ = lookAtTarget;
            cam->SyncRigFromNode();
        }
        else if (hasPos || hasEuler || hasQuat)
        {
            cam->orbitTarget_ = cam->orbitGoalTarget_ =
                node.WorldPosition() + node.WorldForward() * cam->orbitDistance_;
            cam->SyncRigFromNode();
        }
    }
    return true;
}

bool SceneAgentBridge::ApplyComponentsPatch(SceneNode& node, const json& compsJson,
    bool createMissing, bool dryRun, std::string& error)
{
    if (!compsJson.is_object())
    {
        error = "components must be a JSON object mapping type name -> patch object.";
        return false;
    }

    // Validate all patches first.
    for (auto it = compsJson.begin(); it != compsJson.end(); ++it)
    {
        if (!it.value().is_object())
        {
            error = "Component patch for '" + it.key() + "' must be an object.";
            return false;
        }
        const SceneComponent* existing = node.GetComponentByType(it.key());
        if (!existing)
        {
            if (!createMissing)
            {
                error = "Component '" + it.key() + "' is not attached to node '" + node.Path() + "'.";
                return false;
            }
            const TypeDesc* desc = SceneComponentRegistry::Get().FindTypeDesc(it.key());
            if (!desc)
            {
                error = "Unknown component type '" + it.key() + "'.";
                return false;
            }
            PatchOptions opt;
            opt.dryRun = true;
            opt.rejectUnknownFields = true;
            opt.allowReadOnly = false;
            // Validate against a temporary component instance.
            auto temp = SceneComponentRegistry::Get().Create(it.key());
            if (!temp || !ApplyPatchJson(temp.get(), *desc, it.value(), opt, error))
                return false;
        }
        else
        {
            if (!const_cast<SceneComponent*>(existing)->ApplyPatch(it.value(), true, error))
                return false;
        }
    }

    if (dryRun)
        return true;

    for (auto it = compsJson.begin(); it != compsJson.end(); ++it)
    {
        SceneComponent* comp = node.GetComponentByType(it.key());
        if (!comp)
        {
            comp = node.AddComponentByType(it.key(), error);
            if (!comp)
                return false;
        }
        if (!comp->ApplyPatch(it.value(), false, error))
            return false;
    }
    return true;
}

SceneNode* SceneAgentBridge::ResolveNodeOrRef(const json& token,
    const std::unordered_map<std::string, NodeId>& refs, std::string& error)
{
    if (token.is_string())
    {
        const std::string& s = token.get_ref<const std::string&>();
        if (!s.empty() && s.front() == '$')
        {
            const auto it = refs.find(s.substr(1));
            if (it == refs.end())
            {
                error = "Unknown batch node reference: " + s;
                return nullptr;
            }
            SceneNode* found = scene_.FindById(it->second);
            if (!found)
                error = "Referenced node no longer exists: " + s;
            return found;
        }
    }
    return scene_.ResolveNode(token, error);
}

bool SceneAgentBridge::ExecuteBatchOp(const json& op, std::unordered_map<std::string, NodeId>& refs,
    json& outOpResult, std::string& error)
{
    if (!op.is_object() || !op.contains("op") || !op["op"].is_string())
    {
        error = "Batch op must be an object with string field 'op'.";
        return false;
    }
    const std::string& kind = op["op"].get_ref<const std::string&>();

    if (kind == "create_node")
    {
        SceneNode* parent = &scene_.Root();
        if (op.contains("parent") && !op["parent"].is_null())
        {
            parent = ResolveNodeOrRef(op["parent"], refs, error);
            if (!parent)
                return false;
        }
        const std::string name = op.value("name", std::string("Node"));
        SceneNodeFlags flags = SceneNodeFlags::None;
        if (op.contains("flags") && !ParseNodeFlags(op["flags"], flags, error))
            return false;

        SceneNode& node = scene_.CreateNode(name, parent, flags);
        if (op.contains("active") && op["active"].is_boolean())
            node.SetActive(op["active"].get<bool>());
        if (op.contains("tags"))
        {
            std::vector<std::string> tags;
            if (!ReflectionDetail::ParseStringList(op["tags"], tags, error))
                return false;
            node.SetTags(std::move(tags));
        }
        if (op.contains("transform") && !ApplyTransformPatch(node, op["transform"], false, error))
            return false;
        if (op.contains("components") && !ApplyComponentsPatch(node, op["components"], true, false, error))
            return false;
        if (const auto it = op.find("ref"); it != op.end() && it->is_string())
            refs[it->get<std::string>()] = node.Id();
        outOpResult = json{{"op", kind}, {"id", node.Id()}, {"path", node.Path()}};
        return true;
    }
    if (kind == "spawn_primitive")
    {
        SceneNode* parent = &scene_.Root();
        if (op.contains("parent") && !op["parent"].is_null())
        {
            parent = ResolveNodeOrRef(op["parent"], refs, error);
            if (!parent)
                return false;
        }
        const std::string primName = op.value("primitive", std::string("box"));
        std::int64_t primVal = 0;
        if (!GetPrimitiveKindEnum().ValueOf(primName, primVal))
        {
            error = "Unknown primitive kind: " + primName;
            return false;
        }
        const std::string name = op.value("name", primName);
        SceneNode& node = scene_.CreateNode(name, parent);
        auto& model = node.AddComponent<ModelComponent>();
        model.source_ = ModelSource::Primitive;
        model.primitiveKind_ = static_cast<PrimitiveKind>(primVal);
        model.overrideMaterial_ = true;
        if (op.contains("size") && !ReflectionDetail::ParseVec3(op["size"], model.primitiveSize_, 0.001, 10000.0, error))
            return false;
        if (op.contains("segments"))
        {
            std::uint64_t seg = 24;
            if (!ReflectionDetail::ParseUInt64(op["segments"], seg, 3.0, 128.0, error))
                return false;
            model.primitiveSegments_ = static_cast<unsigned>(seg);
        }
        if (op.contains("base_color") && !ReflectionDetail::ParseVec4(op["base_color"], model.baseColor_, 0.0, 1.0, error))
            return false;
        if (op.contains("metallic"))
        {
            double m = 0.0;
            if (!ReflectionDetail::ParseDouble(op["metallic"], m, 0.0, 1.0, error))
                return false;
            model.metallic_ = static_cast<float>(m);
        }
        if (op.contains("roughness"))
        {
            double r = 0.5;
            if (!ReflectionDetail::ParseDouble(op["roughness"], r, 0.04, 1.0, error))
                return false;
            model.roughness_ = static_cast<float>(r);
        }
        if (op.contains("emissive") && !ReflectionDetail::ParseVec3(op["emissive"], model.emissive_, 0.0, std::nullopt, error))
            return false;
        model.MarkGeometryDirty();

        Transform local = node.LocalTransform();
        if (op.contains("position"))
        {
            Vector3f p;
            if (!ReflectionDetail::ParseVec3(op["position"], p, std::nullopt, std::nullopt, error))
                return false;
            local.SetTranslation(p);
        }
        if (op.contains("rotation_euler_deg"))
        {
            Vector3f e;
            if (!ReflectionDetail::ParseVec3(op["rotation_euler_deg"], e, std::nullopt, std::nullopt, error))
                return false;
            local.SetEulerDegrees(e);
        }
        if (op.contains("scale"))
        {
            Vector3f s;
            if (!ReflectionDetail::ParseVec3(op["scale"], s, 1e-4, 1e5, error))
                return false;
            local.SetScale(s);
        }
        node.SetLocalTransform(local);

        if (const auto it = op.find("ref"); it != op.end() && it->is_string())
            refs[it->get<std::string>()] = node.Id();
        outOpResult = json{{"op", kind}, {"id", node.Id()}, {"path", node.Path()}};
        return true;
    }
    if (kind == "delete_node")
    {
        if (!op.contains("node"))
        {
            error = "delete_node requires 'node'.";
            return false;
        }
        SceneNode* node = ResolveNodeOrRef(op["node"], refs, error);
        if (!node)
            return false;
        const NodeId id = node->Id();
        if (!scene_.DeleteNode(id, op.value("force", false), error))
            return false;
        outOpResult = json{{"op", kind}, {"id", id}};
        return true;
    }
    if (kind == "reparent_node" || kind == "reparent")
    {
        if (!op.contains("node") || !op.contains("parent"))
        {
            error = "reparent_node requires 'node' and 'parent'.";
            return false;
        }
        SceneNode* node = ResolveNodeOrRef(op["node"], refs, error);
        SceneNode* parent = node ? ResolveNodeOrRef(op["parent"], refs, error) : nullptr;
        if (!node || !parent)
            return false;
        if (!scene_.ReparentNode(node->Id(), parent->Id(), op.value("keep_world_transform", true), error))
            return false;
        outOpResult = json{{"op", kind}, {"id", node->Id()}, {"path", node->Path()}};
        return true;
    }
    if (kind == "add_component")
    {
        if (!op.contains("node") || !op.contains("type") || !op["type"].is_string())
        {
            error = "add_component requires 'node' and string 'type'.";
            return false;
        }
        SceneNode* node = ResolveNodeOrRef(op["node"], refs, error);
        if (!node)
            return false;
        SceneComponent* comp = node->AddComponentByType(op["type"].get_ref<const std::string&>(), error);
        if (!comp)
            return false;
        if (op.contains("props") && !comp->ApplyPatch(op["props"], false, error))
            return false;
        outOpResult = json{{"op", kind}, {"id", node->Id()}, {"type", std::string(comp->TypeName())}};
        return true;
    }
    if (kind == "remove_component")
    {
        if (!op.contains("node") || !op.contains("type") || !op["type"].is_string())
        {
            error = "remove_component requires 'node' and string 'type'.";
            return false;
        }
        SceneNode* node = ResolveNodeOrRef(op["node"], refs, error);
        if (!node)
            return false;
        if (!node->RemoveComponentByType(op["type"].get_ref<const std::string&>()))
        {
            error = "Component not found on node.";
            return false;
        }
        outOpResult = json{{"op", kind}, {"id", node->Id()}};
        return true;
    }
    if (kind == "set")
    {
        if (!op.contains("node"))
        {
            error = "set requires 'node'.";
            return false;
        }
        SceneNode* node = ResolveNodeOrRef(op["node"], refs, error);
        if (!node)
            return false;
        if (const auto it = op.find("name"); it != op.end())
        {
            if (!it->is_string())
            {
                error = "name must be a string.";
                return false;
            }
            node->SetName(it->get<std::string>());
        }
        if (const auto it = op.find("active"); it != op.end())
        {
            if (!it->is_boolean())
            {
                error = "active must be a boolean.";
                return false;
            }
            node->SetActive(it->get<bool>());
        }
        if (const auto it = op.find("tags"); it != op.end())
        {
            std::vector<std::string> tags;
            if (!ReflectionDetail::ParseStringList(*it, tags, error))
                return false;
            node->SetTags(std::move(tags));
        }
        if (const auto it = op.find("transform"); it != op.end())
        {
            if (!ApplyTransformPatch(*node, *it, false, error))
                return false;
        }
        if (const auto it = op.find("components"); it != op.end())
        {
            if (!ApplyComponentsPatch(*node, *it, false, false, error))
                return false;
        }
        outOpResult = json{{"op", kind}, {"id", node->Id()}, {"path", node->Path()}};
        return true;
    }
    if (kind == "load_model")
    {
        if (!op.contains("path") || !op["path"].is_string())
        {
            error = "load_model requires string 'path'.";
            return false;
        }
        const std::string pathStr = op["path"].get<std::string>();
        const std::filesystem::path path = std::filesystem::absolute(std::filesystem::u8path(pathStr));
        SceneNode* node = nullptr;
        if (op.contains("node"))
        {
            node = ResolveNodeOrRef(op["node"], refs, error);
            if (!node)
                return false;
        }
        else
        {
            SceneNode* parent = &scene_.Root();
            if (op.contains("parent") && !op["parent"].is_null())
            {
                parent = ResolveNodeOrRef(op["parent"], refs, error);
                if (!parent)
                    return false;
            }
            node = &scene_.CreateNode(op.value("name", path.stem().u8string()), parent);
        }
        const std::string ext = LowerExt(path);
        if (ext != ".gltf" && ext != ".glb" && hooks_.onLoadCustomModel)
        {
            if (!hooks_.onLoadCustomModel(*node, path, error))
                return false;
        }
        else
        {
            auto& model = node->AddComponent<ModelComponent>();
            model.source_ = ModelSource::GltfStatic;
            model.assetPath_ = path.u8string();
            model.MarkGeometryDirty();
        }
        if (const auto it = op.find("ref"); it != op.end() && it->is_string())
            refs[it->get<std::string>()] = node->Id();
        outOpResult = json{{"op", kind}, {"id", node->Id()}, {"path", node->Path()}};
        return true;
    }

    error = "Unsupported batch op: " + kind;
    return false;
}

json SceneAgentBridge::BuildInspectValue(AgentDetailLevel detail) const
{
    json byName = json::object();
    std::string primaryCamPath;
    scene_.VisitPreOrder([&](const SceneNode& node) {
        if (node.Id() == scene_.Root().Id())
            return;
        if (const auto* cam = node.GetComponent<CameraComponent>(); cam && cam->isPrimary_ && primaryCamPath.empty())
            primaryCamPath = node.Path();

        const Vector3f wp = node.WorldPosition();
        json comps = json::object();
        for (const auto& c : node.Components())
        {
            if (c)
                comps[std::string(c->TypeName())] = c->Serialize(detail);
        }
        byName[node.Name()] = json{
            {"id", node.Id()},
            {"path", node.Path()},
            {"active", node.IsActive()},
            {"world_position", json::array({wp.x, wp.y, wp.z})},
            {"components", std::move(comps)},
        };
    });

    return json{
        {"revision", scene_.Revision()},
        {"node_count", scene_.NodeCount()},
        {"primary_camera", primaryCamPath.empty() ? json(nullptr) : json(primaryCamPath)},
        {"undo_depth", undoStack_.size()},
        {"redo_depth", redoStack_.size()},
        {"by_name", std::move(byName)},
    };
}

void SceneAgentBridge::Attach(AgentServer& server)
{
    Detach();
    server_ = &server;

    auto registerCmd = [&](AgentCommandSpec spec, AgentCommandHandler handler) {
        registeredCommands_.push_back(spec.name);
        server.RegisterCommand(std::move(spec), std::move(handler));
    };

    registerCmd(
        AgentCommandSpec{"scene.schema", "scene", "Return JSON schemas for registered scene components.",
            json{{"type", "object"}, {"properties", json{{"component", json{{"type", "string"}}}}}},
            AgentPermission::ReadOnly, true},
        [](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            const std::string filter = params.value("component", std::string{});
            json schemas = SceneComponentRegistry::Get().DescribeAllSchemas(filter);
            if (!filter.empty() && schemas.empty())
                return AgentResponse::Fail("not_found", "Unknown component type: " + filter);
            return AgentResponse::Ok(json{{"components", std::move(schemas)}}, ctx.detail);
        });

    registerCmd(
        AgentCommandSpec{"scene.tree", "scene", "Return scene hierarchy tree (summary omits transforms/props).",
            json{{"type", "object"}, {"properties", json{
                {"root", json{}},
                {"max_depth", json{{"type", "integer"}}},
            }}},
            AgentPermission::ReadOnly, true},
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            const SceneNode* root = &scene_.Root();
            if (params.contains("root") && !params["root"].is_null())
            {
                std::string err;
                root = scene_.ResolveNode(params["root"], err);
                if (!root)
                    return AgentResponse::Fail("node_not_found", err);
            }
            const int maxDepth = params.value("max_depth", -1);
            const bool truncated = (ctx.detail == AgentDetailLevel::Summary);
            std::vector<std::string> omitted;
            if (truncated)
                omitted = {"nodes.transform", "nodes.component_fields"};
            return AgentResponse::Ok(json{
                {"revision", scene_.Revision()},
                {"node_count", scene_.NodeCount()},
                {"root", root->SerializeNode(ctx.detail, true, maxDepth)},
            }, ctx.detail, truncated, std::move(omitted));
        });

    registerCmd(
        AgentCommandSpec{"scene.query", "scene", "Query scene nodes by name, path prefix, tags, components, or limit.",
            json{{"type", "object"}, {"properties", json{
                {"name", json{{"type", "string"}}},
                {"path_prefix", json{{"type", "string"}}},
                {"tag", json{{"type", "string"}}},
                {"components", json{{"type", "array"}}},
                {"active_only", json{{"type", "boolean"}}},
                {"limit", json{{"type", "integer"}}},
            }}},
            AgentPermission::ReadOnly, true},
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            SceneQueryFilter filter;
            filter.namePattern = params.value("name", std::string{});
            filter.pathPrefix = params.value("path_prefix", std::string{});
            filter.activeOnly = params.value("active_only", false);
            if (const auto it = params.find("tag"); it != params.end() && it->is_string())
                filter.requiredTags.push_back(it->get<std::string>());
            if (const auto it = params.find("components"); it != params.end())
            {
                std::string err;
                if (!ReflectionDetail::ParseStringList(*it, filter.requiredComponents, err))
                    return AgentResponse::Fail("invalid_params", err);
            }
            const std::size_t reqLimit = params.value("limit", std::size_t{0});
            filter.limit = reqLimit;
            const auto matches = scene_.QueryNodes(filter);
            json nodes = json::array();
            for (const SceneNode* n : matches)
                nodes.push_back(n->SerializeNode(ctx.detail, false));
            return AgentResponse::Ok(json{
                {"count", nodes.size()},
                {"nodes", std::move(nodes)},
            }, ctx.detail);
        });

    registerCmd(
        AgentCommandSpec{"scene.get_node", "scene", "Inspect a single scene node by id or path.",
            json{{"type", "object"}, {"required", json::array({"node"})}, {"properties", json{{"node", json{}}}}},
            AgentPermission::ReadOnly, true},
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            if (!params.contains("node"))
                return AgentResponse::Fail("invalid_params", "Expected 'node' (id or path).");
            std::string err;
            const SceneNode* node = scene_.ResolveNode(params["node"], err);
            if (!node)
                return AgentResponse::Fail("node_not_found", err);
            return AgentResponse::Ok(node->SerializeNode(ctx.detail, false), ctx.detail);
        });

    registerCmd(
        AgentCommandSpec{"scene.create_node", "scene", "Create a node with optional transform and components.",
            json{{"type", "object"}, {"properties", json{
                {"name", json{{"type", "string"}}},
                {"parent", json{}},
                {"active", json{{"type", "boolean"}}},
                {"tags", json{{"type", "array"}}},
                {"transform", json{{"type", "object"}}},
                {"components", json{{"type", "object"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            json op = params;
            op["op"] = "create_node";
            std::unordered_map<std::string, NodeId> refs;
            json opRes;
            std::string err;
            if (!ExecuteBatchOp(op, refs, opRes, err))
            {
                std::string rbErr;
                scene_.Deserialize(before, rbErr);
                return AgentResponse::Fail("scene_edit_failed", err);
            }
            PushUndoSnapshot(before);
            NotifyMutated("scene.create_node");
            const SceneNode* node = scene_.FindById(opRes["id"].get<NodeId>());
            return AgentResponse::Ok(node ? node->SerializeNode(AgentDetailLevel::Full, false) : opRes,
                AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.delete_node", "scene", "Delete a node and its descendants.",
            json{{"type", "object"}, {"required", json::array({"node"})}, {"properties", json{
                {"node", json{}},
                {"force", json{{"type", "boolean"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("node"))
                return AgentResponse::Fail("invalid_params", "Expected 'node'.");
            std::string err;
            SceneNode* node = scene_.ResolveNode(params["node"], err);
            if (!node)
                return AgentResponse::Fail("node_not_found", err);
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            const NodeId id = node->Id();
            if (!scene_.DeleteNode(id, params.value("force", false), err))
                return AgentResponse::Fail("scene_edit_failed", err);
            PushUndoSnapshot(before);
            NotifyMutated("scene.delete_node");
            return AgentResponse::Ok(json{{"deleted_id", id}, {"node_count", scene_.NodeCount()}});
        });

    registerCmd(
        AgentCommandSpec{"scene.duplicate_node", "scene", "Deep-copy a node subtree.",
            json{{"type", "object"}, {"required", json::array({"node"})}, {"properties", json{
                {"node", json{}},
                {"parent", json{}},
                {"name", json{{"type", "string"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            SceneNode* src = params.contains("node") ? scene_.ResolveNode(params["node"], err) : nullptr;
            if (!src)
                return AgentResponse::Fail("node_not_found", err.empty() ? "Expected 'node'." : err);
            SceneNode* parent = nullptr;
            if (params.contains("parent") && !params["parent"].is_null())
            {
                parent = scene_.ResolveNode(params["parent"], err);
                if (!parent)
                    return AgentResponse::Fail("node_not_found", err);
            }
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            SceneNode* copy = scene_.DuplicateNode(src->Id(), parent, err);
            if (!copy)
                return AgentResponse::Fail("scene_edit_failed", err);
            if (const auto it = params.find("name"); it != params.end() && it->is_string())
                copy->SetName(it->get<std::string>());
            PushUndoSnapshot(before);
            NotifyMutated("scene.duplicate_node");
            return AgentResponse::Ok(copy->SerializeNode(AgentDetailLevel::Full, false), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.reparent_node", "scene", "Move a node under another parent.",
            json{{"type", "object"}, {"required", json::array({"node", "parent"})}, {"properties", json{
                {"node", json{}},
                {"parent", json{}},
                {"keep_world_transform", json{{"type", "boolean"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            SceneNode* node = params.contains("node") ? scene_.ResolveNode(params["node"], err) : nullptr;
            SceneNode* parent = (node && params.contains("parent")) ? scene_.ResolveNode(params["parent"], err) : nullptr;
            if (!node || !parent)
                return AgentResponse::Fail("node_not_found", err.empty() ? "Expected 'node' and 'parent'." : err);
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            if (!scene_.ReparentNode(node->Id(), parent->Id(), params.value("keep_world_transform", true), err))
                return AgentResponse::Fail("scene_edit_failed", err);
            PushUndoSnapshot(before);
            NotifyMutated("scene.reparent_node");
            return AgentResponse::Ok(node->SerializeNode(AgentDetailLevel::Full, false), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.add_component", "scene", "Attach a component to a node with optional initial props.",
            json{{"type", "object"}, {"required", json::array({"node", "type"})}, {"properties", json{
                {"node", json{}},
                {"type", json{{"type", "string"}}},
                {"props", json{{"type", "object"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            SceneNode* node = params.contains("node") ? scene_.ResolveNode(params["node"], err) : nullptr;
            if (!node || !params.contains("type") || !params["type"].is_string())
                return AgentResponse::Fail("invalid_params", err.empty() ? "Expected 'node' and string 'type'." : err);
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            SceneComponent* comp = node->AddComponentByType(params["type"].get_ref<const std::string&>(), err);
            if (!comp)
                return AgentResponse::Fail("unknown_component", err);
            if (params.contains("props") && !comp->ApplyPatch(params["props"], false, err))
            {
                std::string rbErr;
                scene_.Deserialize(before, rbErr);
                return AgentResponse::Fail("invalid_patch", err);
            }
            PushUndoSnapshot(before);
            NotifyMutated("scene.add_component");
            return AgentResponse::Ok(node->SerializeNode(AgentDetailLevel::Full, false), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.remove_component", "scene", "Remove a component from a node.",
            json{{"type", "object"}, {"required", json::array({"node", "type"})}, {"properties", json{
                {"node", json{}},
                {"type", json{{"type", "string"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            SceneNode* node = params.contains("node") ? scene_.ResolveNode(params["node"], err) : nullptr;
            if (!node || !params.contains("type") || !params["type"].is_string())
                return AgentResponse::Fail("invalid_params", err.empty() ? "Expected 'node' and string 'type'." : err);
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            if (!node->RemoveComponentByType(params["type"].get_ref<const std::string&>()))
                return AgentResponse::Fail("component_not_found", "Component not attached to node.");
            PushUndoSnapshot(before);
            NotifyMutated("scene.remove_component");
            return AgentResponse::Ok(node->SerializeNode(AgentDetailLevel::Full, false), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.set", "scene", "Patch a node's metadata, local/world transform, and component fields.",
            json{{"type", "object"}, {"required", json::array({"node"})}, {"properties", json{
                {"node", json{}},
                {"name", json{{"type", "string"}}},
                {"active", json{{"type", "boolean"}}},
                {"tags", json{{"type", "array"}}},
                {"transform", json{{"type", "object"}}},
                {"components", json{{"type", "object"}}},
                {"dry_run", json{{"type", "boolean"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("node"))
                return AgentResponse::Fail("invalid_params", "Expected 'node'.");
            std::string err;
            SceneNode* node = scene_.ResolveNode(params["node"], err);
            if (!node)
                return AgentResponse::Fail("node_not_found", err);
            const bool dryRun = params.value("dry_run", false);

            // Validate before mutating.
            if (params.contains("name") && !params["name"].is_string())
                return AgentResponse::Fail("invalid_params", "name must be a string.");
            if (params.contains("active") && !params["active"].is_boolean())
                return AgentResponse::Fail("invalid_params", "active must be a boolean.");
            std::vector<std::string> parsedTags;
            if (params.contains("tags") && !ReflectionDetail::ParseStringList(params["tags"], parsedTags, err))
                return AgentResponse::Fail("invalid_params", err);
            if (params.contains("transform") && !ApplyTransformPatch(*node, params["transform"], true, err))
                return AgentResponse::Fail("invalid_transform", err);
            if (params.contains("components") && !ApplyComponentsPatch(*node, params["components"], false, true, err))
                return AgentResponse::Fail("invalid_patch", err);
            if (dryRun)
                return AgentResponse::Ok(json{{"valid", true}, {"dry_run", true}, {"node", node->Path()}});

            const json before = scene_.Serialize(AgentDetailLevel::Full);
            if (params.contains("name"))
                node->SetName(params["name"].get<std::string>());
            if (params.contains("active"))
                node->SetActive(params["active"].get<bool>());
            if (params.contains("tags"))
                node->SetTags(std::move(parsedTags));
            if (params.contains("transform") && !ApplyTransformPatch(*node, params["transform"], false, err))
            {
                std::string rbErr;
                scene_.Deserialize(before, rbErr);
                return AgentResponse::Fail("invalid_transform", err);
            }
            if (params.contains("components") && !ApplyComponentsPatch(*node, params["components"], false, false, err))
            {
                std::string rbErr;
                scene_.Deserialize(before, rbErr);
                return AgentResponse::Fail("invalid_patch", err);
            }
            PushUndoSnapshot(before);
            NotifyMutated("scene.set");
            return AgentResponse::Ok(node->SerializeNode(AgentDetailLevel::Full, false), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.invoke", "scene", "Invoke a reflected Action on a node's component.",
            json{{"type", "object"}, {"required", json::array({"node", "component", "action"})}, {"properties", json{
                {"node", json{}},
                {"component", json{{"type", "string"}}},
                {"action", json{{"type", "string"}}},
                {"args", json{{"type", "object"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            SceneNode* node = params.contains("node") ? scene_.ResolveNode(params["node"], err) : nullptr;
            if (!node)
                return AgentResponse::Fail("node_not_found", err.empty() ? "Expected 'node'." : err);
            const std::string compName = params.value("component", std::string{});
            const std::string actionName = params.value("action", std::string{});
            SceneComponent* comp = node->GetComponentByType(compName);
            if (!comp)
                return AgentResponse::Fail("component_not_found", "Component '" + compName + "' not found on " + node->Path());
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            bool ok = false;
            const json args = params.contains("args") ? params["args"] : json::object();
            json res = comp->InvokeAction(actionName, args, ok, err);
            if (!ok)
            {
                std::string rbErr;
                scene_.Deserialize(before, rbErr);
                return AgentResponse::Fail("action_failed", err);
            }
            PushUndoSnapshot(before);
            NotifyMutated("scene.invoke:" + compName + "." + actionName);
            return AgentResponse::Ok(json{
                {"node", node->Path()},
                {"component", compName},
                {"action", actionName},
                {"result", std::move(res)},
            });
        });

    registerCmd(
        AgentCommandSpec{"scene.batch", "scene", "Execute multiple scene operations atomically with $ref support and rollback.",
            json{{"type", "object"}, {"required", json::array({"ops"})}, {"properties", json{
                {"ops", json{{"type", "array"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("ops") || !params["ops"].is_array())
                return AgentResponse::Fail("invalid_params", "Expected array 'ops'.");
            const json& ops = params["ops"];
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            std::unordered_map<std::string, NodeId> refs;
            json results = json::array();
            for (std::size_t i = 0; i < ops.size(); ++i)
            {
                json opRes;
                std::string err;
                if (!ExecuteBatchOp(ops[i], refs, opRes, err))
                {
                    std::string rbErr;
                    scene_.Deserialize(before, rbErr);
                    return AgentResponse::Fail("batch_failed", err,
                        "All operations in this batch were rolled back.",
                        json{{"failed_index", i}});
                }
                results.push_back(std::move(opRes));
            }
            PushUndoSnapshot(before);
            NotifyMutated("scene.batch");
            return AgentResponse::Ok(json{
                {"applied_count", results.size()},
                {"results", std::move(results)},
                {"revision", scene_.Revision()},
            });
        });

    registerCmd(
        AgentCommandSpec{"scene.spawn_primitive", "scene", "Convenience command to spawn a procedural primitive node.",
            json{{"type", "object"}, {"properties", json{
                {"name", json{{"type", "string"}}},
                {"parent", json{}},
                {"primitive", json{{"type", "string"}, {"enum", json::array({"box", "sphere", "plane", "cylinder", "cone"})}}},
                {"size", json{{"type", "array"}}},
                {"segments", json{{"type", "integer"}}},
                {"position", json{{"type", "array"}}},
                {"rotation_euler_deg", json{{"type", "array"}}},
                {"scale", json{{"type", "array"}}},
                {"base_color", json{{"type", "array"}}},
                {"metallic", json{{"type", "number"}}},
                {"roughness", json{{"type", "number"}}},
                {"emissive", json{{"type", "array"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            json op = params;
            op["op"] = "spawn_primitive";
            std::unordered_map<std::string, NodeId> refs;
            json opRes;
            std::string err;
            if (!ExecuteBatchOp(op, refs, opRes, err))
            {
                std::string rbErr;
                scene_.Deserialize(before, rbErr);
                return AgentResponse::Fail("spawn_failed", err);
            }
            PushUndoSnapshot(before);
            NotifyMutated("scene.spawn_primitive");
            const SceneNode* node = scene_.FindById(opRes["id"].get<NodeId>());
            return AgentResponse::Ok(node ? node->SerializeNode(AgentDetailLevel::Full, false) : opRes,
                AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.load_model", "scene", "Load a glTF/GLB (or host-supported FBX) model into a node.",
            json{{"type", "object"}, {"required", json::array({"path"})}, {"properties", json{
                {"path", json{{"type", "string"}}},
                {"node", json{}},
                {"name", json{{"type", "string"}}},
                {"parent", json{}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            json op = params;
            op["op"] = "load_model";
            std::unordered_map<std::string, NodeId> refs;
            json opRes;
            std::string err;
            if (!ExecuteBatchOp(op, refs, opRes, err))
            {
                std::string rbErr;
                scene_.Deserialize(before, rbErr);
                return AgentResponse::Fail("model_load_failed", err);
            }
            PushUndoSnapshot(before);
            NotifyMutated("scene.load_model");
            const SceneNode* node = scene_.FindById(opRes["id"].get<NodeId>());
            return AgentResponse::Ok(node ? node->SerializeNode(AgentDetailLevel::Full, false) : opRes,
                AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.undo", "scene", "Undo the last scene mutation.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::RuntimeMutate, false},
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            if (!Undo(err))
                return AgentResponse::Fail("undo_unavailable", err);
            return AgentResponse::Ok(json{
                {"revision", scene_.Revision()},
                {"undo_depth", undoStack_.size()},
                {"redo_depth", redoStack_.size()},
            });
        });

    registerCmd(
        AgentCommandSpec{"scene.redo", "scene", "Redo a previously undone scene mutation.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::RuntimeMutate, false},
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            std::string err;
            if (!Redo(err))
                return AgentResponse::Fail("redo_unavailable", err);
            return AgentResponse::Ok(json{
                {"revision", scene_.Revision()},
                {"undo_depth", undoStack_.size()},
                {"redo_depth", redoStack_.size()},
            });
        });

    registerCmd(
        AgentCommandSpec{"scene.export", "scene", "Export the full scene hierarchy and components as JSON.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::ReadOnly, false},
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            return AgentResponse::Ok(scene_.Serialize(AgentDetailLevel::Full), AgentDetailLevel::Full);
        });

    registerCmd(
        AgentCommandSpec{"scene.save", "scene", "Atomically save the scene JSON document to disk.",
            json{{"type", "object"}, {"required", json::array({"path"})}, {"properties", json{
                {"path", json{{"type", "string"}}},
            }}},
            AgentPermission::AssetPersist, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("path") || !params["path"].is_string())
                return AgentResponse::Fail("invalid_params", "Expected string 'path'.");
            std::string err;
            const std::string path = params["path"].get<std::string>();
            if (!scene_.SaveToFile(path, err))
                return AgentResponse::Fail("save_failed", err);
            return AgentResponse::Ok(json{{"saved", path}, {"revision", scene_.Revision()}});
        });

    registerCmd(
        AgentCommandSpec{"scene.load", "scene", "Load and replace the scene from a JSON file or inline document.",
            json{{"type", "object"}, {"properties", json{
                {"path", json{{"type", "string"}}},
                {"document", json{{"type", "object"}}},
            }}},
            AgentPermission::RuntimeMutate, false},
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const json before = scene_.Serialize(AgentDetailLevel::Full);
            std::string err;
            bool ok = false;
            if (params.contains("document"))
                ok = scene_.Deserialize(params["document"], err);
            else if (params.contains("path") && params["path"].is_string())
                ok = scene_.LoadFromFile(params["path"].get<std::string>(), err);
            else
                return AgentResponse::Fail("invalid_params", "Expected 'path' or 'document'.");
            if (!ok)
                return AgentResponse::Fail("load_failed", err);
            PushUndoSnapshot(before);
            NotifyMutated("scene.load");
            return AgentResponse::Ok(json{
                {"node_count", scene_.NodeCount()},
                {"revision", scene_.Revision()},
            });
        });

    inspectNode_ = ScopedInspectNode(InspectHub::Get(), "scene",
        "Unified 3D scene hierarchy, nodes, components, and world transforms.",
        [this](AgentDetailLevel detail) -> json { return BuildInspectValue(detail); });

    checkpointProvider_ = ScopedCheckpointProvider(CheckpointRegistry::Get(), "scene",
        CheckpointProvider{
            [this]() -> json { return scene_.Serialize(AgentDetailLevel::Full); },
            [this](const json& data, std::string& error) -> bool {
                if (!scene_.Deserialize(data, error))
                    return false;
                if (hooks_.onSceneMutated)
                    hooks_.onSceneMutated("checkpoint.restore");
                return true;
            },
        });
}

void SceneAgentBridge::Detach()
{
    inspectNode_.Reset();
    checkpointProvider_.Reset();
    if (server_)
    {
        for (const auto& cmd : registeredCommands_)
            server_->UnregisterCommand(cmd);
    }
    registeredCommands_.clear();
    server_ = nullptr;
}

} // namespace Aurora
