#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace Aurora
{

	using namespace std;

	class Arguments
	{
	public:
		explicit Arguments(std::string_view args);
		int NumArgs() const;
		const char* Args(int i) const;

	private:
		friend class CommandSystem;
		std::vector<std::string> args_;
		std::size_t valueOffset_ = 0;
		bool valid_ = true;
	};

	using CommandFunction = void (*)(const Arguments& args);
	struct CommandResult
	{
		bool success = true;
		std::vector<std::string> lines;
	};
	using ConsoleCommandFunction = std::function<CommandResult(const Arguments&)>;

	enum class CVarFlags { Engine = 1 << 0, Application = 1 << 1 };
	enum class CVarSource { Default, ConfigFile, CommandLine, Code, Console };
	enum class CVarPriority { Default, ConfigFile, CommandLine, Code, Console, OverrideConsole };
	enum class CVarSetResult { Applied, UnknownName, InvalidValue, LowerPriority };
	using CVarValue = std::variant<bool, std::int32_t, float, std::string>;
	using CVarNameList = std::vector<std::string>;

	template <class T>
	struct CVarRange
	{
		T min;
		T max;
	};

	struct CVarInfo
	{
		CVarValue defaultValue;
		CVarValue value;
		CVarFlags flags;
		CVarSource source = CVarSource::Default;
		CVarPriority priority = CVarPriority::Default;
		std::optional<CVarRange<CVarValue>> range;
		std::string help;
	};

	class CommandSystem;
	CommandSystem& GetCommandSystem();
	namespace Detail { struct CVarEntry; }

	// A file-scope handle declares a permanent command. Instance-owned handles unregister on destruction.
	class ConsoleCommand
	{
	public:
		ConsoleCommand(std::string name, std::string help, ConsoleCommandFunction function);
		~ConsoleCommand();
		ConsoleCommand(const ConsoleCommand&) = delete;
		ConsoleCommand& operator=(const ConsoleCommand&) = delete;
		ConsoleCommand(ConsoleCommand&& other) noexcept;

	private:
		friend class CommandSystem;
		ConsoleCommand(CommandSystem& system, std::string name, std::string help, ConsoleCommandFunction function);
		CommandSystem* system_;
		std::string name_;
	};

	template <class T>
	class CVar
	{
		using Validator = bool (*)(const T&);
	public:
		CVar(std::string name, T value, CVarFlags flags);
		CVar(std::string name, T value, CVarFlags flags, std::string_view help);
		CVar(std::string name, T value, CVarFlags flags, CVarRange<T> range, std::string_view help = {});
		CVar(std::string name, T value, CVarFlags flags, Validator validator, std::string_view help = {});

		using ReadValue = std::conditional_t<std::is_same_v<T, std::string>, const T&, T>;
		ReadValue Get() const;
		ReadValue GetDefault() const;
		bool Set(T value);
		bool Set(T value, CVarPriority priority);
		CVarFlags Flags() const;
		CVarSource Source() const;

	private:
		friend class CommandSystem;
		explicit CVar(Detail::CVarEntry& entry) : entry_(&entry) {}
		CVar(std::string name, T value, CVarFlags flags, std::optional<CVarRange<T>> range, Validator validator,
			std::string_view help);
		Detail::CVarEntry* entry_;
	};

	using FloatCVar = CVar<float>;

	namespace Detail
	{
		struct CVarEntry
		{
			CVarSetResult Set(CVarValue candidate, CVarSource source, CVarPriority priority);

			CVarInfo info;
			std::function<bool(const CVarValue&)> validate;
			std::optional<FloatCVar> legacyFloat;
		};
	}

	class CommandSystem
	{
	public:
		CommandSystem();
		virtual ~CommandSystem() = default;
		CommandSystem(const CommandSystem&) = delete;
		CommandSystem& operator=(const CommandSystem&) = delete;

		static void Initialize();
		static void Finalize();

		// Commands and variables are accessed from the application thread.
		virtual void AddCommand(const string& name, CommandFunction func, const string& comment);
		virtual void ExecuteCommand(const char* command);
		[[nodiscard]] ConsoleCommand RegisterCommand(std::string name, std::string help, ConsoleCommandFunction function);
		CommandResult ExecuteConsoleLine(std::string_view line);
		std::vector<std::string> ListConsoleNames(std::string_view prefix) const;

		FloatCVar& RegisterFloatCVar(std::string name, float value, float min, float max);
		FloatCVar* FindFloatCVar(std::string_view name);
		const CVarValue* FindCVar(std::string_view name) const;
		std::optional<CVarInfo> DescribeCVar(std::string_view name) const;
		CVarNameList ListCVarNames(CVarFlags filter) const;
		CVarSetResult ValidateCVarText(std::string_view name, std::string_view value) const;
		CVarSetResult SetCVarText(std::string_view name, std::string_view value, CVarSource source);

	private:
		friend class ConsoleCommand;
		template <class T> friend class CVar;
		Detail::CVarEntry& RegisterCVar(std::string name, CVarValue value, CVarFlags flags,
			std::function<bool(const CVarValue&)> validate, std::optional<CVarRange<CVarValue>> range,
			std::string_view help);
		void InsertCommand(const std::string& name, std::string help, ConsoleCommandFunction function);
		CommandResult ListVariables(const Arguments& args) const;
		CommandResult ListCommands(const Arguments& args) const;
		CommandResult Help(const Arguments& args) const;

		struct CommandEntry
		{
			std::string help;
			std::shared_ptr<ConsoleCommandFunction> function;
		};
		std::map<std::string, CommandEntry, std::less<>> commands_;
		std::map<std::string, Detail::CVarEntry, std::less<>> cvars_;
	};

	extern CommandSystem* GCommandSystem;

	// Register available built-in parameters before application config loading.
	void RegisterEngineCVars();
	std::string FormatCVarValue(const CVarValue& value);

	template <class T>
	CVar<T>::CVar(std::string name, T value, CVarFlags flags)
		: CVar(std::move(name), std::move(value), flags, std::nullopt, nullptr, {}) {}

	template <class T>
	CVar<T>::CVar(std::string name, T value, CVarFlags flags, std::string_view help)
		: CVar(std::move(name), std::move(value), flags, std::nullopt, nullptr, help) {}

	template <class T>
	CVar<T>::CVar(std::string name, T value, CVarFlags flags, CVarRange<T> range, std::string_view help)
		: CVar(std::move(name), std::move(value), flags, std::move(range), nullptr, help) {}

	template <class T>
	CVar<T>::CVar(std::string name, T value, CVarFlags flags, Validator validator, std::string_view help)
		: CVar(std::move(name), std::move(value), flags, std::nullopt, validator, help) {}

	template <class T>
	CVar<T>::CVar(std::string name, T value, CVarFlags flags, std::optional<CVarRange<T>> range, Validator validator,
		std::string_view help)
		: entry_(&GetCommandSystem().RegisterCVar(std::move(name), CVarValue(std::move(value)), flags,
			[range, validator](const CVarValue& candidate) {
				const auto& typed = std::get<T>(candidate);
				return (!range || (range->min <= typed && typed <= range->max)) &&
					(!validator || validator(typed));
			}, range ? std::make_optional(CVarRange<CVarValue>{range->min, range->max}) : std::nullopt, help)) {}

	template <class T>
	typename CVar<T>::ReadValue CVar<T>::Get() const { return std::get<T>(entry_->info.value); }

	template <class T>
	typename CVar<T>::ReadValue CVar<T>::GetDefault() const { return std::get<T>(entry_->info.defaultValue); }

	template <class T>
	bool CVar<T>::Set(T value)
	{
		return Set(std::move(value), CVarPriority::Code);
	}

	template <class T>
	bool CVar<T>::Set(T value, CVarPriority priority)
	{
		return entry_->Set(CVarValue(std::move(value)), CVarSource::Code, priority) == CVarSetResult::Applied;
	}

	template <class T>
	CVarFlags CVar<T>::Flags() const { return entry_->info.flags; }

	template <class T>
	CVarSource CVar<T>::Source() const { return entry_->info.source; }

}
