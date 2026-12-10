#include "Core/CVarConfig.h"
#include "Resource/FileSystem.h"

#include <fstream>
#include <set>
#include <stdexcept>

namespace Aurora
{
	namespace
	{
		constexpr std::string_view Section = "[ConsoleVariables]";

		std::string_view Trim(std::string_view text)
		{
			constexpr std::string_view whitespace = " \t\r";
			const auto begin = text.find_first_not_of(whitespace);
			if (begin == std::string_view::npos)
				return {};
			return text.substr(begin, text.find_last_not_of(whitespace) - begin + 1);
		}

		void ApplyConfig(std::string_view contents, LoadReport& report)
		{
			if (contents.substr(0, 3) == "\xef\xbb\xbf")
				contents.remove_prefix(3);

			bool inSection = false;
			for (std::size_t lineNumber = 1; !contents.empty(); ++lineNumber)
			{
				const auto end = contents.find('\n');
				const auto line = Trim(contents.substr(0, end));
				contents.remove_prefix(end == std::string_view::npos ? contents.size() : end + 1);
				if (line.empty() || line.front() == ';')
					continue;
				if (line.front() == '[')
				{
					inSection = line == Section;
					if (line.back() != ']')
						report.diagnostics.push_back({lineNumber, {}, CVarConfigIssue::Syntax});
					continue;
				}
				if (!inSection)
					continue;

				const auto equal = line.find('=');
				const auto name = Trim(line.substr(0, equal));
				if (equal == std::string_view::npos || name.empty())
				{
					report.diagnostics.push_back({lineNumber, std::string(name), CVarConfigIssue::Syntax});
					continue;
				}
				const auto result = GetCommandSystem().SetCVarText(name, Trim(line.substr(equal + 1)),
					CVarSource::ConfigFile);
				switch (result)
				{
				case CVarSetResult::Applied:
					++report.applied;
					break;
				case CVarSetResult::UnknownName:
					report.diagnostics.push_back({lineNumber, std::string(name), CVarConfigIssue::UnknownName});
					break;
				case CVarSetResult::InvalidValue:
					report.diagnostics.push_back({lineNumber, std::string(name), CVarConfigIssue::InvalidValue});
					break;
				case CVarSetResult::LowerPriority:
					report.diagnostics.push_back({lineNumber, std::string(name), CVarConfigIssue::LowerPriority});
					break;
				}
			}
		}
	}

	LoadReport LoadCVarConfig(const std::filesystem::path& path)
	{
		LoadReport report;
		report.path = path;
		std::ifstream file(path, std::ios::binary);
		if (!file)
		{
			std::error_code error;
			const auto status = std::filesystem::symlink_status(path, error);
			if (status.type() == std::filesystem::file_type::not_found || error == std::errc::no_such_file_or_directory)
				report.status = CVarConfigStatus::Missing;
			else
			{
				report.status = CVarConfigStatus::ReadFailed;
				report.error = "cannot open " + path.u8string();
			}
			return report;
		}

		std::string contents;
		char buffer[4096];
		while (file.read(buffer, sizeof(buffer)))
			contents.append(buffer, sizeof(buffer));
		contents.append(buffer, static_cast<std::size_t>(file.gcount()));
		if (!file.eof() || file.bad())
		{
			report.status = CVarConfigStatus::ReadFailed;
			report.error = "cannot read " + path.u8string();
			return report;
		}

		ApplyConfig(contents, report);
		return report;
	}

	ExportTextResult ExportCVarConfigText(const CVarNameList& names)
	{
		ExportTextResult result;
		std::string text(Section);
		text += '\n';
		std::set<std::string_view> seen;
		for (const auto& name : names)
		{
			if (!seen.insert(name).second)
				continue;
			const auto* value = GetCommandSystem().FindCVar(name);
			if (!value)
			{
				result.unknownNames.push_back(name);
				continue;
			}
			try
			{
				text += name + '=' + FormatCVarValue(*value) + '\n';
				++result.count;
			}
			catch (const std::exception& exception)
			{
				result.status = CVarConfigStatus::InvalidValue;
				result.error = "cannot serialize " + name + ": " + exception.what();
				return result;
			}
		}
		if (result.count == 0)
			result.status = CVarConfigStatus::NoEntries;
		else
			result.text = std::move(text);
		return result;
	}

	ExportFileReport ExportCVarConfigFile(const std::filesystem::path& path, const CVarNameList& names,
		CVarFileMode mode)
	{
		auto generated = ExportCVarConfigText(names);
		ExportFileReport report = std::move(generated);
		if (report.status != CVarConfigStatus::Ok)
			return report;
		try
		{
			FileReplacement output(path);
			std::ofstream file(output.TemporaryPath(), std::ios::binary);
			file.write(generated.text.data(), static_cast<std::streamsize>(generated.text.size()));
			file.close();
			if (!file)
				throw std::runtime_error("could not write the configuration");
			if (mode == CVarFileMode::Replace)
				output.Commit();
			else if (!output.CommitIfMissing())
				report.status = CVarConfigStatus::AlreadyExists;
		}
		catch (const std::exception& exception)
		{
			report.status = CVarConfigStatus::WriteFailed;
			report.error = path.u8string() + ": " + exception.what();
		}
		return report;
	}
}
