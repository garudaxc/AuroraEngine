#include "Core/stdheader.h"
#include "Core/CmdSystem.h"
#include "tinygltf/json.hpp"

#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace Aurora
{
	namespace
	{
		bool IsSupportedValue(const CVarValue& value)
		{
			const auto* number = std::get_if<float>(&value);
			return !number || std::isfinite(*number);
		}

		bool IsValidName(std::string_view name)
		{
			return !name.empty() && name.front() != ';' && name.front() != '#' &&
				name.front() != '[' && name.front() != ' ' && name.back() != ' ' &&
				name.find_first_of("=\r\n\t") == std::string_view::npos &&
				name.find('\0') == std::string_view::npos;
		}

		std::optional<CVarValue> ParseCVarValue(const CVarValue& type, std::string_view text)
		{
			return std::visit([&](const auto& stored) -> std::optional<CVarValue> {
				using T = std::decay_t<decltype(stored)>;
				if constexpr (std::is_same_v<T, bool>)
				{
					if (text == "true" || text == "1")
						return CVarValue(true);
					if (text == "false" || text == "0")
						return CVarValue(false);
				}
				else if constexpr (std::is_same_v<T, std::string>)
				{
					if (text.empty() || text.front() != '"')
						return CVarValue(std::string(text));
					const auto parsed = nlohmann::json::parse(text.begin(), text.end(), nullptr, false);
					if (parsed.is_string())
						return CVarValue(parsed.get<std::string>());
				}
				else if constexpr (std::is_same_v<T, std::int32_t>)
				{
					if (text.empty())
						return std::nullopt;
					T value{};
					const auto* end = text.data() + text.size();
					const auto parsed = std::from_chars(text.data(), end, value);
					if (parsed.ec == std::errc{} && parsed.ptr == end)
						return CVarValue(value);
				}
				else
				{
					T value{};
					std::istringstream stream{std::string(text)};
					stream.imbue(std::locale::classic());
					if ((stream >> std::noskipws >> value) && stream.eof() && std::isfinite(value))
						return CVarValue(value);
				}
				return std::nullopt;
			}, type);
		}
	}

	std::string FormatCVarValue(const CVarValue& value)
	{
		return std::visit([](const auto& item) -> std::string {
			using T = std::decay_t<decltype(item)>;
			if constexpr (std::is_same_v<T, bool>)
				return item ? "true" : "false";
			else if constexpr (std::is_same_v<T, std::string>)
				return nlohmann::json(item).dump();
			else if constexpr (std::is_same_v<T, std::int32_t>)
				return std::to_string(item);
			else
			{
#if defined(_MSC_VER)
				char buffer[32]{};
				const auto result = std::to_chars(std::begin(buffer), std::end(buffer), item);
				if (result.ec == std::errc{})
					return std::string(buffer, result.ptr);
#endif
				std::ostringstream stream;
				stream.imbue(std::locale::classic());
				stream << std::setprecision(std::numeric_limits<float>::max_digits10) << item;
				return stream.str();
			}
		}, value);
	}

	namespace
	{
		constexpr std::string_view Whitespace = " \t\r\n";
		constexpr const char* SourceNames[] = {"Default", "ConfigFile", "CommandLine", "Code", "Console"};
		constexpr const char* PriorityNames[] = {"Default", "ConfigFile", "CommandLine", "Code", "Console", "OverrideConsole"};

		CVarPriority DefaultPriority(CVarSource source)
		{
			switch (source)
			{
			case CVarSource::Default: return CVarPriority::Default;
			case CVarSource::ConfigFile: return CVarPriority::ConfigFile;
			case CVarSource::CommandLine: return CVarPriority::CommandLine;
			case CVarSource::Code: return CVarPriority::Code;
			case CVarSource::Console: return CVarPriority::Console;
			}
			return CVarPriority::Default;
		}

		std::string_view Trim(std::string_view text)
		{
			const auto start = text.find_first_not_of(Whitespace);
			return start == std::string_view::npos ? std::string_view{} :
				text.substr(start, text.find_last_not_of(Whitespace) - start + 1);
		}

		bool HasPrefix(std::string_view name, std::string_view prefix)
		{
			return name.substr(0, prefix.size()) == prefix;
		}

		std::string DescribeSource(const CVarInfo& info)
		{
			return std::string(SourceNames[static_cast<int>(info.source)]) + ", priority " +
				PriorityNames[static_cast<int>(info.priority)];
		}

		std::string FormatRange(const CVarRange<CVarValue>& range)
		{
			return "[" + FormatCVarValue(range.min) + ", " + FormatCVarValue(range.max) + "]";
		}

		std::string FormatInfo(const std::string& name, const CVarInfo& info)
		{
			constexpr const char* types[] = {"bool", "int32", "float", "string"};
			std::string description = name + " = " + FormatCVarValue(info.value) +
				" (" + types[info.value.index()] + ", default " + FormatCVarValue(info.defaultValue) +
				", source " + DescribeSource(info);
			if (info.range)
				description += ", range " + FormatRange(*info.range);
			return description + ")";
		}

		CommandResult VariableDetails(const std::string& name, const CVarInfo& info)
		{
			CommandResult result{true, {FormatInfo(name, info)}};
			if (!info.help.empty())
				result.lines.push_back(info.help);
			return result;
		}
	}

	Arguments::Arguments(std::string_view line)
	{
		for (auto pos = line.find_first_not_of(Whitespace); pos != std::string_view::npos;
			pos = line.find_first_not_of(Whitespace, pos))
		{
			std::string token;
			bool quoted = false;
			while (pos < line.size())
			{
				const char ch = line[pos];
				if (ch == '"')
					quoted = !quoted;
				else if (quoted && ch == '\\' && pos + 1 < line.size() &&
					(line[pos + 1] == '"' || line[pos + 1] == '\\'))
					token += line[++pos];
				else if (!quoted && Whitespace.find(ch) != std::string_view::npos)
					break;
				else
					token += ch;
				++pos;
			}
			if (quoted)
			{
				valid_ = false;
				return;
			}
			if (args_.empty())
				valueOffset_ = pos;
			args_.push_back(std::move(token));
		}
	}

	int Arguments::NumArgs() const
	{
		return static_cast<int>(args_.size());
	}

	const char* Arguments::Args(int i) const
	{
		return args_[i].c_str();
	}

	ConsoleCommand::ConsoleCommand(std::string name, std::string help, ConsoleCommandFunction function)
		: ConsoleCommand(GetCommandSystem(), std::move(name), std::move(help), std::move(function))
	{
	}

	ConsoleCommand::ConsoleCommand(CommandSystem& system, std::string name, std::string help,
		ConsoleCommandFunction function)
		: system_(&system), name_(std::move(name))
	{
		system_->InsertCommand(name_, std::move(help), std::move(function));
	}

	ConsoleCommand::ConsoleCommand(ConsoleCommand&& other) noexcept
		: system_(std::exchange(other.system_, nullptr)), name_(std::move(other.name_))
	{
	}

	ConsoleCommand::~ConsoleCommand()
	{
		if (system_)
			system_->commands_.erase(name_);
	}

	CommandSystem::CommandSystem()
	{
		InsertCommand("help", "help [name] - Show how to use the console or get details about a name.",
			[this](const Arguments& args) { return Help(args); });
		InsertCommand("cvar.list", "cvar.list [prefix] - List console variables and their current values.",
			[this](const Arguments& args) { return ListVariables(args); });
		InsertCommand("cmd.list", "cmd.list [prefix] - List registered commands.",
			[this](const Arguments& args) { return ListCommands(args); });
	}

	CommandSystem& GetCommandSystem()
	{
		static CommandSystem commandSystem;
		return commandSystem;
	}

	CommandSystem* GCommandSystem = &GetCommandSystem();

	void CommandSystem::Initialize() {}
	void CommandSystem::Finalize() {}

	void CommandSystem::InsertCommand(const std::string& name, std::string help, ConsoleCommandFunction function)
	{
		if (!IsValidName(name) || name.find_first_of(" \"") != std::string::npos || !function)
			throw std::invalid_argument("Invalid console command: " + name);
		if (cvars_.find(name) != cvars_.end() || commands_.find(name) != commands_.end())
			throw std::invalid_argument("Console name already registered: " + name);
		commands_.emplace(name, CommandEntry{std::move(help),
			std::make_shared<ConsoleCommandFunction>(std::move(function))});
	}

	void CommandSystem::AddCommand(const string& name, CommandFunction func, const string& comment)
	{
		if (!func)
			throw std::invalid_argument("Invalid console command: " + name);
		InsertCommand(name, comment, [func](const Arguments& args) {
			func(args);
			return CommandResult{};
		});
	}

	ConsoleCommand CommandSystem::RegisterCommand(std::string name, std::string help, ConsoleCommandFunction function)
	{
		return ConsoleCommand(*this, std::move(name), std::move(help), std::move(function));
	}

	void CommandSystem::ExecuteCommand(const char* command)
	{
		if (command)
			ExecuteConsoleLine(command);
	}

	CommandResult CommandSystem::ExecuteConsoleLine(std::string_view line)
	{
		const Arguments args(line);
		if (args.NumArgs() == 0)
			return args.valid_ ? CommandResult{} : CommandResult{false, {"Unterminated quoted argument."}};

		const auto& name = args.args_.front();
		const auto variable = cvars_.find(name);
		if (variable != cvars_.end())
		{
			auto& entry = variable->second;
			const auto text = Trim(line.substr(args.valueOffset_));
			if (text.empty())
				return VariableDetails(name, entry.info);

			auto value = ParseCVarValue(entry.info.value, text);
			if (!value)
				return {false, {"Invalid value format. " + FormatInfo(name, entry.info)}};

			switch (entry.Set(std::move(*value), CVarSource::Console, CVarPriority::Console))
			{
			case CVarSetResult::Applied:
				return VariableDetails(name, entry.info);
			case CVarSetResult::LowerPriority:
				return {false, {"Console write rejected by " + DescribeSource(entry.info) + ".",
					FormatInfo(name, entry.info)}};
			default:
				return {false, {"Value failed validation. " + FormatInfo(name, entry.info)}};
			}
		}

		if (!args.valid_)
			return {false, {"Unterminated quoted argument."}};
		const auto command = commands_.find(name);
		if (command == commands_.end())
			return {false, {"Unknown command or variable: " + name}};

		// The callback can unregister its own command while it runs.
		const auto function = command->second.function;
		try
		{
			return (*function)(args);
		}
		catch (const std::exception& error)
		{
			return {false, {name + ": " + error.what()}};
		}
	}

	std::vector<std::string> CommandSystem::ListConsoleNames(std::string_view prefix) const
	{
		std::vector<std::string> names;
		for (const auto& [name, entry] : cvars_)
			if (HasPrefix(name, prefix))
				names.push_back(name);
		for (const auto& [name, entry] : commands_)
			if (HasPrefix(name, prefix))
				names.push_back(name);
		std::sort(names.begin(), names.end());
		return names;
	}

	CommandResult CommandSystem::ListVariables(const Arguments& args) const
	{
		if (args.NumArgs() > 2)
			return {false, {commands_.at("cvar.list").help}};
		const std::string_view prefix = args.NumArgs() == 2 ? args.Args(1) : "";
		CommandResult result;
		for (const auto& [name, entry] : cvars_)
			if (HasPrefix(name, prefix))
				result.lines.push_back(name + " = " + FormatCVarValue(entry.info.value));
		if (result.lines.empty())
			result.lines.emplace_back("No matching variables.");
		return result;
	}

	CommandResult CommandSystem::ListCommands(const Arguments& args) const
	{
		if (args.NumArgs() > 2)
			return {false, {commands_.at("cmd.list").help}};
		const std::string_view prefix = args.NumArgs() == 2 ? args.Args(1) : "";
		CommandResult result;
		for (const auto& [name, entry] : commands_)
			if (HasPrefix(name, prefix))
				result.lines.push_back(name);
		if (result.lines.empty())
			result.lines.emplace_back("No matching commands.");
		return result;
	}

	CommandResult CommandSystem::Help(const Arguments& args) const
	{
		if (args.NumArgs() == 1)
			return {true, {"cvar.list [prefix] - Browse variables",
				"<variable> - Inspect value, default, range and source",
				"<variable> <value> - Change the value for this run",
				"cmd.list [prefix] - Browse commands", "help <name> - Show details"}};
		if (args.NumArgs() != 2)
			return {false, {commands_.at("help").help}};
		const std::string name = args.Args(1);
		const auto variable = cvars_.find(name);
		if (variable != cvars_.end())
			return VariableDetails(name, variable->second.info);
		const auto command = commands_.find(name);
		if (command != commands_.end())
			return {true, {command->second.help.empty() ? name : command->second.help}};
		return {false, {"Unknown command or variable: " + name}};
	}

	CVarSetResult Detail::CVarEntry::Set(CVarValue candidate, CVarSource source, CVarPriority priority)
	{
		if (!IsSupportedValue(candidate) || !validate(candidate))
			return CVarSetResult::InvalidValue;
		if (priority < info.priority)
			return CVarSetResult::LowerPriority;
		info.value = std::move(candidate);
		info.source = source;
		info.priority = priority;
		return CVarSetResult::Applied;
	}

	Detail::CVarEntry& CommandSystem::RegisterCVar(std::string name, CVarValue value, CVarFlags flags,
		std::function<bool(const CVarValue&)> validate, std::optional<CVarRange<CVarValue>> range,
		std::string_view help)
	{
		if (!IsValidName(name) || !IsSupportedValue(value) || !validate(value))
			throw std::invalid_argument("Invalid CVar definition: " + name);
		if (commands_.find(name) != commands_.end())
			throw std::invalid_argument("Console name already registered: " + name);

		const auto found = cvars_.find(name);
		if (found != cvars_.end())
		{
			if (found->second.info.value.index() != value.index() || found->second.info.flags != flags)
				throw std::invalid_argument("Conflicting CVar definition: " + name);
			return found->second;
		}

		auto& entry = cvars_.try_emplace(std::move(name), Detail::CVarEntry{
			{value, std::move(value), flags, CVarSource::Default, CVarPriority::Default,
				std::move(range), std::string(help)}, std::move(validate), std::nullopt}).first->second;
		if (std::holds_alternative<float>(entry.info.value))
			entry.legacyFloat = FloatCVar(entry);
		return entry;
	}

	FloatCVar& CommandSystem::RegisterFloatCVar(std::string name, float value, float min, float max)
	{
		if (!std::isfinite(min) || !std::isfinite(max))
			throw std::invalid_argument("Invalid float CVar definition: " + name);
		const auto found = cvars_.find(name);
		const auto flags = found == cvars_.end() ? CVarFlags::Engine : found->second.info.flags;
		return *RegisterCVar(std::move(name), value, flags, [min, max](const CVarValue& candidate) {
			const float number = std::get<float>(candidate);
			return min <= number && number <= max;
		}, CVarRange<CVarValue>{min, max}, {}).legacyFloat;
	}

	FloatCVar* CommandSystem::FindFloatCVar(std::string_view name)
	{
		const auto found = cvars_.find(name);
		return found != cvars_.end() && found->second.legacyFloat ? &*found->second.legacyFloat : nullptr;
	}

	const CVarValue* CommandSystem::FindCVar(std::string_view name) const
	{
		const auto found = cvars_.find(name);
		return found == cvars_.end() ? nullptr : &found->second.info.value;
	}

	std::optional<CVarInfo> CommandSystem::DescribeCVar(std::string_view name) const
	{
		const auto found = cvars_.find(name);
		return found == cvars_.end() ? std::nullopt : std::make_optional(found->second.info);
	}

	CVarNameList CommandSystem::ListCVarNames(CVarFlags filter) const
	{
		CVarNameList names;
		for (const auto& [name, entry] : cvars_)
		{
			if (entry.info.flags == filter)
				names.push_back(name);
		}
		return names;
	}

	CVarSetResult CommandSystem::ValidateCVarText(std::string_view name, std::string_view value) const
	{
		const auto found = cvars_.find(name);
		if (found == cvars_.end())
			return CVarSetResult::UnknownName;
		const auto candidate = ParseCVarValue(found->second.info.value, value);
		return candidate && found->second.validate(*candidate) ? CVarSetResult::Applied : CVarSetResult::InvalidValue;
	}

	CVarSetResult CommandSystem::SetCVarText(std::string_view name, std::string_view value, CVarSource source)
	{
		const auto found = cvars_.find(name);
		if (found == cvars_.end())
			return CVarSetResult::UnknownName;
		auto candidate = ParseCVarValue(found->second.info.value, value);
		return candidate ? found->second.Set(std::move(*candidate), source, DefaultPriority(source)) :
			CVarSetResult::InvalidValue;
	}
}
