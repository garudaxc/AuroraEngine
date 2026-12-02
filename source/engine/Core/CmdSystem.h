#pragma once

#include <map>
#include <string>
#include <string_view>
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

	class FloatCVar
	{
	public:
		float Get() const { return value_; }
		bool Set(float value);

	private:
		friend class CommandSystem;
		FloatCVar(float value, float min, float max) : value_(value), min_(min), max_(max) {}

		float value_;
		float min_;
		float max_;
	};

	class CommandSystem
	{
	public:
		static void Initialize();
		static void Finalize();

		virtual void AddCommand(const string& name, CommandFunction func, const string& comment) = 0;

		virtual void ExecuteCommand(const char* command) = 0;

		// Named variables are accessed from the application thread, like commands.
		FloatCVar& RegisterFloatCVar(std::string name, float value, float min, float max);
		FloatCVar* FindFloatCVar(std::string_view name);

	private:
		std::map<std::string, FloatCVar, std::less<>> floatCVars_;
	};

	extern CommandSystem* GCommandSystem;


}
