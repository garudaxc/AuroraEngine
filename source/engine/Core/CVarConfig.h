#pragma once

#include "Core/CmdSystem.h"

#include <filesystem>

namespace Aurora
{
	enum class CVarConfigStatus { Ok, Missing, ReadFailed, NoEntries, AlreadyExists, WriteFailed, InvalidValue };
	enum class CVarFileMode { Replace, CreateIfMissing };
	enum class CVarConfigIssue { Syntax, UnknownName, InvalidValue, LowerPriority };

	struct CVarConfigDiagnostic
	{
		std::size_t line;
		std::string name;
		CVarConfigIssue issue;
	};

	struct LoadReport
	{
		CVarConfigStatus status = CVarConfigStatus::Ok;
		std::filesystem::path path;
		std::size_t applied = 0;
		std::vector<CVarConfigDiagnostic> diagnostics;
		std::string error;
	};

	struct ExportFileReport
	{
		CVarConfigStatus status = CVarConfigStatus::Ok;
		std::size_t count = 0;
		CVarNameList unknownNames;
		std::string error;
	};

	struct ExportTextResult : ExportFileReport
	{
		std::string text;
	};

	LoadReport LoadCVarConfig(const std::filesystem::path& path);
	ExportTextResult ExportCVarConfigText(const CVarNameList& names);
	ExportFileReport ExportCVarConfigFile(const std::filesystem::path& path, const CVarNameList& names,
		CVarFileMode mode = CVarFileMode::Replace);
}
