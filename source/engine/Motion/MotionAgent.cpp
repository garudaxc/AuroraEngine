#include "Motion/MotionAgent.h"
#include "Motion/MotionDetail.h"

namespace Aurora::Motion
{
namespace
{
uint64_t Integer(const Json& p, const char* name, uint64_t fallback, uint64_t maxValue = UINT64_MAX)
{
    if (!p.contains(name))
        return fallback;
    const auto& j = p.at(name);
    Require(j.is_number_unsigned() || (j.is_number_integer() && j.get<int64_t>() >= 0),
            "expected non-negative integer");
    auto value = j.get<uint64_t>();
    Require(value <= maxValue, "integer out of range");
    return value;
}
} // namespace

Commands::Commands(AgentServer& server, Runtime& runtime) : AgentCommandScope(server)
{
    constexpr auto read = Permission::ReadOnly, write = Permission::RuntimeMutate;
    Add("motion.schema", "List motion operations and joint types", Json::object(), read,
        [](const Json&, bool) { return Schema(); });
    Add("motion.validate", "Check a motion definition without binding it", {{"definition", "object"}}, read,
        [](const Json& p, bool)
        {
            std::string error;
            bool ok = Validate(p.at("definition"), nullptr, error);
            return Json{{"valid", ok}, {"rig_checked", false}, {"error", error}};
        });
    Add("motion.status", "Simulation clock and active instances", Json::object(), read,
        [&runtime](const Json&, bool) { return runtime.Status(); });
    Add("motion.inspect", "Read a published pose and its controller", {{"instance_id", "string"}}, read,
        [&runtime](const Json& p, bool full)
        {
            auto result = runtime.Inspect(p.at("instance_id").get<std::string>(), full);
            Require(!result.is_null(), "unknown motion instance");
            return result;
        });
    Add("motion.events", "Read events after a cursor",
        {{"epoch", "uint64?"}, {"cursor", "uint64?"}, {"limit", "1..256"}, {"instance_id", "string?"}}, read,
        [&runtime](const Json& p, bool)
        {
            return runtime.Events(Integer(p, "epoch", 0), Integer(p, "cursor", 0), size_t(Integer(p, "limit", 64, 256)),
                                  p.value("instance_id", ""));
        });
    Add("motion.preview", "Sample unconstrained joint drives on a copy",
        {{"instance_id", "string"}, {"controls", "object?"}, {"ticks", "0..3600"}}, read,
        [&runtime](const Json& p, bool)
        {
            Json out;
            std::string error;
            if (!runtime.Preview(p.at("instance_id").get<std::string>(), p.value("controls", Json::object()),
                                 uint32_t(Integer(p, "ticks", 60, 3600)), out, error))
                throw std::invalid_argument(error);
            return out;
        });
    Add("motion.input", "Schedule one finite input lease, superseding earlier overlapping requests",
        {{"instance_id", "string"},
         {"tick", "uint64?"},
         {"epoch", "uint64?"},
         {"ticks", "1..3600"},
         {"forward", "[-1,1]"},
         {"turn", "[-1,1]"},
         {"controls", "object?"}},
        write,
        [&runtime](const Json& p, bool)
        {
            Input q;
            q.instance = p.at("instance_id").get<std::string>();
            q.tick = Integer(p, "tick", 0);
            if (!q.tick)
                q.tick = runtime.Tick() + 1;
            q.duration = uint32_t(Integer(p, "ticks", 1, 3600));
            q.forward = Number(p, "forward", 0, -1, 1);
            q.turn = Number(p, "turn", 0, -1, 1);
            q.controls = p.value("controls", Json::object());
            std::string error;
            Require(Integer(p, "epoch", runtime.Epoch()) == runtime.Epoch(), "stale input epoch");
            if (!runtime.Sync(error) || !runtime.Submit(q, error))
                throw std::invalid_argument(error);
            return Json{{"instance_id", q.instance},
                        {"epoch", runtime.Epoch()},
                        {"start", q.tick},
                        {"end_exclusive", q.tick + q.duration}};
        });
    Add("motion.release", "Cancel all queued controls for an instance", {{"instance_id", "string"}}, write,
        [&runtime](const Json& p, bool)
        {
            Require(Integer(p, "epoch", runtime.Epoch()) == runtime.Epoch(), "stale input epoch");
            runtime.Release(p.at("instance_id").get<std::string>());
            return Json{{"released", true}};
        });
}
} // namespace Aurora::Motion
