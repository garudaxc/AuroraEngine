#pragma once

#include <cstdint>
#include <functional>
#include <map>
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
		Arguments(const string& args);

		int NumArgs() const;
		
		const char* Args(int i) const;

	private:
		vector<string> m_args;
	};

	
	typedef void (*CommandFunction)(const Arguments& args);

	enum class CVarFlags { Engine = 1 << 0, Application = 1 << 1 };
	enum class CVarSource { Default, ConfigFile, CommandLine, Code };
	enum class CVarSetResult { Applied, UnknownName, InvalidValue, LowerPriority };
	using CVarValue = std::variant<bool, std::int32_t, float, std::string>;
	using CVarNameList = std::vector<std::string>;

	template <class T>
	struct CVarRange
	{
		T min;
		T max;
	};

	class CommandSystem;
	CommandSystem& GetCommandSystem();
	namespace Detail { struct CVarEntry; }

	template <class T>
	class CVar
	{
		using Validator = bool (*)(const T&);
	public:
		CVar(std::string name, T value, CVarFlags flags);
		CVar(std::string name, T value, CVarFlags flags, CVarRange<T> range);
		CVar(std::string name, T value, CVarFlags flags, Validator validator);

		using ReadValue = std::conditional_t<std::is_same_v<T, std::string>, const T&, T>;
		ReadValue Get() const;
		ReadValue GetDefault() const;
		bool Set(T value);
		CVarFlags Flags() const;
		CVarSource Source() const;

	private:
		friend class CommandSystem;
		explicit CVar(Detail::CVarEntry& entry) : entry_(&entry) {}
		CVar(std::string name, T value, CVarFlags flags, std::optional<CVarRange<T>> range, Validator validator);
		Detail::CVarEntry* entry_;
	};

	using FloatCVar = CVar<float>;

	namespace Detail
	{
		struct CVarEntry
		{
			CVarSetResult Set(CVarValue candidate, CVarSource source);

			CVarValue defaultValue;
			CVarValue value;
			CVarFlags flags;
			CVarSource source = CVarSource::Default;
			std::function<bool(const CVarValue&)> validate;
			std::optional<FloatCVar> legacyFloat;
		};
	}

	class CommandSystem
	{
	public:
		CommandSystem() = default;
		CommandSystem(const CommandSystem&) = delete;
		CommandSystem& operator=(const CommandSystem&) = delete;

		static void Initialize();
		static void Finalize();

		virtual void AddCommand(const string& name, CommandFunction func, const string& comment) = 0;

		virtual void ExecuteCommand(const char* command) = 0;

		// Named variables are accessed from the application thread, like commands.
		FloatCVar& RegisterFloatCVar(std::string name, float value, float min, float max);
		FloatCVar* FindFloatCVar(std::string_view name);
		const CVarValue* FindCVar(std::string_view name) const;
		CVarNameList ListCVarNames(CVarFlags filter) const;
		CVarSetResult ValidateCVarText(std::string_view name, std::string_view value) const;
		CVarSetResult SetCVarText(std::string_view name, std::string_view value, CVarSource source);

	private:
		template <class T> friend class CVar;
		Detail::CVarEntry& RegisterCVar(std::string name, CVarValue value, CVarFlags flags,
			std::function<bool(const CVarValue&)> validate);
		std::map<std::string, Detail::CVarEntry, std::less<>> cvars_;
	};

	extern CommandSystem* GCommandSystem;

	// Register available built-in parameters before application config loading.
	void RegisterEngineCVars();
	std::string FormatCVarValue(const CVarValue& value);

	template <class T>
	CVar<T>::CVar(std::string name, T value, CVarFlags flags)
		: CVar(std::move(name), std::move(value), flags, std::nullopt, nullptr) {}

	template <class T>
	CVar<T>::CVar(std::string name, T value, CVarFlags flags, CVarRange<T> range)
		: CVar(std::move(name), std::move(value), flags, range, nullptr) {}

	template <class T>
	CVar<T>::CVar(std::string name, T value, CVarFlags flags, Validator validator)
		: CVar(std::move(name), std::move(value), flags, std::nullopt, validator) {}

	template <class T>
	CVar<T>::CVar(std::string name, T value, CVarFlags flags, std::optional<CVarRange<T>> range, Validator validator)
		: entry_(&GetCommandSystem().RegisterCVar(std::move(name), CVarValue(std::move(value)), flags,
			[range = std::move(range), validator](const CVarValue& candidate) {
				const auto& typed = std::get<T>(candidate);
				return (!range || (range->min <= typed && typed <= range->max)) &&
					(!validator || validator(typed));
			})) {}

	template <class T>
	typename CVar<T>::ReadValue CVar<T>::Get() const { return std::get<T>(entry_->value); }

	template <class T>
	typename CVar<T>::ReadValue CVar<T>::GetDefault() const { return std::get<T>(entry_->defaultValue); }

	template <class T>
	bool CVar<T>::Set(T value)
	{
		return entry_->Set(CVarValue(std::move(value)), CVarSource::Code) == CVarSetResult::Applied;
	}

	template <class T>
	CVarFlags CVar<T>::Flags() const { return entry_->flags; }

	template <class T>
	CVarSource CVar<T>::Source() const { return entry_->source; }

}
