#include "Core/AgentServer.h"
#include "Core/CheckpointRegistry.h"
#include "Core/CmdSystem.h"
#include "Core/InspectHub.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/SimulationControl.h"
#include "Core/StartupProfiler.h"
#include "Render/FrameReadback.h"
#include "Render/Renderer.h"
#include "Render/RhiDebug.h"
#include "Resource/AssetCatalog.h"
#include "Scene/InputInjector.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <utility>
#include <vector>

namespace Aurora
{
namespace
{

using nlohmann::json;

const char* SeverityName(LogSeverity severity)
{
    switch (severity)
    {
    case LogSeverity::Error: return "error";
    case LogSeverity::Warning: return "warning";
    case LogSeverity::Info: return "info";
    }
    return "info";
}

bool ParseSeverity(std::string_view text, LogSeverity& out)
{
    if (text == "error")
    {
        out = LogSeverity::Error;
        return true;
    }
    if (text == "warning")
    {
        out = LogSeverity::Warning;
        return true;
    }
    if (text == "info")
    {
        out = LogSeverity::Info;
        return true;
    }
    return false;
}

const char* CVarTypeName(const CVarValue& value)
{
    switch (value.index())
    {
    case 0: return "bool";
    case 1: return "int32";
    case 2: return "float";
    case 3: return "string";
    default: return "unknown";
    }
}

const char* CVarSourceName(CVarSource source)
{
    switch (source)
    {
    case CVarSource::Default: return "default";
    case CVarSource::ConfigFile: return "config_file";
    case CVarSource::CommandLine: return "command_line";
    case CVarSource::Code: return "code";
    case CVarSource::Console: return "console";
    }
    return "default";
}

const char* CVarPriorityName(CVarPriority priority)
{
    switch (priority)
    {
    case CVarPriority::Default: return "default";
    case CVarPriority::ConfigFile: return "config_file";
    case CVarPriority::CommandLine: return "command_line";
    case CVarPriority::Code: return "code";
    case CVarPriority::Console: return "console";
    case CVarPriority::OverrideConsole: return "override_console";
    }
    return "default";
}

json CVarValueToJson(const CVarValue& value)
{
    return std::visit([](const auto& item) -> json { return json(item); }, value);
}

json DescribeCVarJson(const std::string& name, const CVarInfo& info)
{
    json result{
        {"name", name},
        {"type", CVarTypeName(info.value)},
        {"value", CVarValueToJson(info.value)},
        {"default", CVarValueToJson(info.defaultValue)},
        {"source", CVarSourceName(info.source)},
        {"priority", CVarPriorityName(info.priority)},
        {"help", info.help},
    };
    if (info.range)
    {
        result["range"] = json{
            {"min", CVarValueToJson(info.range->min)},
            {"max", CVarValueToJson(info.range->max)},
        };
    }
    return result;
}

json SimulationSnapshotJson(const SimulationSnapshot& snap)
{
    return json{
        {"mode", snap.mode == SimulationMode::Paused ? "paused" : "realtime"},
        {"frame_index", snap.frameIndex},
        {"total_sim_time", snap.totalSimTime},
        {"fixed_dt", snap.fixedDt},
        {"time_scale", snap.timeScale},
        {"random_seed", snap.randomSeed},
    };
}

json ScopeToJson(const AggregatedScope& scope)
{
    return json{
        {"name", scope.name ? scope.name : ""},
        {"category", ProfileCategoryName(scope.category)},
        {"depth", scope.depth},
        {"parent_node", scope.parentNode},
        {"inclusive_ms", scope.inclusiveMs},
        {"self_ms", scope.selfMs},
        {"avg_inclusive_ms", scope.avgInclusiveMs},
        {"peak_inclusive_ms", scope.peakInclusiveMs},
        {"call_count", scope.callCount},
        {"draw_calls", scope.drawCalls},
        {"compute_dispatches", scope.computeDispatches},
        {"triangles", scope.triangles},
    };
}

json RenderStatsToJson(const RenderStats& stats)
{
    json gpuStages = json::array();
    const std::uint32_t count = std::min<std::uint32_t>(stats.gpuStageCount, 4u);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        gpuStages.push_back(json{
            {"name", stats.gpuStageNames[i] ? stats.gpuStageNames[i] : ""},
            {"ms", stats.gpuStageMs[i]},
        });
    }
    return json{
        {"draw_calls", stats.drawCalls},
        {"draw_indexed_calls", stats.drawIndexedCalls},
        {"draw_non_indexed_calls", stats.drawNonIndexedCalls},
        {"draw_instanced_calls", stats.drawInstancedCalls},
        {"compute_dispatches", stats.computeDispatches},
        {"render_passes", stats.renderPasses},
        {"triangles", stats.triangles},
        {"lines", stats.lines},
        {"points", stats.points},
        {"vertices", stats.vertices},
        {"instances", stats.instances},
        {"shader_binds", stats.shaderBinds},
        {"texture_binds", stats.textureBinds},
        {"pipeline_state_changes", stats.pipelineStateChanges},
        {"buffer_updates", stats.bufferUpdates},
        {"buffer_upload_bytes", stats.bufferUploadBytes},
        {"ui_draw_calls", stats.uiDrawCalls},
        {"ui_triangles", stats.uiTriangles},
        {"ui_vertices", stats.uiVertices},
        {"present_queued", stats.presentQueued},
        {"present_skipped", stats.presentSkipped},
        {"gpu_stages", std::move(gpuStages)},
    };
}

json BuildProfilerSnapshotJson(AgentDetailLevel detail, bool& truncated, std::vector<std::string>& omitted)
{
    Profiler& profiler = Profiler::Get();
    const ProfilerSummary summary = profiler.Summary();
    const MemoryStats memory = profiler.GetMemoryStats();
    const FrameSnapshot* latest = profiler.LatestFrame();

    json result{
        {"enabled", profiler.IsEnabled()},
        {"paused", profiler.IsPaused()},
        {"history_count", profiler.HistoryCount()},
        {"summary", json{
            {"fps", summary.fps},
            {"ema_frame_ms", summary.emaFrameMs},
            {"avg_frame_ms", summary.avgFrameMs},
            {"min_frame_ms", summary.minFrameMs},
            {"max_frame_ms", summary.maxFrameMs},
            {"p95_frame_ms", summary.p95FrameMs},
            {"one_percent_low_fps", summary.onePercentLowFps},
            {"total_frames_captured", summary.totalFramesCaptured},
        }},
        {"memory", json{
            {"valid", memory.valid},
            {"working_set_bytes", memory.workingSetBytes},
            {"peak_working_set_bytes", memory.peakWorkingSetBytes},
            {"private_bytes", memory.privateBytes},
        }},
    };

    if (!latest)
    {
        result["latest_frame"] = nullptr;
        return result;
    }

    json categoryMs = json::object();
    for (std::size_t i = 0; i < latest->categoryMs.size(); ++i)
        categoryMs[ProfileCategoryName(static_cast<ProfileCategory>(i))] = latest->categoryMs[i];

    constexpr std::size_t SummaryHotspotLimit = 5;
    const std::size_t totalHotspots = latest->flatHotspots.size();
    const std::size_t emitHotspots = detail == AgentDetailLevel::Full
        ? totalHotspots
        : std::min(totalHotspots, SummaryHotspotLimit);

    json hotspots = json::array();
    for (std::size_t i = 0; i < emitHotspots; ++i)
        hotspots.push_back(ScopeToJson(latest->flatHotspots[i]));

    json frameJson{
        {"frame_index", latest->frameIndex},
        {"frame_time_ms", latest->frameTimeMs},
        {"dropped_events", latest->droppedEvents},
        {"category_ms", std::move(categoryMs)},
        {"render_stats", RenderStatsToJson(latest->renderStats)},
        {"flat_hotspots", std::move(hotspots)},
    };

    if (detail == AgentDetailLevel::Full)
    {
        json hierarchy = json::array();
        for (const auto& node : latest->hierarchyNodes)
            hierarchy.push_back(ScopeToJson(node));
        frameJson["hierarchy_nodes"] = std::move(hierarchy);
        frameJson["event_count"] = latest->events.size();
    }
    else
    {
        if (!latest->events.empty())
        {
            truncated = true;
            omitted.push_back("latest_frame.events");
        }
        if (!latest->hierarchyNodes.empty())
        {
            truncated = true;
            omitted.push_back("latest_frame.hierarchy_nodes");
        }
        if (totalHotspots > SummaryHotspotLimit)
        {
            truncated = true;
            omitted.push_back("latest_frame.flat_hotspots[" + std::to_string(SummaryHotspotLimit) + "..]");
        }
    }

    result["latest_frame"] = std::move(frameJson);
    return result;
}

bool TryGetNestedNumber(const json& root, std::initializer_list<const char*> path, double& outValue)
{
    const json* cursor = &root;
    for (const char* key : path)
    {
        if (!cursor->is_object())
            return false;
        const auto it = cursor->find(key);
        if (it == cursor->end())
            return false;
        cursor = &(*it);
    }
    if (!cursor->is_number())
        return false;
    outValue = cursor->get<double>();
    return std::isfinite(outValue);
}

json ComputeMetricDiff(const json& baseline, const json& current, std::initializer_list<const char*> path)
{
    double baseVal = 0.0;
    double curVal = 0.0;
    if (!TryGetNestedNumber(baseline, path, baseVal) || !TryGetNestedNumber(current, path, curVal))
        return json(nullptr);

    const double delta = curVal - baseVal;
    json entry{
        {"baseline", baseVal},
        {"current", curVal},
        {"delta", delta},
    };
    if (std::fabs(baseVal) > 1e-9)
        entry["pct"] = (delta / baseVal) * 100.0;
    else
        entry["pct"] = nullptr;
    return entry;
}

bool ParseDetailLevel(const json& envelope, const json& params, AgentDetailLevel& outDetail)
{
    auto parseOne = [&](const json& node) -> std::optional<bool> {
        if (!node.is_string())
            return false;
        const auto& text = node.get_ref<const std::string&>();
        if (text == "summary")
        {
            outDetail = AgentDetailLevel::Summary;
            return true;
        }
        if (text == "full")
        {
            outDetail = AgentDetailLevel::Full;
            return true;
        }
        return false;
    };

    if (const auto top = envelope.find("detail"); top != envelope.end())
        return parseOne(*top).value_or(false);
    if (const auto nested = params.find("detail"); nested != params.end())
        return parseOne(*nested).value_or(false);
    outDetail = AgentDetailLevel::Summary;
    return true;
}

bool ParseExpectedRevision(const json& envelope, const json& params, std::optional<std::uint64_t>& outRev)
{
    auto parseOne = [&](const json& node) -> bool {
        if (!node.is_number_unsigned() && !node.is_number_integer())
            return false;
        if (node.is_number_integer() && node.get<std::int64_t>() < 0)
            return false;
        outRev = node.get<std::uint64_t>();
        return true;
    };

    if (const auto top = envelope.find("expected_revision"); top != envelope.end())
        return parseOne(*top);
    if (const auto nested = params.find("expected_revision"); nested != params.end())
        return parseOne(*nested);
    outRev.reset();
    return true;
}

json ComputeImageStats(const FramePixels& frame)
{
    const std::size_t pixelCount = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
    if (pixelCount == 0 || frame.rgba.size() < pixelCount * 4)
    {
        return json{
            {"mean_rgb", json::array({0.0, 0.0, 0.0})},
            {"luma_stddev", 0.0},
            {"non_black_ratio", 0.0},
        };
    }

    double sumR = 0.0;
    double sumG = 0.0;
    double sumB = 0.0;
    double sumLuma = 0.0;
    double sumLumaSq = 0.0;
    std::size_t nonBlack = 0;

    for (std::size_t i = 0; i < pixelCount; ++i)
    {
        const std::size_t offset = i * 4;
        const double r = static_cast<double>(frame.rgba[offset + 0]);
        const double g = static_cast<double>(frame.rgba[offset + 1]);
        const double b = static_cast<double>(frame.rgba[offset + 2]);
        sumR += r;
        sumG += g;
        sumB += b;
        const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        sumLuma += luma;
        sumLumaSq += luma * luma;
        if (frame.rgba[offset + 0] > 8 || frame.rgba[offset + 1] > 8 || frame.rgba[offset + 2] > 8)
            ++nonBlack;
    }

    const double invN = 1.0 / static_cast<double>(pixelCount);
    const double meanLuma = sumLuma * invN;
    const double variance = std::max(0.0, (sumLumaSq * invN) - (meanLuma * meanLuma));
    return json{
        {"mean_rgb", json::array({sumR * invN, sumG * invN, sumB * invN})},
        {"luma_stddev", std::sqrt(variance)},
        {"non_black_ratio", static_cast<double>(nonBlack) * invN},
    };
}

bool JsonValueToCVarText(const json& value, std::string& outText)
{
    if (value.is_boolean())
    {
        outText = value.get<bool>() ? "true" : "false";
        return true;
    }
    if (value.is_number_integer() || value.is_number_unsigned() || value.is_number_float())
    {
        outText = value.dump();
        return true;
    }
    if (value.is_string())
    {
        outText = value.get<std::string>();
        return true;
    }
    return false;
}

bool HasPrefix(std::string_view text, std::string_view prefix)
{
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool EvaluateCondition(const json& actual, std::string_view op, const json& expected)
{
    if (op == "eq")
    {
        if (actual.is_number() && expected.is_number())
            return std::fabs(actual.get<double>() - expected.get<double>()) <= 1e-5;
        return actual == expected;
    }
    if (op == "neq")
    {
        if (actual.is_number() && expected.is_number())
            return std::fabs(actual.get<double>() - expected.get<double>()) > 1e-5;
        return actual != expected;
    }
    if (op == "gt" || op == "gte" || op == "lt" || op == "lte")
    {
        if (!actual.is_number() || !expected.is_number())
            return false;
        const double a = actual.get<double>();
        const double b = expected.get<double>();
        if (op == "gt") return a > b;
        if (op == "gte") return a >= b;
        if (op == "lt") return a < b;
        return a <= b;
    }
    if (op == "contains")
    {
        if (actual.is_string() && expected.is_string())
            return actual.get_ref<const std::string&>().find(expected.get_ref<const std::string&>()) != std::string::npos;
        if (actual.is_array())
        {
            for (const auto& item : actual)
            {
                if (item == expected)
                    return true;
            }
        }
        return false;
    }
    return false;
}

bool ParseMouseButton(const json& node, int& outButton)
{
    if (!node.is_string())
        return false;
    const auto& s = node.get_ref<const std::string&>();
    if (s == "left") { outButton = 0; return true; }
    if (s == "right") { outButton = 1; return true; }
    if (s == "middle") { outButton = 2; return true; }
    return false;
}

bool ParseDelayFrames(const json& params, int& outDelay)
{
    outDelay = 0;
    const auto it = params.find("delay_frames");
    if (it == params.end())
        return true;
    if (!it->is_number_integer() && !it->is_number_unsigned())
        return false;
    const auto val = it->get<std::int64_t>();
    if (val < 0 || val > 600)
        return false;
    outDelay = static_cast<int>(val);
    return true;
}

std::pair<int, int> ResolvePointerCoord(double rawX, double rawY, bool normalized, const AgentHostHooks& hooks)
{
    if (!normalized)
        return {static_cast<int>(std::lround(rawX)), static_cast<int>(std::lround(rawY))};
    int w = 1280;
    int h = 720;
    if (hooks.queryViewportSize)
    {
        const auto sz = hooks.queryViewportSize();
        if (sz.first > 0 && sz.second > 0)
        {
            w = sz.first;
            h = sz.second;
        }
    }
    return {
        static_cast<int>(std::lround(rawX * static_cast<double>(w))),
        static_cast<int>(std::lround(rawY * static_cast<double>(h))),
    };
}

json RecordedEventToJson(const RecordedInputEvent& ev)
{
    return json{
        {"frame_offset", ev.frameOffset},
        {"kind", ev.kind},
        {"key_code", ev.keyCode},
        {"button", ev.button},
        {"pointer_id", ev.pointerId},
        {"down", ev.down},
        {"x", ev.x},
        {"y", ev.y},
        {"z_delta", ev.zDelta},
    };
}

bool RecordedEventFromJson(const json& obj, RecordedInputEvent& out)
{
    if (!obj.is_object())
        return false;
    const auto kindIt = obj.find("kind");
    if (kindIt == obj.end() || !kindIt->is_string())
        return false;
    out.kind = kindIt->get<std::string>();
    if (const auto it = obj.find("frame_offset"); it != obj.end() && (it->is_number_unsigned() || it->is_number_integer()))
        out.frameOffset = it->get<std::uint64_t>();
    if (const auto it = obj.find("key_code"); it != obj.end() && (it->is_number_unsigned() || it->is_number_integer()))
        out.keyCode = it->get<unsigned int>();
    if (const auto it = obj.find("button"); it != obj.end() && it->is_number_integer())
        out.button = it->get<int>();
    if (const auto it = obj.find("pointer_id"); it != obj.end() && it->is_number_integer())
        out.pointerId = it->get<int>();
    if (const auto it = obj.find("down"); it != obj.end() && it->is_boolean())
        out.down = it->get<bool>();
    if (const auto it = obj.find("x"); it != obj.end() && it->is_number())
        out.x = static_cast<int>(std::lround(it->get<double>()));
    if (const auto it = obj.find("y"); it != obj.end() && it->is_number())
        out.y = static_cast<int>(std::lround(it->get<double>()));
    if (const auto it = obj.find("z_delta"); it != obj.end() && it->is_number_integer())
        out.zDelta = it->get<int>();
    return true;
}

std::filesystem::path ResolveAgentOutputPath(const std::string& utf8, const AgentHostHooks& hooks, std::error_code& ec)
{
    std::filesystem::path requested = std::filesystem::u8path(utf8);
    if (requested.is_relative() && !hooks.defaultOutputDir.empty())
        requested = hooks.defaultOutputDir / requested;
    return std::filesystem::absolute(requested, ec);
}

} // namespace

AgentServer::AgentServer()
{
    RegisterBuiltinCommands();
}

InspectHub& AgentServer::ActiveInspectHub() const
{
    return hostHooks_.inspectHub ? *hostHooks_.inspectHub : InspectHub::Get();
}

CheckpointRegistry& AgentServer::ActiveCheckpoints() const
{
    return hostHooks_.checkpoints ? *hostHooks_.checkpoints : CheckpointRegistry::Get();
}

InputInjector& AgentServer::ActiveInputInjector() const
{
    return hostHooks_.inputInjector ? *hostHooks_.inputInjector : InputInjector::Get();
}

EventDispatcher* AgentServer::ActiveEventDispatcher() const
{
    return hostHooks_.eventDispatcher ? hostHooks_.eventDispatcher : GEventDisPatcher;
}

AgentServer& GetAgentServer()
{
    static AgentServer server;
    return server;
}

void AgentServer::SetMode(AgentMode mode)
{
    mode_ = mode;
}

AgentMode AgentServer::Mode() const
{
    return mode_;
}

void AgentServer::SetHostHooks(AgentHostHooks hooks)
{
    hostHooks_ = std::move(hooks);
}

void AgentServer::ClearHostHooks()
{
    hostHooks_ = {};
}

std::uint64_t AgentServer::Revision() const
{
    return revision_;
}

std::uint64_t AgentServer::BumpRevision(std::string_view reason)
{
    ++revision_;
    lastRevisionReason_.assign(reason);
    return revision_;
}

bool AgentServer::RenderDiagnosticFrame(std::string& error) const
{
    if (!hostHooks_.renderDiagnosticFrame)
    {
        error = "Host does not provide diagnostic frame rendering.";
        return false;
    }
    return hostHooks_.renderDiagnosticFrame(error);
}

void AgentServer::RegisterCommand(AgentCommandSpec spec, AgentCommandHandler handler)
{
    if (spec.name.empty() || !handler)
        return;
    std::string key = spec.name;
    commands_[std::move(key)] = CommandEntry{std::move(spec), std::move(handler)};
}

bool AgentServer::UnregisterCommand(std::string_view name)
{
    const auto it = commands_.find(name);
    if (it == commands_.end())
        return false;
    commands_.erase(it);
    return true;
}

void AgentServer::RegisterAlias(std::string aliasName, std::string targetName)
{
    if (aliasName.empty() || targetName.empty())
        return;
    aliases_[std::move(aliasName)] = std::move(targetName);
}

bool AgentServer::UnregisterAlias(std::string_view aliasName)
{
    const auto it = aliases_.find(aliasName);
    if (it == aliases_.end())
        return false;
    aliases_.erase(it);
    return true;
}

json AgentServer::BuildSuccessEnvelope(const AgentResponse& response) const
{
    return json{
        {"ok", true},
        {"revision", revision_},
        {"frame", SimulationControl::Get().FrameIndex()},
        {"detail", AgentDetailLevelName(response.detail)},
        {"truncated", response.truncated},
        {"omitted", response.omitted},
        {"result", response.result},
    };
}

json AgentServer::BuildErrorEnvelope(const AgentError& error) const
{
    json errObj{
        {"code", error.code},
        {"message", error.message},
    };
    if (!error.hint.empty())
        errObj["hint"] = error.hint;
    if (!error.details.is_null())
        errObj["details"] = error.details;
    return json{
        {"ok", false},
        {"revision", revision_},
        {"frame", SimulationControl::Get().FrameIndex()},
        {"error", std::move(errObj)},
    };
}

json AgentServer::DispatchEnvelope(const json& requestEnvelope)
{
    if (!requestEnvelope.is_object())
    {
        return BuildErrorEnvelope({"invalid_request", "Expected a JSON request object.", "", {}});
    }

    const auto cmdIt = requestEnvelope.find("command");
    if (cmdIt == requestEnvelope.end() || !cmdIt->is_string() || cmdIt->get_ref<const std::string&>().empty())
    {
        return BuildErrorEnvelope({"invalid_request", "Expected a nonempty command string.", "", {}});
    }

    const auto paramsIt = requestEnvelope.find("params");
    if (paramsIt != requestEnvelope.end() && !paramsIt->is_object())
    {
        return BuildErrorEnvelope({"invalid_request", "Expected params to be a JSON object.", "", {}});
    }
    const json emptyParams = json::object();
    const json& params = paramsIt == requestEnvelope.end() ? emptyParams : *paramsIt;

    AgentDetailLevel detail = AgentDetailLevel::Summary;
    if (!ParseDetailLevel(requestEnvelope, params, detail))
    {
        return BuildErrorEnvelope({"invalid_params", "Expected detail to be 'summary' or 'full'.", "", {}});
    }

    std::optional<std::uint64_t> expectedRevision;
    if (!ParseExpectedRevision(requestEnvelope, params, expectedRevision))
    {
        return BuildErrorEnvelope({"invalid_params", "Expected expected_revision to be a nonnegative integer.", "", {}});
    }

    if (expectedRevision && *expectedRevision != revision_)
    {
        return BuildErrorEnvelope({
            "stale_revision",
            "Expected revision " + std::to_string(*expectedRevision) +
                " does not match current revision " + std::to_string(revision_) + ".",
            "Call agent.status to refresh revision before retrying.",
            json{{"expected_revision", *expectedRevision}, {"current_revision", revision_},
                 {"last_reason", lastRevisionReason_}},
        });
    }

    std::string_view commandName = cmdIt->get_ref<const std::string&>();
    if (const auto aliasIt = aliases_.find(commandName); aliasIt != aliases_.end())
        commandName = aliasIt->second;

    const auto found = commands_.find(commandName);
    if (found == commands_.end())
    {
        return BuildErrorEnvelope({
            "unknown_command",
            "Unknown command: " + std::string(cmdIt->get_ref<const std::string&>()),
            "Call agent.capabilities to list available commands.",
            {},
        });
    }

    const CommandEntry& entry = found->second;
    if (mode_ == AgentMode::ReadOnly && entry.spec.permission != AgentPermission::ReadOnly)
    {
        return BuildErrorEnvelope({
            "permission_denied",
            "Command '" + entry.spec.name + "' requires permission '" +
                AgentPermissionName(entry.spec.permission) + "', but agent mode is 'readonly'.",
            "Restart with --agent-mode dev to allow mutating commands.",
            {},
        });
    }

    const AgentRequestContext ctx{
        detail,
        expectedRevision,
        revision_,
        SimulationControl::Get().FrameIndex(),
    };

    try
    {
        AgentResponse response = entry.handler(params, ctx);
        if (!response.ok)
            return BuildErrorEnvelope(response.error);
        if (!entry.spec.supportsDetailLevel)
            response.detail = detail;
        return BuildSuccessEnvelope(response);
    }
    catch (const std::exception& error)
    {
        return BuildErrorEnvelope({"internal_error", error.what(), "", {}});
    }
}

void AgentServer::RegisterBuiltinCommands()
{
    RegisterCommand(
        AgentCommandSpec{
            "agent.capabilities",
            "core",
            "List registered agent commands and their permissions/schemas.",
            json{{"type", "object"}, {"properties", json{
                {"category", json{{"type", "string"}}},
                {"prefix", json{{"type", "string"}}},
                {"detail", json{{"type", "string"}, {"enum", json::array({"summary", "full"})}}},
            }}},
            AgentPermission::ReadOnly,
            true,
        },
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            std::string_view category;
            std::string_view prefix;
            if (const auto it = params.find("category"); it != params.end())
            {
                if (!it->is_string())
                    return AgentResponse::Fail("invalid_params", "category must be a string.");
                category = it->get_ref<const std::string&>();
            }
            if (const auto it = params.find("prefix"); it != params.end())
            {
                if (!it->is_string())
                    return AgentResponse::Fail("invalid_params", "prefix must be a string.");
                prefix = it->get_ref<const std::string&>();
            }

            json list = json::array();
            bool omittedSchemas = false;
            for (const auto& [name, entry] : commands_)
            {
                if (!category.empty() && entry.spec.category != category)
                    continue;
                if (!prefix.empty() && !HasPrefix(name, prefix))
                    continue;
                json item{
                    {"name", entry.spec.name},
                    {"category", entry.spec.category},
                    {"summary", entry.spec.summary},
                    {"permission", AgentPermissionName(entry.spec.permission)},
                    {"supports_detail_level", entry.spec.supportsDetailLevel},
                };
                if (ctx.detail == AgentDetailLevel::Full)
                    item["params_schema"] = entry.spec.paramsSchema;
                else
                    omittedSchemas = true;
                list.push_back(std::move(item));
            }

            json aliasesJson = json::object();
            for (const auto& [alias, target] : aliases_)
                aliasesJson[alias] = target;

            std::vector<std::string> omitted;
            if (omittedSchemas)
                omitted.push_back("params_schema");

            return AgentResponse::Ok(
                json{{"mode", AgentModeName(mode_)}, {"count", list.size()},
                     {"commands", std::move(list)}, {"aliases", std::move(aliasesJson)}},
                ctx.detail,
                omittedSchemas,
                std::move(omitted));
        });

