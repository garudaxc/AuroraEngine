#include "Resource/FileSystem.h"

#include <stdexcept>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <cstdlib>
#include <unistd.h>
#endif

namespace Aurora
{
	FileReplacement::FileReplacement(const std::filesystem::path& destination)
		: destination_(std::filesystem::absolute(destination))
	{
		const auto directory = destination_.parent_path();
		std::filesystem::create_directories(directory);
#if defined(_WIN32)
		wchar_t file[MAX_PATH]{};
		if (!GetTempFileNameW(directory.c_str(), L"ga", 0, file))
			throw std::runtime_error("cannot create temporary file for " + destination_.u8string());
		temporary_ = file;
#else
		auto pattern = (directory / ".ga-XXXXXX").string();
		const auto fd = mkstemp(pattern.data());
		if (fd < 0)
			throw std::runtime_error("cannot create temporary file for " + destination_.u8string());
		close(fd);
		temporary_ = pattern;
#endif
	}

	FileReplacement::~FileReplacement()
	{
		if (!temporary_.empty())
		{
			std::error_code error;
			std::filesystem::remove(temporary_, error);
		}
	}

	void FileReplacement::Commit()
	{
#if defined(_WIN32)
		if (!MoveFileExW(temporary_.c_str(), destination_.c_str(), MOVEFILE_REPLACE_EXISTING))
			throw std::runtime_error("cannot replace " + destination_.u8string() +
				" (Win32 error " + std::to_string(GetLastError()) + ")");
#else
		std::filesystem::rename(temporary_, destination_);
#endif
		temporary_.clear();
	}

	bool FileReplacement::CommitIfMissing()
	{
#if defined(_WIN32)
		if (MoveFileW(temporary_.c_str(), destination_.c_str()))
		{
			temporary_.clear();
			return true;
		}
		const auto error = GetLastError();
		if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS)
			return false;
		throw std::system_error(static_cast<int>(error), std::system_category(),
			"cannot create " + destination_.u8string());
#else
		// Publish the complete file without replacing an existing name.
		if (link(temporary_.c_str(), destination_.c_str()) == 0)
			return true;
		const auto error = errno;
		if (error == EEXIST)
			return false;
		throw std::system_error(error, std::generic_category(), "cannot create " + destination_.u8string());
#endif
	}
}
