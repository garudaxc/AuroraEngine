#include "Scene/Procedural/ProceduralQuality.h"
namespace Aurora::ProceduralQuality
{
using namespace MeshGen;
using nlohmann::json;
void DescribeProcessing(const MeshProcessingStats& stats, json& result)
{
    if (stats.refineInput)
        result["refine"] = {{"input", stats.refineInput}, {"output", stats.refineOutput}};
    if (stats.beveledEdges)
        result["bevel"] = {{"edges", stats.beveledEdges}, {"width", stats.bevelWidth}};
    if (stats.retriangulated)
        result["retriangulate"] = {{"triangles", stats.retriangulated}, {"edge_flips", stats.edgeFlips},
                                   {"moved_vertices", stats.movedVertices}, {"max_displacement", stats.maxDisplacement},
                                   {"thin_before", stats.thinBefore}, {"thin_after", stats.thinAfter},
                                   {"min_angle_before", stats.minAngleBefore}, {"min_angle_after", stats.minAngleAfter}};
    if (stats.simplifyInput)
        result["simplify"] = {{"input", stats.simplifyInput}, {"target", stats.simplifyTarget},
                              {"output", stats.simplifyOutput}, {"error", stats.simplifyError},
                              {"quality_retries", stats.qualityRetries}, {"retained_slots", stats.retainedSlots}};
}

void ReadCompiledMesh(const ProceduralModelData& model, MeshNodeValue& value)
{
    value.type = "mesh";
    auto& mesh = value.mesh;
    mesh.Clear();
    mesh.processing = model.processing;
    mesh.masks = model.masks;
    for (auto& v : model.vertices)
    {
        mesh.positions.emplace_back(v.position[0], v.position[1], v.position[2]);
        mesh.uvs.emplace_back(v.uv0[0], v.uv0[1]);
    }
    for (auto& part : model.subMeshes)
    {
        auto slot = mesh.materials.Intern(part.materialSlot);
        for (size_t i = part.firstIndex; i < part.firstIndex + part.indexCount; i += 3)
            mesh.triangles.push_back({{model.indices[i], model.indices[i + 1], model.indices[i + 2]}, slot});
    }
}

bool Analyze(const MeshNodeValue& value, const json& p, MeshQuality& report, std::string& error)
{
    if (value.type != "mesh")
    {
        error = "Geometry diagnostics require a mesh node.";
        return false;
    }
    QualityOptions options;
    options.requireClosed = p.value("require_closed", false);
    options.intersections = p.value("intersections", false);
    options.minAngleDeg = p.value("min_angle_deg", 5.f);
    options.maxEdge = p.value("max_edge", 0.f);
    if (!(options.minAngleDeg >= 0 && options.minAngleDeg <= 60 && options.maxEdge >= 0 &&
          std::isfinite(options.maxEdge)))
    {
        error = "Expected min_angle_deg in 0..60 and finite non-negative max_edge.";
        return false;
    }
    return DiagnoseMesh(value.mesh, options, report, error);
}

AgentResponse QualityReport(const MeshNodeValue& value, const json& p, const MeshQuality& r, AgentDetailLevel detail)
{
    const auto& mesh = value.mesh;
    json counts = json::object(), examples = json::object();
    size_t omitted = 0;
    for (size_t i = 0; i < IssueCount; ++i)
    {
        const auto* name = IssueNames[i];
        counts[name] = r.counts[i];
        size_t n =
            detail == AgentDetailLevel::Full ? r.locations[i].size() : (std::min)(size_t(1), r.locations[i].size());
        omitted += r.counts[i] - n;
        for (size_t j = 0; j < n; ++j)
        {
            auto location = r.locations[i][j];
            json sample = json::object();
            int vertex = location.vertex;
            if (location.corner >= 0)
            {
                int c = location.corner;
                auto& tri = mesh.triangles[c / 3];
                sample["face"] = c / 3;
                sample["slot"] = mesh.materials.NameOf(tri.matId);
                sample["indices"] = tri.idx;
                if (i == unsigned(MeshIssue::Boundary) || i == unsigned(MeshIssue::LongEdge) ||
                    i == unsigned(MeshIssue::Winding) || i == unsigned(MeshIssue::NonManifoldEdge))
                    sample["edge"] = {tri.idx[c % 3], tri.idx[(c + 1) % 3]};
                if (i != unsigned(MeshIssue::InvalidIndex))
                    vertex = int(tri.idx[c % 3]);
            }
            if (location.otherFace >= 0)
                sample["other_face"] = location.otherFace;
            if (vertex >= 0)
            {
                auto v = mesh.positions[vertex];
                sample["vertex"] = vertex;
                sample["position"] = {v.x, v.y, v.z};
            }
            examples[name].push_back(std::move(sample));
        }
    }
    json result = {{"graph_node", value.id},
                   {"stage", p.contains("group")           ? "prefab"
                             : p.value("finalized", false) ? "final"
                                                           : "source"},
                   {"vertices", mesh.positions.size()},
                   {"welded_vertices", r.weldedVertices},
                   {"triangles", mesh.triangles.size()},
                   {"edges", r.edges},
                   {"uv_seams", r.uvSeams},
                   {"has_uv", !mesh.uvs.empty()},
                   {"material_edges", r.materialEdges},
                   {"area", r.area},
                   {"longest_edge", r.longestEdge},
                   {"min_angle_deg", r.minAngleDeg},
                   {"topology_valid", r.topologyValid},
                   {"closed", r.closed},
                   {"passed", r.passed},
                   {"complete", r.complete},
                   {"intersection_check", !p.value("intersections", false) ? "skipped"
                                          : r.complete                     ? "complete"
                                                                           : "budget_exceeded"},
                   {"pairs_tested", r.pairs},
                   {"issues", std::move(counts)},
                   {"examples", std::move(examples)},
                   {"omitted_examples", omitted}};
    DescribeProcessing(mesh.processing, result);
    if (r.closed)
        result["signed_volume"] = r.signedVolume;
    if (p.contains("group"))
    {
        result["group"] = value.id;
        result["lod"] = p.value("lod", 0);
    }
    return AgentResponse::Ok(std::move(result), detail, omitted != 0,
                             omitted ? std::vector<std::string>{"examples"} : std::vector<std::string>{});
}
} // namespace Aurora::ProceduralQuality
