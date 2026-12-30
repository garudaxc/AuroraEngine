#include "MobilePreview.h"
#include <Windows.h>
#include <bcrypt.h>
#include <array>
#include <fstream>
#include <set>
#include <stdexcept>

namespace CharacterSample
{
namespace fs = std::filesystem;
namespace
{
void Check(NTSTATUS result)
{
    if (result < 0) throw std::runtime_error("Mobile Preview: SHA-256 verification failed.");
}

struct Sha256
{
    BCRYPT_ALG_HANDLE provider{};
    Sha256() { Check(BCryptOpenAlgorithmProvider(&provider, BCRYPT_SHA256_ALGORITHM, nullptr, 0)); }
    ~Sha256() { BCryptCloseAlgorithmProvider(provider, 0); }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    std::string Digest(const fs::path& path) const
    {
        struct Hash
        {
            BCRYPT_HASH_HANDLE handle{};
            ~Hash() { if (handle) BCryptDestroyHash(handle); }
        } hash;
        Check(BCryptCreateHash(provider, &hash.handle, nullptr, 0, nullptr, 0, 0));
        std::ifstream file(path, std::ios::binary);
        std::array<unsigned char, 32768> block;
        while (file)
        {
            file.read(reinterpret_cast<char*>(block.data()), block.size());
            if (file.gcount())
                Check(BCryptHashData(hash.handle, block.data(), static_cast<ULONG>(file.gcount()), 0));
        }
        if (file.bad() || !file.eof()) throw std::runtime_error("Cannot read " + path.u8string());
        unsigned char bytes[32];
        Check(BCryptFinishHash(hash.handle, bytes, sizeof(bytes), 0));
        constexpr char hex[] = "0123456789abcdef";
        std::string digest;
        digest.reserve(64);
        for (auto b : bytes)
        {
            digest += hex[b >> 4];
            digest += hex[b & 15];
        }
        return digest;
    }
};
}

nlohmann::json CheckMobilePublication(const fs::path& root)
{
    std::ifstream input(root / "manifest.json", std::ios::binary);
    if (!input)
        throw std::runtime_error("Mobile Preview resources missing at " + root.u8string() +
            ". Build CharacterSample with -Backend Vulkan -MobilePreview.");
    auto manifest = nlohmann::json::parse(input);
    const auto& files = manifest.at("files");
    if (manifest.at("version") != 1 || manifest.at("profile") != "mobile" || !files.is_object() ||
        !files.contains("assets/mobile.cfg") || !files.contains("assets/Xbot.glb") ||
        !files.contains("fbxviewer.vulkan/cluster-build-pretransform.cs.spv") ||
        !files.contains("fbxviewer.vulkan/forward-pbr-compact-solid.ps.spv"))
        throw std::runtime_error("Invalid Mobile Preview manifest. Rebuild with -MobilePreview.");

    // Enumerate actual files: reject stale loose shaders, and never follow a
    // manifest-supplied relative path outside the mobile publication.
    Sha256 sha;
    std::set<std::string> present;
    for (const auto& entry : fs::recursive_directory_iterator(root))
    {
        if (entry.is_symlink()) throw std::runtime_error("Unexpected link: " + entry.path().u8string());
        if (!entry.is_regular_file()) continue;
        const auto name = entry.path().lexically_relative(root).generic_u8string();
        if (name == "manifest.json") continue;
        if (!files.contains(name) || files.at(name) != sha.Digest(entry.path()))
            throw std::runtime_error("Unexpected or stale Mobile Preview file: " + name);
        present.insert(name);
    }
    if (present.size() != files.size())
    {
        for (auto it = files.begin(); it != files.end(); ++it)
            if (!present.count(it.key()))
                throw std::runtime_error("Missing Mobile Preview file: " + it.key());
        throw std::runtime_error("Incomplete Mobile Preview publication.");
    }
    manifest.erase("files");
    manifest["verified_files"] = present.size();
    return manifest;
}

bool RestartWithProfile(const fs::path& exe, const std::wstring& arguments, std::string& error)
{
    // The caller supplies only catalogue IDs, numeric values and fixed switches.
    std::wstring command = L"\"" + exe.wstring() + L"\" " + arguments;
    PROCESS_INFORMATION process{};
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, nullptr, &startup, &process))
    {
        error = "Could not restart CharacterSample (Windows error " + std::to_string(GetLastError()) + ").";
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}
}
