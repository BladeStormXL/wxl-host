// The client's lookup of a name, rebuilt in the engine (ClientFiles.hpp): System_SFile2::FindFile 0x00424780 with
// its three ways, the old lookup on disk (OldFindFile 0x00421CC0), the table of loose files of the game folder
// (flags & 3, DiskHash) and the archive chain (ResolveInChain 0x0045FA10); and the helpers on the client's paths.

#include "Internal/ClientFilesState.hpp"

#include "wxl/host/assets/Path.hpp"

#include <windows.h>

#include <format>

namespace wxl::host::assets::internal::client {

    std::wstring DiskKey(const std::filesystem::path& path) {
        std::wstring key = std::filesystem::weakly_canonical(path).native();
        CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
        return key;
    }

    int Probe(const std::wstring& path) {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            return 0;
        }
        return (attributes & FILE_ATTRIBUTE_DIRECTORY) ? 2 : 1;
    }

    std::string_view FileNameOf(std::string_view name) {
        const size_t slash = name.find_last_of("\\/");
        return slash == std::string_view::npos ? name : name.substr(slash + 1);
    }

    core::Error NotFound(std::string_view what) {
        return core::Error{std::format("not found: {}", what.substr(0, 512)), error::kFileNotFound};
    }

} // namespace wxl::host::assets::internal::client

namespace wxl::host::assets {

    using internal::DiskFileType;
    using internal::client::FileNameOf;
    using internal::client::Found;
    using internal::client::Probe;
    using internal::ClientNameOnDisk;

    std::filesystem::path ClientPath(std::string_view path) {
        return std::filesystem::path(ClientNameOnDisk(path));
    }

    std::string PathText(const std::filesystem::path& path) {
        return internal::ToUtf8(path.native());
    }

    Found ClientFiles::State::OldFindFile(std::string_view name) {
        // The base path is already a path of the disk; what the client appends to it is UTF-8 that its file layer
        // turns into the ANSI code page (GetFileInfo 0x00454CF0).
        const std::wstring& base = options.basePath.native();
        const auto disk = [&](std::wstring_view a, std::string_view b, std::string_view c = {}, std::string_view d = {}) {
            std::string rest;
            rest.append(b).append(c).append(d);
            return std::wstring(a) + ClientNameOnDisk(rest);
        };
        const auto file = [](std::wstring path) { return Found{Found::Kind::Disk, 0, {}, std::move(path)}; };
        const Found unopenable{Found::Kind::Unopenable};
        const std::wstring basePath = options.basePath.empty() ? std::wstring() : base + (base.ends_with(L'\\') ? L"" : L"\\");
        const std::wstring_view none;
        if (std::wstring p = disk(basePath, name); Probe(p) == 1) {
            return file(p);
        }
        if (const size_t slash = name.find_last_of('\\'); slash != std::string_view::npos) {
            if (std::wstring p = disk(basePath, name.substr(slash + 1)); Probe(p) == 1) {
                return file(p);
            }
        }
        if (std::wstring p = disk(basePath, options.dataPath, name); const int kind = Probe(p)) {
            return kind == 1 ? file(p) : Found{};
        }
        if (std::wstring p = disk(basePath, options.dataPath, name, ".bz"); const int kind = Probe(p)) {
            return kind == 1 ? unopenable : Found{};
        }
        if (!basePath.empty()) {
            if (std::wstring p = disk(none, options.dataPath, name); Probe(p) == 1) {
                return file(p);
            }
            if (std::wstring p = disk(none, options.dataPath, name, ".bz"); Probe(p) == 1) {
                return unopenable;
            }
        }
        if (std::wstring p = disk(basePath, options.dataPath, name, ".MPQ"); const int kind = Probe(p)) {
            return kind == 1 ? unopenable : Found{};
        }
        if (!options.dataPath2.empty()) {
            if (std::wstring p = disk(basePath, options.dataPath2, name); const int kind = Probe(p)) {
                return kind == 1 ? file(p) : Found{};
            }
        }
        return FindInChain(name);
    }

    Found ClientFiles::State::FindInChain(std::string_view name) {
        if (name.size() > limits.maxPathBytes) {
            return {};
        }
        thread_local std::string normalised;
        NormalizePath(name, normalised);
        return WithChain([&] {
            Found found;
            if (ResolveInChain(normalised, found.archive, found.entry)) {
                found.kind = Found::Kind::Chain;
            }
            return found;
        });
    }

    Found ClientFiles::State::FindFile(std::string_view name, uint32_t flags) {
        if (flags & lookup::kChainOnly) {
            return FindInChain(name);
        }
        if ((flags & lookup::kOldFindFile) || (name.size() >= 2 && name[0] == '\\' && name[1] == '\\') ||
            (name.size() >= 2 && name[1] == ':')) {
            return OldFindFile(name);
        }
        if (flags & 3) {
            const std::shared_ptr<internal::DiskHash> disk = CurrentDiskHash();
            const internal::DiskHash::Entry* entry = nullptr;
            if (flags & 2) {
                entry = disk->Find(FileNameOf(name));
            }
            if (entry == nullptr) {
                entry = disk->Find(name);
            }
            if (!diskHashLogged.exchange(true)) {
                log.Info("assets: loose files of the game folder listed for the flags & 3 lookups (BuildFileSystemHash "
                         "0x00424690): {} names in {:.1f} ms",
                         disk->Size(), disk->BuildMilliseconds());
            }
            if (entry != nullptr) {
                if (entry->type != DiskFileType::Plain) {
                    return Found{Found::Kind::Unopenable};
                }
                return Found{Found::Kind::Disk, 0, {}, entry->fullPath}; // entries live as long as `disk`
            }
        }
        return FindInChain(name);
    }

} // namespace wxl::host::assets
