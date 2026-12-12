#include "Core/stdheader.h"
#include "Resource/FileSystem.h"

#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace Aurora
{

string File::ReadAsString()
{
	if (Size() == 0 || mBinary)
	{
		return string();
	}

	string s(Size() + 1, '\0');
	Read(&s[0], static_cast<int>(Size()));
	s.resize(std::strlen(s.c_str()));
	return s;
}

class FileLocal : public File
{
public:
	FileLocal(FILE* pf, const string& pathname, bool Binary);
	~FileLocal() override;

	size_t	Size() const override;
	bool	Read(void* data, int size) override;
	void	Seek(size_t pos) override;
	void	Close() override;

	const string& Pathname() const override;

private:
	FILE*	mPtr;
	size_t	mSize;
	string	mPathName;
};

FileLocal::FileLocal(FILE* pf, const string& pathname, bool Binary)
	: File(Binary), mPtr(pf), mPathName(pathname)
{
	fseek(pf, 0, SEEK_END);
	const long pos = ftell(pf);
	mSize = pos > 0 ? static_cast<size_t>(pos) : 0;
	fseek(pf, 0, SEEK_SET);
}

FileLocal::~FileLocal()
{
	if (mPtr != nullptr)
	{
		fclose(mPtr);
		mPtr = nullptr;
	}
}

const string& FileLocal::Pathname() const
{
	return mPathName;
}

size_t FileLocal::Size() const
{
	return mSize;
}

bool FileLocal::Read(void* data, int size)
{
	if (mPtr == nullptr || size < 0)
	{
		return false;
	}
	return size == 0 || fread(data, 1, static_cast<size_t>(size), mPtr) == static_cast<size_t>(size);
}

void FileLocal::Seek(size_t pos)
{
	if (mPtr != nullptr)
	{
		fseek(mPtr, static_cast<long>(pos), SEEK_SET);
	}
}

void FileLocal::Close()
{
	delete this;
}

StringBuffer::StringBuffer(const string& pathName)
{
	if (GFileSys != nullptr)
	{
		FilePtr file(GFileSys->OpenFile(pathName, false));
		ReadFile(file.get());
	}
}

StringBuffer::StringBuffer(File* file)
{
	ReadFile(file);
}

StringBuffer::~StringBuffer()
{
	delete[] buffer_;
}

void StringBuffer::ReadFile(File* file)
{
	if (file == nullptr)
	{
		return;
	}

	size_ = static_cast<int32>(file->Size()) + 1;
	buffer_ = new char[size_];
	file->Read(buffer_, size_ - 1);
	buffer_[size_ - 1] = '\0';
}

char* StringBuffer::Ptr()
{
	return buffer_;
}

const char* StringBuffer::Ptr() const
{
	return buffer_;
}

String FileSystem::CombinePath(const String& InBasePath, const String& SubPath)
{
	const int Position = static_cast<int>(InBasePath.find_last_not_of("\\/"));
	return InBasePath.substr(0, static_cast<size_t>(Position + 1)) + '/' + SubPath;
}

FilePtr FileSystem::OpenLocalFile(const std::filesystem::path& path)
{
#if defined(_WIN32)
	auto* stream = _wfopen(path.c_str(), L"rb");
#else
	auto* stream = fopen(path.c_str(), "rb");
#endif
	return stream ? FilePtr(new FileLocal(stream, path.u8string(), true)) : FilePtr{};
}

File* FileSystem::OpenLocalFileRaw(const string& pathname, bool binary)
{
	FILE* pf = fopen(pathname.c_str(), binary ? "rb" : "r");
	if (pf == nullptr)
	{
		return nullptr;
	}
	return new FileLocal(pf, pathname, binary);
}

std::vector<uint8_t> FileSystem::ReadLocalBytes(const std::filesystem::path& path, size_t limit)
{
	auto file = OpenLocalFile(path);
	if (!file)
		throw std::runtime_error("cannot open " + path.u8string());
	const auto size = file->Size();
	if (size > limit || size > static_cast<size_t>((std::numeric_limits<int>::max)()))
		throw std::runtime_error("file exceeds read limit: " + path.u8string());
	std::vector<uint8_t> bytes(size);
	if (!file->Read(bytes.data(), static_cast<int>(size)))
		throw std::runtime_error("short read: " + path.u8string());
	return bytes;
}

}  // namespace Aurora
