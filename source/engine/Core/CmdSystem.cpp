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

	class CommandInfo
	{
	public:
		CommandFunction	func;
		string name;
		string comment;
		CommandInfo* next;
	};


	Arguments::Arguments(const string& args)
	{
		size_t i = 0, j = 0;
		for (;;)
		{
			i = args.find_first_not_of(' ', j);
			if (i == string::npos)
				break;

			j = args.find_first_of(' ', i);
			if (j == string::npos)
				j = args.size();

			m_args.push_back(args.substr(i, j - i));
		}		
	}

	int Arguments::NumArgs() const
	{
		return m_args.size();
	}

	const char* Arguments::Args(int i) const
	{
		return m_args[i].c_str();
	}

	//////////////////////////////////////////////////////////////////////////



	void CommandSystem::Initialize()
	{
	}

	void CommandSystem::Finalize()
	{
	}


	CVarSetResult Detail::CVarEntry::Set(CVarValue candidate, CVarSource candidateSource)
	{
		if (!IsSupportedValue(candidate) || !validate(candidate))
			return CVarSetResult::InvalidValue;
		if (candidateSource < source)
			return CVarSetResult::LowerPriority;
		value = std::move(candidate);
		source = candidateSource;
		return CVarSetResult::Applied;
	}

	Detail::CVarEntry& CommandSystem::RegisterCVar(std::string name, CVarValue value, CVarFlags flags,
		std::function<bool(const CVarValue&)> validate)
	{
		if (!IsValidName(name) || !IsSupportedValue(value) || !validate(value))
			throw std::invalid_argument("Invalid CVar definition: " + name);

		const auto found = cvars_.find(name);
		if (found != cvars_.end())
		{
			if (found->second.value.index() != value.index() || found->second.flags != flags)
				throw std::invalid_argument("Conflicting CVar definition: " + name);
			return found->second;
		}

		auto& entry = cvars_.try_emplace(std::move(name), Detail::CVarEntry{
			value, std::move(value), flags, CVarSource::Default, std::move(validate), std::nullopt}).first->second;
		if (std::holds_alternative<float>(entry.value))
			entry.legacyFloat = FloatCVar(entry);
		return entry;
	}

	FloatCVar& CommandSystem::RegisterFloatCVar(std::string name, float value, float min, float max)
	{
		if (!std::isfinite(min) || !std::isfinite(max))
			throw std::invalid_argument("Invalid float CVar definition: " + name);
		const auto found = cvars_.find(name);
		const auto flags = found == cvars_.end() ? CVarFlags::Engine : found->second.flags;
		return *RegisterCVar(std::move(name), value, flags, [min, max](const CVarValue& candidate) {
			const float number = std::get<float>(candidate);
			return min <= number && number <= max;
		}).legacyFloat;
	}

	FloatCVar* CommandSystem::FindFloatCVar(std::string_view name)
	{
		const auto found = cvars_.find(name);
		return found != cvars_.end() && found->second.legacyFloat ? &*found->second.legacyFloat : nullptr;
	}

	const CVarValue* CommandSystem::FindCVar(std::string_view name) const
	{
		const auto found = cvars_.find(name);
		return found == cvars_.end() ? nullptr : &found->second.value;
	}

	CVarNameList CommandSystem::ListCVarNames(CVarFlags filter) const
	{
		CVarNameList names;
		for (const auto& [name, entry] : cvars_)
		{
			if (entry.flags == filter)
				names.push_back(name);
		}
		return names;
	}

	CVarSetResult CommandSystem::ValidateCVarText(std::string_view name, std::string_view value) const
	{
		const auto found = cvars_.find(name);
		if (found == cvars_.end())
			return CVarSetResult::UnknownName;
		const auto candidate = ParseCVarValue(found->second.value, value);
		return candidate && found->second.validate(*candidate) ? CVarSetResult::Applied : CVarSetResult::InvalidValue;
	}

	CVarSetResult CommandSystem::SetCVarText(std::string_view name, std::string_view value, CVarSource source)
	{
		const auto found = cvars_.find(name);
		if (found == cvars_.end())
			return CVarSetResult::UnknownName;
		auto candidate = ParseCVarValue(found->second.value, value);
		return candidate ? found->second.Set(std::move(*candidate), source) : CVarSetResult::InvalidValue;
	}

	class CommandSystemLocal : public CommandSystem
	{
	public:
		CommandSystemLocal();
		~CommandSystemLocal();

		virtual void AddCommand(const string& name, CommandFunction func, const string& comment);

		virtual void ExecuteCommand(const char* command);

		static void ListCommand(const Arguments& args);

	private:
		CommandInfo* m_pCmds;

	};


	CommandSystem& GetCommandSystem()
	{
		static CommandSystemLocal commandSystem;
		return commandSystem;
	}

	CommandSystem* GCommandSystem = &GetCommandSystem();


	void CommandSystemLocal::ListCommand(const Arguments& args)
	{

	}


	CommandSystemLocal::CommandSystemLocal()
	{
		m_pCmds = nullptr;
	}

	CommandSystemLocal::~CommandSystemLocal()
	{
	}

	void CommandSystemLocal::AddCommand(const string& name, CommandFunction func, const string& comment)
	{
		CommandInfo* pCmd = new CommandInfo();
		pCmd->name = name;
		pCmd->func = func;
		pCmd->comment = comment;
		pCmd->next = m_pCmds;
		m_pCmds = pCmd;
	}

	void CommandSystemLocal::ExecuteCommand(const char* command)
	{
		Arguments args(command);

		if (args.NumArgs() == 0)
			return;

		for (CommandInfo* c = m_pCmds; c != nullptr; c = c->next)
		{
			if (c->name == args.Args(0))
			{
				c->func(args);
				break;
			}
		}
		
		// not found
	}


}