    RegisterCommand(
        AgentCommandSpec{
            "agent.status",
            "core",
            "Get current agent mode, revision, simulation snapshot, and host info.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::ReadOnly,
            false,
        },
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            const json host = hostHooks_.queryHostInfo ? hostHooks_.queryHostInfo() : json::object();
            return AgentResponse::Ok(json{
                {"mode", AgentModeName(mode_)},
                {"revision", revision_},
                {"last_revision_reason", lastRevisionReason_},
                {"command_count", commands_.size()},
                {"latest_log_seq", GLog ? GLog->LatestSeq() : 0},
                {"simulation", SimulationSnapshotJson(SimulationControl::Get().Snapshot())},
                {"host", host},
            });
        });

    RegisterCommand(
        AgentCommandSpec{
            "cvar.list",
            "cvar",
            "List registered CVars filtered by optional prefix.",
            json{{"type", "object"}, {"properties", json{
                {"prefix", json{{"type", "string"}}},
                {"limit", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 500}}},
            }}},
            AgentPermission::ReadOnly,
            true,
        },
        [](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            std::string_view prefix;
            if (const auto it = params.find("prefix"); it != params.end())
            {
                if (!it->is_string())
                    return AgentResponse::Fail("invalid_params", "prefix must be a string.");
                prefix = it->get_ref<const std::string&>();
            }
            std::size_t limit = ctx.detail == AgentDetailLevel::Full ? 500u : 32u;
            if (const auto it = params.find("limit"); it != params.end())
            {
                if (!it->is_number_integer() && !it->is_number_unsigned())
                    return AgentResponse::Fail("invalid_params", "limit must be a positive integer.");
                const auto val = it->get<std::int64_t>();
                if (val < 1 || val > 500)
                    return AgentResponse::Fail("invalid_params", "limit must be between 1 and 500.");
                limit = static_cast<std::size_t>(val);
            }

            CommandSystem& cmd = GetCommandSystem();
            std::vector<std::string> names = cmd.ListConsoleNames(prefix);
            json items = json::array();
            bool truncated = false;
            std::size_t matched = 0;
            for (const auto& name : names)
            {
                const auto info = cmd.DescribeCVar(name);
                if (!info)
                    continue;
                ++matched;
                if (items.size() >= limit)
                {
                    truncated = true;
                    continue;
                }
                if (ctx.detail == AgentDetailLevel::Full)
                    items.push_back(DescribeCVarJson(name, *info));
                else
                    items.push_back(json{{"name", name}, {"type", CVarTypeName(info->value)},
                                         {"value", CVarValueToJson(info->value)}});
            }

            std::vector<std::string> omitted;
            if (truncated)
                omitted.push_back("cvars[" + std::to_string(limit) + "..]");
            if (ctx.detail != AgentDetailLevel::Full && !items.empty())
                omitted.push_back("default/range/source/priority/help");

            return AgentResponse::Ok(
                json{{"total_matched", matched}, {"count", items.size()}, {"cvars", std::move(items)}},
                ctx.detail,
                truncated || (ctx.detail != AgentDetailLevel::Full && !names.empty()),
                std::move(omitted));
        });

    RegisterCommand(
        AgentCommandSpec{
            "cvar.describe",
            "cvar",
            "Describe a single CVar including value, default, range, source, and help.",
            json{{"type", "object"}, {"required", json::array({"name"})}, {"properties", json{
                {"name", json{{"type", "string"}}},
            }}},
            AgentPermission::ReadOnly,
            false,
        },
        [](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto it = params.find("name");
            if (it == params.end() || !it->is_string() || it->get_ref<const std::string&>().empty())
                return AgentResponse::Fail("invalid_params", "Expected a nonempty CVar name string.");
            const auto& name = it->get_ref<const std::string&>();
            const auto info = GetCommandSystem().DescribeCVar(name);
            if (!info)
                return AgentResponse::Fail("unknown_cvar", "Unknown CVar: " + name);
            return AgentResponse::Ok(DescribeCVarJson(name, *info));
        });

    RegisterCommand(
        AgentCommandSpec{
            "cvar.set",
            "cvar",
            "Update a registered CVar value for this session.",
            json{{"type", "object"}, {"required", json::array({"name", "value"})}, {"properties", json{
                {"name", json{{"type", "string"}}},
                {"value", json{{"description", "bool, integer, float, or string"}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto nameIt = params.find("name");
            const auto valIt = params.find("value");
            if (nameIt == params.end() || !nameIt->is_string() || nameIt->get_ref<const std::string&>().empty())
                return AgentResponse::Fail("invalid_params", "Expected a nonempty CVar name string.");
            if (valIt == params.end())
                return AgentResponse::Fail("invalid_params", "Expected a value field.");

            std::string valueText;
            if (!JsonValueToCVarText(*valIt, valueText))
                return AgentResponse::Fail("invalid_params", "CVar value must be bool, number, or string.");

            const auto& name = nameIt->get_ref<const std::string&>();
            const CVarSetResult status = GetCommandSystem().SetCVarText(name, valueText, CVarSource::Console);
            if (status == CVarSetResult::UnknownName)
                return AgentResponse::Fail("unknown_cvar", "Unknown CVar: " + name);
            if (status == CVarSetResult::LowerPriority)
                return AgentResponse::Fail("lower_priority", "CVar write rejected by a higher-priority source: " + name);
            if (status != CVarSetResult::Applied)
                return AgentResponse::Fail("invalid_value", "Invalid value for CVar '" + name + "': " + valueText);

            BumpRevision("cvar.set");
            const auto updated = GetCommandSystem().DescribeCVar(name);
            return AgentResponse::Ok(updated ? DescribeCVarJson(name, *updated) : json{{"name", name}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "cmd.exec",
            "core",
            "Execute a console command line through CommandSystem.",
            json{{"type", "object"}, {"required", json::array({"line"})}, {"properties", json{
                {"line", json{{"type", "string"}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto it = params.find("line");
            if (it == params.end() || !it->is_string() || it->get_ref<const std::string&>().empty())
                return AgentResponse::Fail("invalid_params", "Expected a nonempty command line string.");
            const CommandResult result = GetCommandSystem().ExecuteConsoleLine(it->get_ref<const std::string&>());
            if (result.success)
                BumpRevision("cmd.exec");
            return AgentResponse::Ok(json{
                {"success", result.success},
                {"lines", result.lines},
            });
        });

    RegisterCommand(
        AgentCommandSpec{
            "logs.query",
            "logs",
            "Query structured log entries from the in-memory ring buffer.",
            json{{"type", "object"}, {"properties", json{
                {"since_seq", json{{"type", "integer"}, {"minimum", 0}}},
                {"min_severity", json{{"type", "string"}, {"enum", json::array({"error", "warning", "info"})}}},
                {"limit", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 2048}}},
            }}},
            AgentPermission::ReadOnly,
            true,
        },
        [](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            if (!GLog)
                return AgentResponse::Fail("unavailable", "Log system is not initialized.");

            std::uint64_t sinceSeq = 0;
            if (const auto it = params.find("since_seq"); it != params.end())
            {
                if ((!it->is_number_unsigned() && !it->is_number_integer()) ||
                    (it->is_number_integer() && it->get<std::int64_t>() < 0))
                    return AgentResponse::Fail("invalid_params", "since_seq must be a nonnegative integer.");
                sinceSeq = it->get<std::uint64_t>();
            }

            LogSeverity minSeverity = LogSeverity::Info;
            if (const auto it = params.find("min_severity"); it != params.end())
            {
                if (!it->is_string() || !ParseSeverity(it->get_ref<const std::string&>(), minSeverity))
                    return AgentResponse::Fail("invalid_params", "min_severity must be error, warning, or info.");
            }

            std::size_t limit = ctx.detail == AgentDetailLevel::Full ? 500u : 50u;
            if (const auto it = params.find("limit"); it != params.end())
            {
                if (!it->is_number_integer() && !it->is_number_unsigned())
                    return AgentResponse::Fail("invalid_params", "limit must be an integer between 1 and 2048.");
                const auto val = it->get<std::int64_t>();
                if (val < 1 || val > static_cast<std::int64_t>(Log::MaxHistoryEntries))
                    return AgentResponse::Fail("invalid_params", "limit must be between 1 and 2048.");
                limit = static_cast<std::size_t>(val);
            }

            bool truncated = false;
            const auto entries = GLog->QueryLogs(sinceSeq, minSeverity, limit, &truncated);
            json array = json::array();
            for (const auto& entry : entries)
            {
                array.push_back(json{
                    {"seq", entry.seq},
                    {"frame", entry.frame},
                    {"timestamp_ms", entry.timestampMs},
                    {"severity", SeverityName(entry.severity)},
                    {"message", entry.message},
                });
            }

            std::vector<std::string> omitted;
            if (truncated)
                omitted.push_back("entries[" + std::to_string(limit) + "..]");

            return AgentResponse::Ok(
                json{{"latest_seq", GLog->LatestSeq()}, {"count", array.size()}, {"entries", std::move(array)}},
                ctx.detail,
                truncated,
                std::move(omitted));
        });

    RegisterCommand(
        AgentCommandSpec{
            "profiler.snapshot",
            "profiler",
            "Get structured profiler summary, memory stats, and latest frame snapshot.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::ReadOnly,
            true,
        },
        [](const json&, const AgentRequestContext& ctx) -> AgentResponse {
            bool truncated = false;
            std::vector<std::string> omitted;
            json data = BuildProfilerSnapshotJson(ctx.detail, truncated, omitted);
            return AgentResponse::Ok(std::move(data), ctx.detail, truncated, std::move(omitted));
        });

    RegisterCommand(
        AgentCommandSpec{
            "profiler.startup",
            "profiler",
            "Get structured startup timing milestones, top-level phases, and hotspot aggregations.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::ReadOnly,
            true,
        },
        [](const json&, const AgentRequestContext& ctx) -> AgentResponse {
            const bool full = ctx.detail == AgentDetailLevel::Full;
            json data = StartupProfiler::Get().ToJson(full);
            const bool truncated = data.value("truncated", false);
            std::vector<std::string> omitted;
            if (const auto it = data.find("omitted"); it != data.end() && it->is_array())
            {
                for (const auto& item : *it)
                {
                    if (item.is_string())
                        omitted.push_back(item.get<std::string>());
                }
            }
            return AgentResponse::Ok(std::move(data), ctx.detail, truncated, std::move(omitted));
        });

    RegisterCommand(
        AgentCommandSpec{
            "profiler.diff",
            "profiler",
            "Diff a baseline profiler snapshot against current (or provided) snapshot.",
            json{{"type", "object"}, {"required", json::array({"baseline"})}, {"properties", json{
                {"baseline", json{{"type", "object"}}},
                {"current", json{{"type", "object"}}},
            }}},
            AgentPermission::ReadOnly,
            false,
        },
        [](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto baseIt = params.find("baseline");
            if (baseIt == params.end() || !baseIt->is_object())
                return AgentResponse::Fail("invalid_params", "Expected a baseline JSON object.");

            json currentOwned;
            const json* current = nullptr;
            if (const auto curIt = params.find("current"); curIt != params.end())
            {
                if (!curIt->is_object())
                    return AgentResponse::Fail("invalid_params", "Expected current to be a JSON object.");
                current = &(*curIt);
            }
            else
            {
                bool ignoredTruncated = false;
                std::vector<std::string> ignoredOmitted;
                currentOwned = BuildProfilerSnapshotJson(AgentDetailLevel::Summary, ignoredTruncated, ignoredOmitted);
                current = &currentOwned;
            }

            const json& base = *baseIt;
            json diff{
                {"frame_time_ms", ComputeMetricDiff(base, *current, {"latest_frame", "frame_time_ms"})},
                {"avg_frame_ms", ComputeMetricDiff(base, *current, {"summary", "avg_frame_ms"})},
                {"fps", ComputeMetricDiff(base, *current, {"summary", "fps"})},
                {"draw_calls", ComputeMetricDiff(base, *current, {"latest_frame", "render_stats", "draw_calls"})},
                {"triangles", ComputeMetricDiff(base, *current, {"latest_frame", "render_stats", "triangles"})},
                {"buffer_upload_bytes",
                    ComputeMetricDiff(base, *current, {"latest_frame", "render_stats", "buffer_upload_bytes"})},
                {"working_set_bytes", ComputeMetricDiff(base, *current, {"memory", "working_set_bytes"})},
            };
            return AgentResponse::Ok(std::move(diff));
        });

    RegisterCommand(
        AgentCommandSpec{
            "sim.pause",
            "sim",
            "Pause realtime simulation progression.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [](const json&, const AgentRequestContext&) -> AgentResponse {
            SimulationControl::Get().Pause();
            return AgentResponse::Ok(SimulationSnapshotJson(SimulationControl::Get().Snapshot()));
        });

    RegisterCommand(
        AgentCommandSpec{
            "sim.resume",
            "sim",
            "Resume realtime simulation progression.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [](const json&, const AgentRequestContext&) -> AgentResponse {
            SimulationControl::Get().Resume();
            return AgentResponse::Ok(SimulationSnapshotJson(SimulationControl::Get().Snapshot()));
        });

    RegisterCommand(
        AgentCommandSpec{
            "sim.step",
            "sim",
            "Advance N frames while paused. Optional timings require prof.Enabled and unpaused profiling.",
            json{{"type", "object"}, {"properties", json{
                {"frames", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 600}}},
                {"timings", json{{"type", "boolean"}, {"default", false}}},
                {"dt", json{{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1.0}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!hostHooks_.stepOneFrame)
                return AgentResponse::Fail("unavailable", "Host does not provide frame stepping.");

            int frames = 1;
            if (const auto it = params.find("frames"); it != params.end())
            {
                if (!it->is_number_integer() && !it->is_number_unsigned())
                    return AgentResponse::Fail("invalid_params", "frames must be an integer between 1 and 600.");
                const auto val = it->get<std::int64_t>();
                if (val < 1 || val > 600)
                    return AgentResponse::Fail("invalid_params", "frames must be between 1 and 600.");
                frames = static_cast<int>(val);
            }

            float requestedDt = 0.0f;
            if (const auto it = params.find("dt"); it != params.end())
            {
                if (!it->is_number())
                    return AgentResponse::Fail("invalid_params", "dt must be a number in (0, 1.0].");
                requestedDt = it->get<float>();
                if (!std::isfinite(requestedDt) || requestedDt <= 0.0f || requestedDt > 1.0f)
                    return AgentResponse::Fail("invalid_params", "dt must be finite and in (0, 1.0].");
            }

            if (params.contains("timings") && !params.at("timings").is_boolean())
                return AgentResponse::Fail("invalid_params", "timings must be a boolean.");
            const bool timings = params.value("timings", false);
            auto& profiler = Profiler::Get();
            if (timings && (!profiler.IsEnabled() || profiler.IsPaused()))
                return AgentResponse::Fail("profiler_disabled", "Enable prof.Enabled and resume profiling before timing steps.");
            // Keep a bounded copy before the profiler ring wraps. Defer JSON encoding until the last step.
            struct StepSample
            {
                std::uint64_t index;
                double ms;
                RenderStats render;
            };
            std::vector<StepSample> samples;
            if (timings) samples.reserve(static_cast<std::size_t>(frames));
            const auto* previous = timings ? profiler.LatestFrame() : nullptr;
            std::uint64_t next = previous ? previous->frameIndex + 1 : 0;
            SimulationControl& sim = SimulationControl::Get();
            sim.Pause();
            const float stepDt = sim.ComputeStepDt(requestedDt);
            int stepped = 0;
            for (int i = 0; i < frames; ++i)
            {
                if (!hostHooks_.stepOneFrame(stepDt))
                    return AgentResponse::Fail("step_failed",
                        "Frame step failed at iteration " + std::to_string(i + 1) + ".");
                ++stepped;
                if (timings)
                {
                    const auto* sample = profiler.LatestFrame();
                    if (!sample || (next && sample->frameIndex != next))
                        return AgentResponse::Fail("timing_unavailable",
                            "The host did not profile exactly one frame at step " + std::to_string(stepped) + ".");
                    samples.push_back({sample->frameIndex, sample->frameTimeMs, sample->renderStats});
                    next = sample->frameIndex + 1;
                }
            }
            json result{
                {"stepped_frames", stepped},
                {"dt", stepDt},
                {"simulation", SimulationSnapshotJson(sim.Snapshot())},
            };
            if (timings)
            {
                auto& series = result["frame_timings"] = json::array();
                for (const auto& sample : samples)
                    series.push_back({{"frame_index", sample.index}, {"frame_time_ms", sample.ms},
                        {"draw_calls", sample.render.drawCalls}, {"compute_dispatches", sample.render.computeDispatches},
                        {"gpu_stages", RenderStatsToJson(sample.render).at("gpu_stages")}});
            }
            return AgentResponse::Ok(std::move(result));
        });

    RegisterCommand(
        AgentCommandSpec{
            "sim.set_fixed_dt",
            "sim",
            "Set a fixed timestep (> 0) for realtime frames, or <= 0 to restore wall clock.",
            json{{"type", "object"}, {"required", json::array({"dt"})}, {"properties", json{
                {"dt", json{{"type", "number"}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto it = params.find("dt");
            if (it == params.end() || !it->is_number())
                return AgentResponse::Fail("invalid_params", "Expected a numeric dt.");
            const float dt = it->get<float>();
            if (!std::isfinite(dt) || dt > 1.0f)
                return AgentResponse::Fail("invalid_params", "dt must be finite and <= 1.0.");
            SimulationControl::Get().SetFixedDt(dt);
            return AgentResponse::Ok(SimulationSnapshotJson(SimulationControl::Get().Snapshot()));
        });

    RegisterCommand(
        AgentCommandSpec{
            "sim.set_seed",
            "sim",
            "Set the shared simulation random seed.",
            json{{"type", "object"}, {"required", json::array({"seed"})}, {"properties", json{
                {"seed", json{{"type", "integer"}, {"minimum", 0}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto it = params.find("seed");
            if (it == params.end() || (!it->is_number_unsigned() && !it->is_number_integer()) ||
                (it->is_number_integer() && it->get<std::int64_t>() < 0))
                return AgentResponse::Fail("invalid_params", "Expected a nonnegative integer seed.");
            const auto raw = it->get<std::uint64_t>();
            if (raw > std::numeric_limits<std::uint32_t>::max())
                return AgentResponse::Fail("invalid_params", "seed must fit in uint32.");
            SimulationControl::Get().SetRandomSeed(static_cast<std::uint32_t>(raw));
            BumpRevision("sim.set_seed");
            return AgentResponse::Ok(SimulationSnapshotJson(SimulationControl::Get().Snapshot()));
        });

    RegisterCommand(
        AgentCommandSpec{
            "sim.quit",
            "sim",
            "Request graceful application shutdown.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::ProcessControl,
            false,
        },
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            if (!hostHooks_.requestQuit)
                return AgentResponse::Fail("unavailable", "Host does not support quit requests.");
            hostHooks_.requestQuit();
            return AgentResponse::Ok(json{{"quitting", true}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "capture.screenshot",
            "capture",
            "Capture the current rendered frame to PNG and return basic image statistics.",
            json{{"type", "object"}, {"required", json::array({"output"})}, {"properties", json{
                {"output", json{{"type", "string"}}},
                {"include_ui", json{{"type", "boolean"}}},
            }}},
            AgentPermission::ReadOnly,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!hostHooks_.captureFrame || !hostHooks_.savePng)
                return AgentResponse::Fail("unavailable", "Host does not provide frame capture.");

            const auto outIt = params.find("output");
            if (outIt == params.end() || !outIt->is_string() || outIt->get_ref<const std::string&>().empty())
                return AgentResponse::Fail("invalid_params", "Expected a nonempty output path string.");
            const auto& utf8 = outIt->get_ref<const std::string&>();
            if (utf8.find('\0') != std::string::npos)
                return AgentResponse::Fail("invalid_params", "Output path contains null byte.");

            bool includeUi = false;
            if (const auto uiIt = params.find("include_ui"); uiIt != params.end())
            {
                if (!uiIt->is_boolean())
                    return AgentResponse::Fail("invalid_params", "include_ui must be a boolean.");
                includeUi = uiIt->get<bool>();
            }

            std::error_code pathError;
            const std::filesystem::path outputPath = ResolveAgentOutputPath(utf8, hostHooks_, pathError);
            if (pathError)
                return AgentResponse::Fail("invalid_params", pathError.message());

            if (outputPath.has_parent_path())
            {
                std::filesystem::create_directories(outputPath.parent_path(), pathError);
                if (pathError)
                    return AgentResponse::Fail("io_error", "Failed to create output directory: " + pathError.message());
            }

            FramePixels frame;
            std::string error;
            if (!hostHooks_.captureFrame(frame, includeUi, error))
                return AgentResponse::Fail("capture_failed", error.empty() ? "Frame readback failed." : error);

            // Compute stats BEFORE SaveFramePixelsPng, which swaps RGBA to BGRA in place.
            const json stats = ComputeImageStats(frame);
            const std::uint32_t width = frame.width;
            const std::uint32_t height = frame.height;

            if (!hostHooks_.savePng(frame, outputPath, error))
                return AgentResponse::Fail("save_failed", error.empty() ? "Failed to save PNG." : error);

            return AgentResponse::Ok(json{
                {"output", outputPath.u8string()},
                {"width", width},
                {"height", height},
                {"include_ui", includeUi},
                {"stats", stats},
            });
        });

    RegisterCommand(
        AgentCommandSpec{
            "inspect.list",
            "inspect",
            "List registered runtime inspect nodes.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::ReadOnly,
            false,
        },
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            const auto nodes = ActiveInspectHub().List();
            json list = json::array();
            for (const auto& info : nodes)
                list.push_back(json{{"path", info.path}, {"description", info.description}});
            return AgentResponse::Ok(json{{"count", list.size()}, {"nodes", std::move(list)}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "inspect.get",
            "inspect",
            "Query structured runtime state by dotted or slash-separated path.",
            json{{"type", "object"}, {"properties", json{
                {"path", json{{"type", "string"}}},
            }}},
            AgentPermission::ReadOnly,
            true,
        },
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            std::string path;
            if (const auto it = params.find("path"); it != params.end())
            {
                if (!it->is_string())
                    return AgentResponse::Fail("invalid_params", "path must be a string.");
                path = it->get<std::string>();
            }
            json value;
            std::string error;
            if (!ActiveInspectHub().Query(path, ctx.detail, value, error))
                return AgentResponse::Fail("inspect_path_not_found", error,
                    "Call inspect.list to see available root paths.");
            return AgentResponse::Ok(json{{"path", path}, {"value", std::move(value)}}, ctx.detail);
        });

    RegisterCommand(
        AgentCommandSpec{
            "sim.wait_until",
            "sim",
            "Pause and step simulation until an inspect path satisfies a condition or max_frames expires.",
            json{{"type", "object"}, {"required", json::array({"path", "value"})}, {"properties", json{
                {"path", json{{"type", "string"}}},
                {"op", json{{"type", "string"}, {"enum", json::array({"eq", "neq", "gt", "gte", "lt", "lte", "contains"})}}},
                {"value", json{{"description", "Target value to compare against"}}},
                {"max_frames", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 600}}},
                {"dt", json{{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1.0}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            const auto pathIt = params.find("path");
            const auto expectedIt = params.find("value");
            if (pathIt == params.end() || !pathIt->is_string() || pathIt->get_ref<const std::string&>().empty())
                return AgentResponse::Fail("invalid_params", "Expected a nonempty path string.");
            if (expectedIt == params.end())
                return AgentResponse::Fail("invalid_params", "Expected a value field.");

            std::string op = "eq";
            if (const auto opIt = params.find("op"); opIt != params.end())
            {
                if (!opIt->is_string())
                    return AgentResponse::Fail("invalid_params", "op must be a string.");
                op = opIt->get<std::string>();
                if (op != "eq" && op != "neq" && op != "gt" && op != "gte" &&
                    op != "lt" && op != "lte" && op != "contains")
                    return AgentResponse::Fail("invalid_params", "Unsupported op: " + op);
            }

            int maxFrames = 120;
            if (const auto it = params.find("max_frames"); it != params.end())
            {
                if (!it->is_number_integer() && !it->is_number_unsigned())
                    return AgentResponse::Fail("invalid_params", "max_frames must be an integer between 1 and 600.");
                const auto v = it->get<std::int64_t>();
                if (v < 1 || v > 600)
                    return AgentResponse::Fail("invalid_params", "max_frames must be between 1 and 600.");
                maxFrames = static_cast<int>(v);
            }

            float requestedDt = 0.0f;
            if (const auto it = params.find("dt"); it != params.end())
            {
                if (!it->is_number())
                    return AgentResponse::Fail("invalid_params", "dt must be a number in (0, 1.0].");
                requestedDt = it->get<float>();
                if (!std::isfinite(requestedDt) || requestedDt <= 0.0f || requestedDt > 1.0f)
                    return AgentResponse::Fail("invalid_params", "dt must be finite and in (0, 1.0].");
            }

            const std::string& path = pathIt->get_ref<const std::string&>();
            SimulationControl& sim = SimulationControl::Get();
            sim.Pause();
            const float stepDt = sim.ComputeStepDt(requestedDt);

            InspectHub& hub = ActiveInspectHub();
            json actual;
            std::string error;
            if (!hub.Query(path, ctx.detail, actual, error))
                return AgentResponse::Fail("inspect_path_not_found", error);

            bool matched = EvaluateCondition(actual, op, *expectedIt);
            int waited = 0;
            while (!matched && waited < maxFrames)
            {
                if (!hostHooks_.stepOneFrame)
                    return AgentResponse::Fail("unavailable", "Host does not provide frame stepping.");
                if (!hostHooks_.stepOneFrame(stepDt))
                    return AgentResponse::Fail("step_failed", "Frame step failed during sim.wait_until.");
                ++waited;
                if (!hub.Query(path, ctx.detail, actual, error))
                    return AgentResponse::Fail("inspect_path_not_found", error);
                matched = EvaluateCondition(actual, op, *expectedIt);
            }

            return AgentResponse::Ok(json{
                {"matched", matched},
                {"frames_waited", waited},
                {"path", path},
                {"op", op},
                {"expected", *expectedIt},
                {"actual", std::move(actual)},
                {"simulation", SimulationSnapshotJson(sim.Snapshot())},
            });
        });

    RegisterCommand(
        AgentCommandSpec{
            "sim.checkpoint_save",
            "sim",
            "Save a named checkpoint across all registered checkpoint domains.",
            json{{"type", "object"}, {"required", json::array({"id"})}, {"properties", json{
                {"id", json{{"type", "string"}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto idIt = params.find("id");
            if (idIt == params.end() || !idIt->is_string() || idIt->get_ref<const std::string&>().empty())
                return AgentResponse::Fail("invalid_params", "Expected a nonempty checkpoint id string.");
            json summary;
            std::string error;
            if (!ActiveCheckpoints().Save(idIt->get_ref<const std::string&>(),
                    SimulationControl::Get().FrameIndex(), revision_, summary, error))
                return AgentResponse::Fail("checkpoint_failed", error);
            return AgentResponse::Ok(std::move(summary));
        });

    RegisterCommand(
        AgentCommandSpec{
            "sim.checkpoint_restore",
            "sim",
            "Restore a previously saved named checkpoint.",
            json{{"type", "object"}, {"required", json::array({"id"})}, {"properties", json{
                {"id", json{{"type", "string"}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto idIt = params.find("id");
            if (idIt == params.end() || !idIt->is_string() || idIt->get_ref<const std::string&>().empty())
                return AgentResponse::Fail("invalid_params", "Expected a nonempty checkpoint id string.");
            json summary;
            std::string error;
            if (!ActiveCheckpoints().Restore(idIt->get_ref<const std::string&>(), summary, error))
                return AgentResponse::Fail("checkpoint_not_found", error);
            BumpRevision("sim.checkpoint_restore");
            return AgentResponse::Ok(std::move(summary));
        });

    RegisterCommand(
        AgentCommandSpec{
            "sim.checkpoint_list",
            "sim",
            "List saved checkpoints.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::ReadOnly,
            false,
        },
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            json items = ActiveCheckpoints().List();
            return AgentResponse::Ok(json{{"count", items.size()}, {"checkpoints", std::move(items)}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.key_tap",
            "input",
            "Schedule a 1-frame key tap (down on frame N, up on frame N+1).",
            json{{"type", "object"}, {"required", json::array({"key"})}, {"properties", json{
                {"key", json{{"type", "string"}}},
                {"delay_frames", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 600}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto keyIt = params.find("key");
            if (keyIt == params.end() || !keyIt->is_string())
                return AgentResponse::Fail("invalid_params", "Expected a key name string.");
            unsigned int code = 0;
            if (!ParseKeyCodeName(keyIt->get_ref<const std::string&>(), code))
                return AgentResponse::Fail("invalid_key", "Unknown key name: " + keyIt->get_ref<const std::string&>());
            int delay = 0;
            if (!ParseDelayFrames(params, delay))
                return AgentResponse::Fail("invalid_params", "delay_frames must be an integer in [0, 600].");
            ActiveInputInjector().ScheduleKeyTap(code, delay);
            return AgentResponse::Ok(json{{"key", *keyIt}, {"key_code", code}, {"delay_frames", delay}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.key_hold",
            "input",
            "Schedule holding a key for N frames.",
            json{{"type", "object"}, {"required", json::array({"key"})}, {"properties", json{
                {"key", json{{"type", "string"}}},
                {"frames", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 600}}},
                {"delay_frames", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 600}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto keyIt = params.find("key");
            if (keyIt == params.end() || !keyIt->is_string())
                return AgentResponse::Fail("invalid_params", "Expected a key name string.");
            unsigned int code = 0;
            if (!ParseKeyCodeName(keyIt->get_ref<const std::string&>(), code))
                return AgentResponse::Fail("invalid_key", "Unknown key name: " + keyIt->get_ref<const std::string&>());
            int frames = 1;
            if (const auto it = params.find("frames"); it != params.end())
            {
                if (!it->is_number_integer() && !it->is_number_unsigned())
                    return AgentResponse::Fail("invalid_params", "frames must be an integer in [1, 600].");
                const auto v = it->get<std::int64_t>();
                if (v < 1 || v > 600)
                    return AgentResponse::Fail("invalid_params", "frames must be in [1, 600].");
                frames = static_cast<int>(v);
            }
            int delay = 0;
            if (!ParseDelayFrames(params, delay))
                return AgentResponse::Fail("invalid_params", "delay_frames must be an integer in [0, 600].");
            ActiveInputInjector().ScheduleKeyHold(code, frames, delay);
            return AgentResponse::Ok(json{{"key", *keyIt}, {"key_code", code}, {"frames", frames}, {"delay_frames", delay}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.mouse_move",
            "input",
            "Schedule a mouse move event in pixel or normalized [0..1] coordinates.",
            json{{"type", "object"}, {"required", json::array({"x", "y"})}, {"properties", json{
                {"x", json{{"type", "number"}}},
                {"y", json{{"type", "number"}}},
                {"normalized", json{{"type", "boolean"}}},
                {"delay_frames", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 600}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto xIt = params.find("x");
            const auto yIt = params.find("y");
            if (xIt == params.end() || !xIt->is_number() || yIt == params.end() || !yIt->is_number())
                return AgentResponse::Fail("invalid_params", "Expected numeric x and y.");
            const bool normalized = params.value("normalized", false);
            int delay = 0;
            if (!ParseDelayFrames(params, delay))
                return AgentResponse::Fail("invalid_params", "delay_frames must be an integer in [0, 600].");
            const auto [px, py] = ResolvePointerCoord(xIt->get<double>(), yIt->get<double>(), normalized, hostHooks_);
            ActiveInputInjector().ScheduleMouseMove(px, py, delay);
            return AgentResponse::Ok(json{{"x", px}, {"y", py}, {"delay_frames", delay}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.mouse_button",
            "input",
            "Schedule a mouse button down/up event.",
            json{{"type", "object"}, {"required", json::array({"button", "down", "x", "y"})}, {"properties", json{
                {"button", json{{"type", "string"}, {"enum", json::array({"left", "right", "middle"})}}},
                {"down", json{{"type", "boolean"}}},
                {"x", json{{"type", "number"}}},
                {"y", json{{"type", "number"}}},
                {"normalized", json{{"type", "boolean"}}},
                {"delay_frames", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 600}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            int button = 0;
            if (!params.contains("button") || !ParseMouseButton(params["button"], button))
                return AgentResponse::Fail("invalid_params", "Expected button left, right, or middle.");
            if (!params.contains("down") || !params["down"].is_boolean())
                return AgentResponse::Fail("invalid_params", "Expected boolean down.");
            if (!params.contains("x") || !params["x"].is_number() || !params.contains("y") || !params["y"].is_number())
                return AgentResponse::Fail("invalid_params", "Expected numeric x and y.");
            int delay = 0;
            if (!ParseDelayFrames(params, delay))
                return AgentResponse::Fail("invalid_params", "delay_frames must be an integer in [0, 600].");
            const bool normalized = params.value("normalized", false);
            const auto [px, py] = ResolvePointerCoord(params["x"].get<double>(), params["y"].get<double>(), normalized, hostHooks_);
            ActiveInputInjector().ScheduleMouseButton(button, params["down"].get<bool>(), px, py, delay);
            return AgentResponse::Ok(json{{"button", params["button"]}, {"down", params["down"]}, {"x", px}, {"y", py}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.mouse_drag",
            "input",
            "Schedule a multi-frame mouse drag from [x0, y0] to [x1, y1].",
            json{{"type", "object"}, {"required", json::array({"from", "to"})}, {"properties", json{
                {"button", json{{"type", "string"}, {"enum", json::array({"left", "right", "middle"})}}},
                {"from", json{{"type", "array"}, {"minItems", 2}, {"maxItems", 2}}},
                {"to", json{{"type", "array"}, {"minItems", 2}, {"maxItems", 2}}},
                {"frames", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 300}}},
                {"normalized", json{{"type", "boolean"}}},
                {"delay_frames", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 600}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            int button = 0;
            if (const auto it = params.find("button"); it != params.end() && !ParseMouseButton(*it, button))
                return AgentResponse::Fail("invalid_params", "Expected button left, right, or middle.");
            const auto fromIt = params.find("from");
            const auto toIt = params.find("to");
            if (fromIt == params.end() || !fromIt->is_array() || fromIt->size() != 2 ||
                !(*fromIt)[0].is_number() || !(*fromIt)[1].is_number() ||
                toIt == params.end() || !toIt->is_array() || toIt->size() != 2 ||
                !(*toIt)[0].is_number() || !(*toIt)[1].is_number())
                return AgentResponse::Fail("invalid_params", "Expected from/to as [x, y] numeric arrays.");

            int frames = 10;
            if (const auto it = params.find("frames"); it != params.end())
            {
                if (!it->is_number_integer() && !it->is_number_unsigned())
                    return AgentResponse::Fail("invalid_params", "frames must be an integer in [1, 300].");
                const auto v = it->get<std::int64_t>();
                if (v < 1 || v > 300)
                    return AgentResponse::Fail("invalid_params", "frames must be in [1, 300].");
                frames = static_cast<int>(v);
            }
            int delay = 0;
            if (!ParseDelayFrames(params, delay))
                return AgentResponse::Fail("invalid_params", "delay_frames must be an integer in [0, 600].");
            const bool normalized = params.value("normalized", false);
            const auto [x0, y0] = ResolvePointerCoord((*fromIt)[0].get<double>(), (*fromIt)[1].get<double>(), normalized, hostHooks_);
            const auto [x1, y1] = ResolvePointerCoord((*toIt)[0].get<double>(), (*toIt)[1].get<double>(), normalized, hostHooks_);
            ActiveInputInjector().ScheduleMouseDrag(button, x0, y0, x1, y1, frames, delay);
            return AgentResponse::Ok(json{
                {"from", json::array({x0, y0})},
                {"to", json::array({x1, y1})},
                {"frames", frames},
                {"delay_frames", delay},
            });
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.mouse_wheel",
            "input",
            "Schedule a mouse wheel scroll event.",
            json{{"type", "object"}, {"required", json::array({"steps"})}, {"properties", json{
                {"steps", json{{"type", "number"}}},
                {"x", json{{"type", "number"}}},
                {"y", json{{"type", "number"}}},
                {"normalized", json{{"type", "boolean"}}},
                {"delay_frames", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 600}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("steps") || !params["steps"].is_number())
                return AgentResponse::Fail("invalid_params", "Expected numeric steps.");
            const bool normalized = params.value("normalized", false);
            const double rawX = params.value("x", 0.0);
            const double rawY = params.value("y", 0.0);
            int delay = 0;
            if (!ParseDelayFrames(params, delay))
                return AgentResponse::Fail("invalid_params", "delay_frames must be an integer in [0, 600].");
            const auto [px, py] = ResolvePointerCoord(rawX, rawY, normalized, hostHooks_);
            const float steps = params["steps"].get<float>();
            ActiveInputInjector().ScheduleMouseWheel(steps, px, py, delay);
            return AgentResponse::Ok(json{{"steps", steps}, {"x", px}, {"y", py}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.touch_tap",
            "input",
            "Schedule a 1-frame touch tap (down on frame N, up on frame N+1).",
            json{{"type", "object"}, {"required", json::array({"x", "y"})}, {"properties", json{
                {"x", json{{"type", "number"}}},
                {"y", json{{"type", "number"}}},
                {"pointer_id", json{{"type", "integer"}}},
                {"normalized", json{{"type", "boolean"}}},
                {"delay_frames", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 600}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!params.contains("x") || !params["x"].is_number() ||
                !params.contains("y") || !params["y"].is_number())
                return AgentResponse::Fail("invalid_params", "Expected numeric x and y.");
            const int pointerId = params.value("pointer_id", 0);
            const bool normalized = params.value("normalized", false);
            int delay = 0;
            if (!ParseDelayFrames(params, delay))
                return AgentResponse::Fail("invalid_params", "delay_frames must be an integer in [0, 600].");
            const auto [px, py] = ResolvePointerCoord(params["x"].get<double>(), params["y"].get<double>(), normalized, hostHooks_);
            ActiveInputInjector().ScheduleTouchTap(px, py, pointerId, delay);
            return AgentResponse::Ok(json{{"x", px}, {"y", py}, {"pointer_id", pointerId}, {"delay_frames", delay}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.touch_drag",
            "input",
            "Schedule a multi-frame single-finger touch drag from [x0, y0] to [x1, y1].",
            json{{"type", "object"}, {"required", json::array({"from", "to"})}, {"properties", json{
                {"from", json{{"type", "array"}, {"minItems", 2}, {"maxItems", 2}}},
                {"to", json{{"type", "array"}, {"minItems", 2}, {"maxItems", 2}}},
                {"frames", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 300}}},
                {"pointer_id", json{{"type", "integer"}}},
                {"normalized", json{{"type", "boolean"}}},
                {"delay_frames", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 600}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto fromIt = params.find("from");
            const auto toIt = params.find("to");
            if (fromIt == params.end() || !fromIt->is_array() || fromIt->size() != 2 ||
                !(*fromIt)[0].is_number() || !(*fromIt)[1].is_number() ||
                toIt == params.end() || !toIt->is_array() || toIt->size() != 2 ||
                !(*toIt)[0].is_number() || !(*toIt)[1].is_number())
                return AgentResponse::Fail("invalid_params", "Expected from/to as [x, y] numeric arrays.");
            int frames = 10;
            if (const auto it = params.find("frames"); it != params.end())
            {
                if (!it->is_number_integer() && !it->is_number_unsigned())
                    return AgentResponse::Fail("invalid_params", "frames must be an integer in [1, 300].");
                const auto v = it->get<std::int64_t>();
                if (v < 1 || v > 300)
                    return AgentResponse::Fail("invalid_params", "frames must be in [1, 300].");
                frames = static_cast<int>(v);
            }
            const int pointerId = params.value("pointer_id", 0);
            int delay = 0;
            if (!ParseDelayFrames(params, delay))
                return AgentResponse::Fail("invalid_params", "delay_frames must be an integer in [0, 600].");
            const bool normalized = params.value("normalized", false);
            const auto [x0, y0] = ResolvePointerCoord((*fromIt)[0].get<double>(), (*fromIt)[1].get<double>(), normalized, hostHooks_);
            const auto [x1, y1] = ResolvePointerCoord((*toIt)[0].get<double>(), (*toIt)[1].get<double>(), normalized, hostHooks_);
            ActiveInputInjector().ScheduleTouchDrag(x0, y0, x1, y1, frames, pointerId, delay);
            return AgentResponse::Ok(json{
                {"from", json::array({x0, y0})},
                {"to", json::array({x1, y1})},
                {"frames", frames},
                {"pointer_id", pointerId},
                {"delay_frames", delay},
            });
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.touch_pinch",
            "input",
            "Schedule a multi-frame two-finger pinch gesture around center [cx, cy].",
            json{{"type", "object"}, {"required", json::array({"center", "start_distance", "end_distance"})}, {"properties", json{
                {"center", json{{"type", "array"}, {"minItems", 2}, {"maxItems", 2}}},
                {"start_distance", json{{"type", "number"}, {"exclusiveMinimum", 0}}},
                {"end_distance", json{{"type", "number"}, {"exclusiveMinimum", 0}}},
                {"frames", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 300}}},
                {"normalized", json{{"type", "boolean"}}},
                {"delay_frames", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 600}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto centerIt = params.find("center");
            if (centerIt == params.end() || !centerIt->is_array() || centerIt->size() != 2 ||
                !(*centerIt)[0].is_number() || !(*centerIt)[1].is_number() ||
                !params.contains("start_distance") || !params["start_distance"].is_number() ||
                !params.contains("end_distance") || !params["end_distance"].is_number())
                return AgentResponse::Fail("invalid_params", "Expected center [cx, cy] and positive start_distance/end_distance.");
            const double rawStart = params["start_distance"].get<double>();
            const double rawEnd = params["end_distance"].get<double>();
            if (!std::isfinite(rawStart) || rawStart <= 0.0 || !std::isfinite(rawEnd) || rawEnd <= 0.0)
                return AgentResponse::Fail("invalid_params", "start_distance and end_distance must be > 0.");
            int frames = 12;
            if (const auto it = params.find("frames"); it != params.end())
            {
                if (!it->is_number_integer() && !it->is_number_unsigned())
                    return AgentResponse::Fail("invalid_params", "frames must be an integer in [1, 300].");
                const auto v = it->get<std::int64_t>();
                if (v < 1 || v > 300)
                    return AgentResponse::Fail("invalid_params", "frames must be in [1, 300].");
                frames = static_cast<int>(v);
            }
            int delay = 0;
            if (!ParseDelayFrames(params, delay))
                return AgentResponse::Fail("invalid_params", "delay_frames must be an integer in [0, 600].");
            const bool normalized = params.value("normalized", false);
            const auto [cx, cy] = ResolvePointerCoord((*centerIt)[0].get<double>(), (*centerIt)[1].get<double>(), normalized, hostHooks_);
            double distScale = 1.0;
            if (normalized)
            {
                int w = 1280;
                int h = 720;
                if (hostHooks_.queryViewportSize)
                {
                    const auto sz = hostHooks_.queryViewportSize();
                    if (sz.first > 0 && sz.second > 0)
                    {
                        w = sz.first;
                        h = sz.second;
                    }
                }
                distScale = static_cast<double>(std::min(w, h));
            }
            const int startDist = std::max(1, static_cast<int>(std::lround(rawStart * distScale)));
            const int endDist = std::max(1, static_cast<int>(std::lround(rawEnd * distScale)));
            ActiveInputInjector().ScheduleTouchPinch(cx, cy, startDist, endDist, frames, delay);
            return AgentResponse::Ok(json{
                {"center", json::array({cx, cy})},
                {"start_distance", startDist},
                {"end_distance", endDist},
                {"frames", frames},
                {"delay_frames", delay},
            });
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.clear",
            "input",
            "Clear all pending injected input events and release held keys/buttons.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            ActiveInputInjector().Clear(ActiveEventDispatcher());
            return AgentResponse::Ok(json{{"cleared", true}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.record_start",
            "input",
            "Start recording dispatched key and mouse events.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            ActiveInputInjector().StartRecording(ActiveEventDispatcher());
            return AgentResponse::Ok(json{{"recording", true}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.record_stop",
            "input",
            "Stop input recording and return captured events.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json&, const AgentRequestContext&) -> AgentResponse {
            const auto events = ActiveInputInjector().StopRecording(ActiveEventDispatcher());
            json out = json::array();
            for (const auto& ev : events)
                out.push_back(RecordedEventToJson(ev));
            return AgentResponse::Ok(json{{"count", out.size()}, {"events", std::move(out)}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "input.replay",
            "input",
            "Replay a list of previously recorded input events.",
            json{{"type", "object"}, {"required", json::array({"events"})}, {"properties", json{
                {"events", json{{"type", "array"}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto it = params.find("events");
            if (it == params.end() || !it->is_array())
                return AgentResponse::Fail("invalid_params", "Expected events JSON array.");
            std::vector<RecordedInputEvent> parsed;
            parsed.reserve(it->size());
            for (const auto& item : *it)
            {
                RecordedInputEvent ev;
                if (!RecordedEventFromJson(item, ev))
                    return AgentResponse::Fail("invalid_params", "Invalid recorded input event entry.");
                parsed.push_back(std::move(ev));
            }
            ActiveInputInjector().Replay(parsed);
            return AgentResponse::Ok(json{{"scheduled", parsed.size()}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "rhi.capture_frame",
            "rhi",
            "Capture a structured RHI frame model (passes, draws, dispatches, resources).",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::ReadOnly,
            true,
        },
        [this](const json&, const AgentRequestContext& ctx) -> AgentResponse {
            if (!hostHooks_.renderDiagnosticFrame)
                return AgentResponse::Fail("unavailable", "Host does not provide diagnostic frame rendering.");
            const json host = hostHooks_.queryHostInfo ? hostHooks_.queryHostInfo() : json::object();
            const std::string rendererName = host.value("renderer", std::string("unknown"));

            RhiDebugTracker& tracker = RhiDebugTracker::Get();
            tracker.BeginFrameCapture(SimulationControl::Get().FrameIndex(), rendererName);
            std::string error;
            const bool ok = hostHooks_.renderDiagnosticFrame(error);
            tracker.EndFrameCapture();
            if (!ok)
                return AgentResponse::Fail("capture_failed", error.empty() ? "Diagnostic frame failed." : error);

            bool truncated = false;
            std::vector<std::string> omitted;
            json data = tracker.FrameToJson(ctx.detail, truncated, omitted);
            return AgentResponse::Ok(std::move(data), ctx.detail, truncated, std::move(omitted));
        });

    RegisterCommand(
        AgentCommandSpec{
            "rhi.list_passes",
            "rhi",
            "List passes from the most recent rhi.capture_frame.",
            json{{"type", "object"}, {"properties", json::object()}},
            AgentPermission::ReadOnly,
            false,
        },
        [](const json&, const AgentRequestContext&) -> AgentResponse {
            json passes = RhiDebugTracker::Get().PassesToJson();
            return AgentResponse::Ok(json{{"count", passes.size()}, {"passes", std::move(passes)}});
        });

    RegisterCommand(
        AgentCommandSpec{
            "rhi.inspect_work",
            "rhi",
            "Inspect a single draw or compute dispatch record from the last captured RHI frame.",
            json{{"type", "object"}, {"required", json::array({"work_index"})}, {"properties", json{
                {"work_index", json{{"type", "integer"}, {"minimum", 0}}},
            }}},
            AgentPermission::ReadOnly,
            false,
        },
        [](const json& params, const AgentRequestContext&) -> AgentResponse {
            const auto it = params.find("work_index");
            if (it == params.end() || (!it->is_number_integer() && !it->is_number_unsigned()))
                return AgentResponse::Fail("invalid_params", "Expected nonnegative integer work_index.");
            const int idx = it->get<int>();
            json work;
            if (!RhiDebugTracker::Get().WorkToJson(idx, work))
                return AgentResponse::Fail("not_found", "Unknown work_index: " + std::to_string(idx),
                    "Call rhi.capture_frame first.");
            return AgentResponse::Ok(std::move(work));
        });

    RegisterCommand(
        AgentCommandSpec{
            "rhi.dump_pass_target",
            "rhi",
            "Re-render a diagnostic frame and save the specified pass color/depth target to PNG.",
            json{{"type", "object"}, {"required", json::array({"pass_index", "output"})}, {"properties", json{
                {"pass_index", json{{"type", "integer"}, {"minimum", 0}}},
                {"attachment", json{{"type", "string"}, {"enum", json::array({"color", "depth"})}}},
                {"output", json{{"type", "string"}}},
            }}},
            AgentPermission::ReadOnly,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!hostHooks_.renderDiagnosticFrame || !hostHooks_.savePng)
                return AgentResponse::Fail("unavailable", "Host does not provide diagnostic render/PNG save.");
            const auto passIt = params.find("pass_index");
            const auto outIt = params.find("output");
            if (passIt == params.end() || (!passIt->is_number_integer() && !passIt->is_number_unsigned()))
                return AgentResponse::Fail("invalid_params", "Expected integer pass_index.");
            if (outIt == params.end() || !outIt->is_string() || outIt->get_ref<const std::string&>().empty())
                return AgentResponse::Fail("invalid_params", "Expected nonempty output path.");
            const int passIndex = passIt->get<int>();
            const std::string attachment = params.value("attachment", std::string("color"));
            if (attachment != "color" && attachment != "depth")
                return AgentResponse::Fail("invalid_params", "attachment must be color or depth.");

            std::error_code pathError;
            const std::filesystem::path outputPath = ResolveAgentOutputPath(
                outIt->get_ref<const std::string&>(), hostHooks_, pathError);
            if (pathError)
                return AgentResponse::Fail("invalid_params", pathError.message());
            if (outputPath.has_parent_path())
            {
                std::filesystem::create_directories(outputPath.parent_path(), pathError);
                if (pathError)
                    return AgentResponse::Fail("io_error", pathError.message());
            }

            const json host = hostHooks_.queryHostInfo ? hostHooks_.queryHostInfo() : json::object();
            const std::string rendererName = host.value("renderer", std::string("unknown"));

            RhiDebugTracker& tracker = RhiDebugTracker::Get();
            tracker.BeginFrameCapture(SimulationControl::Get().FrameIndex(), rendererName);
            tracker.RequestPassTargetReadback(passIndex, attachment);
            std::string error;
            const bool ok = hostHooks_.renderDiagnosticFrame(error);
            if (ok && GRenderDevice)
                tracker.FlushPendingReadback(*GRenderDevice);
            tracker.EndFrameCapture();
            if (!ok)
                return AgentResponse::Fail("capture_failed", error.empty() ? "Diagnostic frame failed." : error);

            const auto& cap = tracker.LastTargetCapture();
            if (!cap.captured)
                return AgentResponse::Fail("readback_failed",
                    cap.error.empty() ? "Pass target was not captured." : cap.error);

            FramePixels rgba;
            json stats;
            if (!ConvertRawTargetToRgba8(cap.rawBytes, cap.width, cap.height, cap.format, rgba, &stats))
                return AgentResponse::Fail("convert_failed", "Failed to convert pass target pixels to RGBA8.");
            if (!hostHooks_.savePng(rgba, outputPath, error))
                return AgentResponse::Fail("save_failed", error.empty() ? "Failed to save PNG." : error);

            return AgentResponse::Ok(json{
                {"pass_index", cap.passIndex},
                {"pass_name", cap.passName},
                {"attachment", cap.attachment},
                {"width", cap.width},
                {"height", cap.height},
                {"format", SurfaceFormatName(cap.format)},
                {"output", outputPath.u8string()},
                {"stats", std::move(stats)},
            });
        });

    RegisterCommand(
        AgentCommandSpec{
            "rhi.pick_pixel",
            "rhi",
            "Read the raw RGBA/depth float value of a pixel from a pass render target.",
            json{{"type", "object"}, {"required", json::array({"pass_index", "x", "y"})}, {"properties", json{
                {"pass_index", json{{"type", "integer"}, {"minimum", 0}}},
                {"attachment", json{{"type", "string"}, {"enum", json::array({"color", "depth"})}}},
                {"x", json{{"type", "integer"}, {"minimum", 0}}},
                {"y", json{{"type", "integer"}, {"minimum", 0}}},
            }}},
            AgentPermission::ReadOnly,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!hostHooks_.renderDiagnosticFrame)
                return AgentResponse::Fail("unavailable", "Host does not provide diagnostic frame rendering.");
            if (!params.contains("pass_index") || !params["pass_index"].is_number_integer() ||
                !params.contains("x") || !params["x"].is_number_integer() ||
                !params.contains("y") || !params["y"].is_number_integer())
                return AgentResponse::Fail("invalid_params", "Expected integer pass_index, x, y.");

            const int passIndex = params["pass_index"].get<int>();
            const int x = params["x"].get<int>();
            const int y = params["y"].get<int>();
            const std::string attachment = params.value("attachment", std::string("color"));
            if (x < 0 || y < 0 || (attachment != "color" && attachment != "depth"))
                return AgentResponse::Fail("invalid_params", "Invalid coordinates or attachment.");

            const json host = hostHooks_.queryHostInfo ? hostHooks_.queryHostInfo() : json::object();
            const std::string rendererName = host.value("renderer", std::string("unknown"));

            RhiDebugTracker& tracker = RhiDebugTracker::Get();
            tracker.BeginFrameCapture(SimulationControl::Get().FrameIndex(), rendererName);
            tracker.RequestPassTargetReadback(passIndex, attachment);
            std::string error;
            const bool ok = hostHooks_.renderDiagnosticFrame(error);
            if (ok && GRenderDevice)
                tracker.FlushPendingReadback(*GRenderDevice);
            tracker.EndFrameCapture();
            if (!ok)
                return AgentResponse::Fail("capture_failed", error.empty() ? "Diagnostic frame failed." : error);

            const auto& cap = tracker.LastTargetCapture();
            if (!cap.captured)
                return AgentResponse::Fail("readback_failed",
                    cap.error.empty() ? "Pass target was not captured." : cap.error);

            std::array<float, 4> rgba{};
            if (!SampleRawTargetPixel(cap.rawBytes, cap.width, cap.height, cap.format,
                    static_cast<uint>(x), static_cast<uint>(y), rgba))
                return AgentResponse::Fail("out_of_bounds", "Pixel coordinate out of bounds or unsupported format.");

            return AgentResponse::Ok(json{
                {"pass_index", cap.passIndex},
                {"pass_name", cap.passName},
                {"attachment", cap.attachment},
                {"width", cap.width},
                {"height", cap.height},
                {"format", SurfaceFormatName(cap.format)},
                {"x", x},
                {"y", y},
                {"rgba", json::array({rgba[0], rgba[1], rgba[2], rgba[3]})},
            });
        });

    RegisterCommand(
        AgentCommandSpec{
            "asset.validate",
            "asset",
            "Validate a scene_preset or texture_graph JSON asset offline.",
            json{{"type", "object"}, {"required", json::array({"kind"})}, {"properties", json{
                {"kind", json{{"type", "string"}, {"enum", json::array({"scene_preset", "texture_graph"})}}},
                {"path", json{{"type", "string"}}},
                {"document", json{{"type", "object"}}},
                {"tileable", json{{"type", "boolean"}}},
            }}},
            AgentPermission::ReadOnly,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!hostHooks_.validateAsset)
                return AgentResponse::Fail("unavailable", "Host does not provide asset validation.");
            const auto kindIt = params.find("kind");
            if (kindIt == params.end() || !kindIt->is_string())
                return AgentResponse::Fail("invalid_params", "Expected kind string.");
            const std::string& kind = kindIt->get_ref<const std::string&>();
            const bool tileable = params.value("tileable", false);

            std::filesystem::path baseDir;
            std::string rawText;
            json doc;
            if (const auto docIt = params.find("document"); docIt != params.end())
            {
                if (!docIt->is_object())
                    return AgentResponse::Fail("invalid_params", "document must be a JSON object.");
                doc = *docIt;
                rawText = doc.dump();
            }
            else if (const auto pathIt = params.find("path"); pathIt != params.end() && pathIt->is_string())
            {
                const std::filesystem::path p = std::filesystem::u8path(pathIt->get_ref<const std::string&>());
                std::ifstream f(p, std::ios::binary);
                if (!f)
                    return AgentResponse::Fail("io_error", "Could not open file: " + p.u8string());
                std::ostringstream ss;
                ss << f.rdbuf();
                rawText = ss.str();
                doc = json::parse(rawText, nullptr, false);
                if (!doc.is_object())
                    return AgentResponse::Fail("invalid_json", "File is not a valid JSON object.");
                baseDir = p.parent_path();
            }
            else
            {
                return AgentResponse::Fail("invalid_params", "Provide either document or path.");
            }

            return AgentResponse::Ok(hostHooks_.validateAsset(kind, doc, rawText, baseDir, tileable));
        });

    RegisterCommand(
        AgentCommandSpec{
            "asset.patch",
            "asset",
            "Apply validated JSON patch operations to an asset file with dry-run and rollback token.",
            json{{"type", "object"}, {"required", json::array({"path", "kind", "ops"})}, {"properties", json{
                {"path", json{{"type", "string"}}},
                {"kind", json{{"type", "string"}}},
                {"ops", json{{"type", "array"}}},
                {"dry_run", json{{"type", "boolean"}}},
            }}},
            AgentPermission::AssetPersist,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!hostHooks_.patchAsset)
                return AgentResponse::Fail("unavailable", "Host does not provide asset patching.");
            if (!params.contains("path") || !params["path"].is_string() ||
                !params.contains("kind") || !params["kind"].is_string() ||
                !params.contains("ops") || !params["ops"].is_array())
                return AgentResponse::Fail("invalid_params", "Expected path, kind, and ops array.");

            const std::filesystem::path filePath = std::filesystem::u8path(params["path"].get_ref<const std::string&>());
            const bool dryRun = params.value("dry_run", true);
            json result;
            std::string error;
            if (!hostHooks_.patchAsset(filePath, params["kind"].get_ref<const std::string&>(),
                    params["ops"], dryRun, result, error))
                return AgentResponse::Fail("patch_failed", error, "", result);
            if (!dryRun)
                BumpRevision("asset.patch");
            return AgentResponse::Ok(std::move(result));
        });

    RegisterCommand(
        AgentCommandSpec{
            "asset.rollback",
            "asset",
            "Rollback a previously applied asset.patch using its token.",
            json{{"type", "object"}, {"required", json::array({"token"})}, {"properties", json{
                {"token", json{{"type", "string"}}},
            }}},
            AgentPermission::AssetPersist,
            false,
        },
        [this](const json& params, const AgentRequestContext&) -> AgentResponse {
            if (!hostHooks_.rollbackAsset)
                return AgentResponse::Fail("unavailable", "Host does not provide asset rollback.");
            if (!params.contains("token") || !params["token"].is_string())
                return AgentResponse::Fail("invalid_params", "Expected rollback token string.");
            json result;
            std::string error;
            if (!hostHooks_.rollbackAsset(params["token"].get_ref<const std::string&>(), result, error))
                return AgentResponse::Fail("rollback_failed", error);
            BumpRevision("asset.rollback");
            return AgentResponse::Ok(std::move(result));
        });

    RegisterCommand(
        AgentCommandSpec{
            "asset.summary",
            "asset",
            "Summarize mounted scanned asset libraries by category, biome, scale class, and GPU compressed format support.",
            json{{"type", "object"}, {"properties", json{
                {"biome", json{{"type", "string"}}},
            }}},
            AgentPermission::ReadOnly,
            false,
        },
        [](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            std::string biome;
            if (params.contains("biome"))
            {
                if (!params["biome"].is_string())
                    return AgentResponse::Fail("invalid_params", "'biome' must be a string.");
                biome = params["biome"].get<std::string>();
            }
            json result = AssetCatalog::Global().Summary(biome);
            json compressed = json::array();
            if (GRenderDevice)
            {
                if (GRenderDevice->SupportsTextureFormat(Surface::FMT_BC1_SRGB) &&
                    GRenderDevice->SupportsTextureFormat(Surface::FMT_BC1_UNORM))
                    compressed.push_back("bc1");
                if (GRenderDevice->SupportsTextureFormat(Surface::FMT_BC4_UNORM))
                    compressed.push_back("bc4");
                if (GRenderDevice->SupportsTextureFormat(Surface::FMT_BC5_UNORM))
                    compressed.push_back("bc5");
                if (GRenderDevice->SupportsTextureFormat(Surface::FMT_BC7_SRGB) &&
                    GRenderDevice->SupportsTextureFormat(Surface::FMT_BC7_UNORM))
                    compressed.push_back("bc7");
                if (GRenderDevice->SupportsTextureFormat(Surface::FMT_ASTC_4x4_SRGB))
                    compressed.push_back("astc_4x4");
            }
            result["compressed_textures"] = std::move(compressed);
            return AgentResponse::Ok(std::move(result), ctx.detail);
        });

    RegisterCommand(
        AgentCommandSpec{
            "asset.search",
            "asset",
            "Search mounted scanned assets by keyword, category, biome, tags, physical size, triangle budget, or shading model.",
            json{{"type", "object"}, {"properties", json{
                {"query", json{{"type", "string"}}},
                {"category", json{{"type", "string"}}},
                {"subcategory", json{{"type", "string"}}},
                {"biome", json{{"type", "string"}}},
                {"tags", json{{"type", "array"}, {"items", json{{"type", "string"}}}}},
                {"min_size_m", json{{"type", "number"}}},
                {"max_size_m", json{{"type", "number"}}},
                {"scale_class", json{{"type", "string"}}},
                {"max_lod0_tris", json{{"type", "integer"}}},
                {"shading_model", json{{"type", "string"}}},
                {"offset", json{{"type", "integer"}}},
                {"limit", json{{"type", "integer"}}},
            }}},
            AgentPermission::ReadOnly,
            true,
        },
        [](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            AssetSearchQuery q;
            auto readStr = [&](const char* key, std::string& dst) -> bool {
                if (!params.contains(key))
                    return true;
                if (!params[key].is_string())
                    return false;
                dst = params[key].get<std::string>();
                return true;
            };
            if (!readStr("query", q.query) || !readStr("category", q.category) ||
                !readStr("subcategory", q.subcategory) || !readStr("biome", q.biome) ||
                !readStr("scale_class", q.scaleClass) || !readStr("shading_model", q.shadingModel))
                return AgentResponse::Fail("invalid_params", "String filter fields must be strings.");

            if (params.contains("tags"))
            {
                if (!params["tags"].is_array())
                    return AgentResponse::Fail("invalid_params", "'tags' must be an array of strings.");
                for (const auto& t : params["tags"])
                {
                    if (!t.is_string())
                        return AgentResponse::Fail("invalid_params", "Every tag in 'tags' must be a string.");
                    q.tags.push_back(t.get<std::string>());
                }
            }
            if (params.contains("min_size_m"))
            {
                if (!params["min_size_m"].is_number() || params["min_size_m"].get<double>() < 0.0)
                    return AgentResponse::Fail("invalid_params", "'min_size_m' must be a non-negative number.");
                q.minSizeM = params["min_size_m"].get<float>();
            }
            if (params.contains("max_size_m"))
            {
                if (!params["max_size_m"].is_number() || params["max_size_m"].get<double>() < 0.0)
                    return AgentResponse::Fail("invalid_params", "'max_size_m' must be a non-negative number.");
                q.maxSizeM = params["max_size_m"].get<float>();
            }
            if (params.contains("max_lod0_tris"))
            {
                if (!params["max_lod0_tris"].is_number_integer() || params["max_lod0_tris"].get<std::int64_t>() < 0)
                    return AgentResponse::Fail("invalid_params", "'max_lod0_tris' must be a non-negative integer.");
                q.maxLod0Tris = static_cast<std::uint32_t>(params["max_lod0_tris"].get<std::uint64_t>());
            }
            if (params.contains("offset"))
            {
                if (!params["offset"].is_number_integer() || params["offset"].get<std::int64_t>() < 0)
                    return AgentResponse::Fail("invalid_params", "'offset' must be a non-negative integer.");
                q.offset = static_cast<std::size_t>(params["offset"].get<std::uint64_t>());
            }
            if (params.contains("limit"))
            {
                if (!params["limit"].is_number_integer() || params["limit"].get<std::int64_t>() < 1 ||
                    params["limit"].get<std::int64_t>() > 64)
                    return AgentResponse::Fail("invalid_params", "'limit' must be an integer in [1, 64].");
                q.limit = static_cast<std::size_t>(params["limit"].get<std::uint64_t>());
            }

            const AssetSearchResult sr = AssetCatalog::Global().Search(q);
            const bool full = ctx.detail == AgentDetailLevel::Full;
            json items = json::array();
            for (const auto* e : sr.items)
            {
                if (e)
                    items.push_back(full ? AssetCatalog::EntryToDetailJson(*e) : AssetCatalog::EntryToSummaryJson(*e));
            }
            json result = {
                {"total", sr.total},
                {"offset", sr.offset},
                {"count", items.size()},
                {"items", std::move(items)},
            };
            std::vector<std::string> omitted;
            if (sr.offset + sr.items.size() < sr.total)
                result["next_offset"] = sr.offset + sr.items.size();
            if (sr.offset > 0 || sr.items.size() < sr.total)
                omitted.push_back("outside_page");
            if (!full && sr.total > 0)
                omitted.push_back("materials_and_preview_paths");
            const bool truncated = !omitted.empty();
            return AgentResponse::Ok(std::move(result), ctx.detail, truncated, std::move(omitted));
        });

    RegisterCommand(
        AgentCommandSpec{
            "asset.inspect",
            "asset",
            "Return full metrics, LODs, material slots, VRAM estimate, and preview_sheet_path for one or more asset IDs.",
            json{{"type", "object"}, {"properties", json{
                {"id", json{{"type", "string"}}},
                {"ids", json{{"type", "array"}, {"items", json{{"type", "string"}}}}},
            }}},
            AgentPermission::ReadOnly,
            false,
        },
        [](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            const bool hasId = params.contains("id");
            const bool hasIds = params.contains("ids");
            if (hasId == hasIds)
                return AgentResponse::Fail("invalid_params", "Provide exactly one of 'id' or 'ids'.");

            if (hasId)
            {
                if (!params["id"].is_string() || params["id"].get_ref<const std::string&>().empty())
                    return AgentResponse::Fail("invalid_params", "'id' must be a non-empty string.");
                AssetCatalogEntry entry;
                std::string error;
                if (!AssetCatalog::Global().Resolve(params["id"].get_ref<const std::string&>(), entry, error))
                    return AgentResponse::Fail("asset_not_found", error);
                return AgentResponse::Ok(json{{"asset", AssetCatalog::EntryToDetailJson(entry)}}, ctx.detail);
            }

            if (!params["ids"].is_array() || params["ids"].empty() || params["ids"].size() > 32)
                return AgentResponse::Fail("invalid_params", "'ids' must be an array of 1..32 strings.");
            json assets = json::array();
            json missing = json::array();
            for (const auto& tok : params["ids"])
            {
                if (!tok.is_string() || tok.get_ref<const std::string&>().empty())
                    return AgentResponse::Fail("invalid_params", "Every entry in 'ids' must be a non-empty string.");
                AssetCatalogEntry entry;
                std::string error;
                if (AssetCatalog::Global().Resolve(tok.get_ref<const std::string&>(), entry, error))
                    assets.push_back(AssetCatalog::EntryToDetailJson(entry));
                else
                    missing.push_back(tok);
            }
            if (assets.empty())
                return AgentResponse::Fail("asset_not_found", "None of the requested asset IDs were found.");
            return AgentResponse::Ok(json{{"assets", std::move(assets)}, {"missing", std::move(missing)}}, ctx.detail);
        });

    RegisterCommand(
        AgentCommandSpec{
            "asset.recommend_palette",
            "asset",
            "Recommend a color-coherent outdoor asset palette (surfaces, trees, shrubs, rocks, debris) using CIE Lab distance.",
            json{{"type", "object"}, {"properties", json{
                {"biome", json{{"type", "string"}}},
                {"theme", json{{"type", "string"}}},
                {"mood", json{{"type", "string"}}},
                {"target_albedo_range", json{{"type", "array"}}},
                {"terrain_surfaces", json{{"type", "integer"}}},
                {"hero_trees", json{{"type", "integer"}}},
                {"shrubs", json{{"type", "integer"}}},
                {"large_rocks", json{{"type", "integer"}}},
                {"medium_rocks", json{{"type", "integer"}}},
                {"small_debris", json{{"type", "integer"}}},
            }}},
            AgentPermission::ReadOnly,
            false,
        },
        [](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            AssetPaletteRequest req;
            if (params.contains("biome"))
            {
                if (!params["biome"].is_string())
                    return AgentResponse::Fail("invalid_params", "'biome' must be a string.");
                req.biome = params["biome"].get<std::string>();
            }
            if (params.contains("theme"))
            {
                if (!params["theme"].is_string())
                    return AgentResponse::Fail("invalid_params", "'theme' must be a string.");
                req.theme = params["theme"].get<std::string>();
            }
            if (params.contains("mood"))
            {
                if (!params["mood"].is_string())
                    return AgentResponse::Fail("invalid_params", "'mood' must be a string.");
                req.mood = params["mood"].get<std::string>();
            }
            if (params.contains("target_albedo_range"))
            {
                const auto& r = params["target_albedo_range"];
                if (!r.is_array() || r.size() != 2 || !r[0].is_number() || !r[1].is_number())
                    return AgentResponse::Fail("invalid_params", "'target_albedo_range' must be [min, max].");
                const float lo = r[0].get<float>();
                const float hi = r[1].get<float>();
                if (lo < 0.0f || hi > 1.0f || lo > hi)
                    return AgentResponse::Fail("invalid_params", "'target_albedo_range' values must satisfy 0 <= min <= max <= 1.");
                req.targetAlbedoRange = std::array<float, 2>{lo, hi};
            }
            auto readQuota = [&](const char* key, std::size_t& dst) -> bool {
                if (!params.contains(key))
                    return true;
                if (!params[key].is_number_integer() || params[key].get<std::int64_t>() < 0 ||
                    params[key].get<std::int64_t>() > 32)
                    return false;
                dst = static_cast<std::size_t>(params[key].get<std::uint64_t>());
                return true;
            };
            if (!readQuota("terrain_surfaces", req.terrainSurfaces) ||
                !readQuota("hero_trees", req.heroTrees) ||
                !readQuota("shrubs", req.shrubs) ||
                !readQuota("large_rocks", req.largeRocks) ||
                !readQuota("medium_rocks", req.mediumRocks) ||
                !readQuota("small_debris", req.smallDebris))
                return AgentResponse::Fail("invalid_params", "Palette quotas must be integers in [0, 32].");

            return AgentResponse::Ok(AssetCatalog::Global().RecommendPalette(req), ctx.detail);
        });

    RegisterCommand(
        AgentCommandSpec{
            "asset.reload_catalog",
            "asset",
            "Hot-reload catalog.json from all mounted asset libraries (optionally mounting an additional library directory).",
            json{{"type", "object"}, {"properties", json{
                {"library", json{{"type", "string"}}},
            }}},
            AgentPermission::RuntimeMutate,
            false,
        },
        [this](const json& params, const AgentRequestContext& ctx) -> AgentResponse {
            std::string error;
            AssetCatalogReloadStats stats;
            if (!AssetCatalog::Global().Reload(stats, error))
                return AgentResponse::Fail("reload_failed", error);
            if (params.contains("library"))
            {
                if (!params["library"].is_string() || params["library"].get_ref<const std::string&>().empty())
                    return AgentResponse::Fail("invalid_params", "'library' must be a non-empty directory path.");
                const std::filesystem::path libPath = std::filesystem::absolute(
                    std::filesystem::u8path(params["library"].get_ref<const std::string&>()));
                const std::size_t beforeCount = AssetCatalog::Global().AssetCount();
                if (!AssetCatalog::Global().MountLibrary(libPath, error))
                    return AgentResponse::Fail("mount_failed", error);
                const std::size_t afterCount = AssetCatalog::Global().AssetCount();
                if (afterCount > beforeCount)
                    stats.added += (afterCount - beforeCount);
                stats.mountedLibraries = AssetCatalog::Global().MountedLibraries().size();
                stats.totalAssets = afterCount;
            }
            BumpRevision("asset.reload_catalog");
            return AgentResponse::Ok(json{
                {"mounted_libraries", stats.mountedLibraries},
                {"total_assets", stats.totalAssets},
                {"added", stats.added},
                {"updated", stats.updated},
                {"removed", stats.removed},
            }, ctx.detail);
        });
}

} // namespace Aurora
