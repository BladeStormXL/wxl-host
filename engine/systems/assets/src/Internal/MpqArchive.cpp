// An MPQ archive through StormLib (MpqArchive.hpp). StormLib calls used: SFileOpenArchive,
// SFileOpenFileEx, SFileGetFileSize, SFileGetFileInfo (a file's entry number and flags, the archive's
// counts and sector size), SFileSetFilePointer, SFileReadFile (StormLib's README and StormLib.h, v9.40).

#include "Internal/MpqArchive.hpp"

#include "Internal/Inflate.hpp"
#include "Internal/MpqHeader.hpp"
#include "Internal/Win32Files.hpp"
#include "wxl/host/assets/Path.hpp"

#include <StormLib.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <format>
#include <mutex>

namespace wxl::host::assets::internal {

    namespace {

        // Every handle reads by name only. StormLib's own loading of the name list costs seconds on the
        // largest archives (5.8 s for a 118 769 name list, measured on 2026-11-07), where reading the list
        // and looking each name up ourselves takes tens of milliseconds: List() does the latter.
        constexpr DWORD kOpenFlags = MPQ_OPEN_READ_ONLY | MPQ_OPEN_NO_LISTFILE | MPQ_OPEN_NO_ATTRIBUTES;

        // The archive's own files, which its name list may leave out.
        constexpr std::array<std::string_view, 3> kInternalNames = {"(listfile)", "(attributes)", "(signature)"};

        // The longest name any limit allows: the size of the stack buffer a name is copied to.
        constexpr size_t kNameBufferBytes = Limits::kPathBytesCeiling + kViewPrefixRoom;

        core::Error StormError(std::string_view what, std::string_view path) {
            const DWORD code = GetLastError();
            return core::Error{std::format("{} {}: StormLib error {}", what, path.substr(0, kNameBufferBytes), code),
                               static_cast<int64_t>(code)};
        }

        // StormLib fills its hashing tables when the first archive of the process opens, with no lock,
        // and the mount opens archives on several threads. So opens run one at a time until one has
        // succeeded (which proves the tables are filled), and side by side afterwards.
        std::mutex g_firstOpenGate;
        std::atomic<bool> g_libraryReady{false};

        bool OpenArchiveHandle(const std::filesystem::path& path, HANDLE& handle) {
            if (!g_libraryReady.load(std::memory_order_acquire)) {
                const std::lock_guard gate(g_firstOpenGate);
                if (!g_libraryReady.load(std::memory_order_acquire)) {
                    const bool opened = SFileOpenArchive(path.c_str(), 0, kOpenFlags, &handle);
                    const DWORD code = GetLastError();
                    if (opened) {
                        g_libraryReady.store(true, std::memory_order_release);
                    }
                    SetLastError(code);
                    return opened;
                }
            }
            return SFileOpenArchive(path.c_str(), 0, kOpenFlags, &handle);
        }

        // "File00000012.ext": StormLib's own name for the entry of that number. When no entry carries
        // the hash of such a name, StormLib opens the entry by its number instead: any file of the
        // archive, under a name nobody gave it.
        bool IsEntryNumberName(std::string_view name) noexcept {
            constexpr std::string_view kStem = "file";
            constexpr size_t kDigits = 8;
            if (name.size() <= kStem.size() + kDigits || name[kStem.size() + kDigits] != '.') {
                return false;
            }
            for (size_t i = 0; i < kStem.size(); ++i) {
                if (FoldPathChar(name[i]) != kStem[i]) {
                    return false;
                }
            }
            return std::all_of(name.begin() + kStem.size(), name.begin() + kStem.size() + kDigits,
                               [](char c) { return c >= '0' && c <= '9'; });
        }

        // Opens @p name by the hash of its name, and by nothing else. Refused, as absent: a name longer
        // than @p maxNameBytes, one holding a zero byte (the C string StormLib reads would stop there
        // and name another file), and an entry-number name.
        bool OpenByHash(HANDLE archive, std::string_view name, size_t maxNameBytes, HANDLE& file) {
            if (name.empty() || name.size() > maxNameBytes || name.find('\0') != std::string_view::npos ||
                IsEntryNumberName(name)) {
                SetLastError(ERROR_FILE_NOT_FOUND);
                return false;
            }
            std::array<char, kNameBufferBytes + 1> text;
            std::memcpy(text.data(), name.data(), name.size());
            text[name.size()] = '\0';
            return SFileOpenFileEx(archive, text.data(), SFILE_OPEN_FROM_MPQ, &file);
        }

        struct FileFacts {
            DWORD entry = 0; ///< its number in the archive's file table
            DWORD flags = 0;
            DWORD size = 0;
        };

        // What the archive says of an open file; false when StormLib cannot tell (its "invalid size"
        // must never be taken for a size).
        bool ReadFacts(HANDLE file, FileFacts& facts) {
            facts.size = SFileGetFileSize(file, nullptr);
            return facts.size != SFILE_INVALID_SIZE &&
                   SFileGetFileInfo(file, SFileInfoFileIndex, &facts.entry, sizeof(facts.entry), nullptr) &&
                   SFileGetFileInfo(file, SFileInfoFlags, &facts.flags, sizeof(facts.flags), nullptr);
        }

        DWORD ArchiveCount(HANDLE archive, SFileInfoClass which) {
            DWORD count = 0;
            SFileGetFileInfo(archive, which, &count, sizeof(count), nullptr);
            return count;
        }

        // Listing, step 1: the archive's own name list, whole. No list, an unreadable one and one above
        // the file limit all read as an empty list: the archive's files are then unnamed.
        std::string ReadNameList(HANDLE archive, uint64_t maxFileBytes) {
            std::string list;
            HANDLE file = nullptr;
            if (!SFileOpenFileEx(archive, "(listfile)", SFILE_OPEN_FROM_MPQ, &file)) {
                return list;
            }
            const DWORD size = SFileGetFileSize(file, nullptr);
            if (size != SFILE_INVALID_SIZE && size != 0 && size <= maxFileBytes) {
                list.resize(size);
                DWORD read = 0;
                if (!SFileReadFile(file, list.data(), size, &read, nullptr)) {
                    read = 0;
                }
                list.resize(read);
            }
            SFileCloseFile(file);
            return list;
        }

        // Listing, step 2: the names of the list, one per line (';' also separates names in some
        // lists), trailing blanks removed. @p visit returns false to stop.
        template <class Visit>
        void ForEachListedName(std::string_view list, Visit&& visit) {
            for (size_t at = 0; at < list.size();) {
                const size_t end = std::min(list.find_first_of("\r\n;", at), list.size());
                std::string_view name = list.substr(at, end - at);
                while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) {
                    name.remove_suffix(1);
                }
                if (!name.empty() && !visit(name)) {
                    return;
                }
                at = end + 1;
            }
        }

        // Takes @p prefix off @p path; false when the path is not under it.
        bool StripPrefix(std::string& path, std::string_view prefix) {
            if (prefix.empty()) {
                return true;
            }
            if (path.size() <= prefix.size() || !std::string_view(path).starts_with(prefix)) {
                return false;
            }
            path.erase(0, prefix.size());
            return true;
        }

        // The read itself, on a file just opened: its size as the caller knows it, the range inside
        // it, the position, then the bytes. The range is held against the size the archive gives here,
        // next to the read it protects, whatever the caller checked: in 64 bits, so that no sum wraps.
        core::Result<size_t> ReadOpenFile(HANDLE file, std::string_view path, uint64_t fileSize, uint64_t offset,
                                          std::span<std::byte> buffer) {
            const DWORD size = SFileGetFileSize(file, nullptr);
            if (size == SFILE_INVALID_SIZE || size != fileSize) {
                return core::Error{std::format("{}: size {} where {} was expected", path, size, fileSize)};
            }
            if (offset > size || buffer.size() > size - offset) {
                return core::Error{std::format("{}: the range {} + {} is outside its {} bytes", path, offset, buffer.size(), size),
                                   kOutOfRange};
            }
            if (buffer.empty()) {
                return size_t{0};
            }
            if (offset != 0 || SFileSetFilePointer(file, 0, nullptr, FILE_CURRENT) != 0) {
                // StormLib reads the low part as a signed value even with a high part given, so a
                // position of 2 GiB or more is not one it can take: the answer is checked. A handle
                // that read before (ReadRangesInto) is moved back to 0 too.
                LONG high = 0;
                if (SFileSetFilePointer(file, static_cast<LONG>(offset), &high, FILE_BEGIN) != offset || high != 0) {
                    return core::Error{std::format("{}: cannot move to byte {}", path, offset), kOutOfRange};
                }
            }
            DWORD read = 0;
            if (!SFileReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) || read != buffer.size()) {
                return StormError("cannot read file", path);
            }
            return static_cast<size_t>(read);
        }

    } // namespace

    core::Result<std::unique_ptr<MpqArchive>> MpqArchive::Open(const std::filesystem::path& path, uint32_t maxHandles,
                                                               const Limits& limits) {
        // The header first, before StormLib sizes its tables from it (MpqHeader.hpp).
        std::array<std::byte, kMpqHeaderBytes> start;
        const core::Result<FileStart> head = ReadFileStart(path, start);
        if (!head) {
            return head.error();
        }
        const core::Result<void> header =
            CheckMpqHeader(std::span(start).first(head.value().read), head.value().fileSize, limits.maxCompressedTableEntries);
        if (!header) {
            return core::Error{std::format("cannot open archive {}: {}", Narrow(path.native()), header.error().what)};
        }

        InstallInflater(); // before StormLib reads a sector (an archive's tables may be compressed)
        HANDLE handle = nullptr;
        if (!OpenArchiveHandle(path, handle)) {
            return StormError("cannot open archive", Narrow(path.native()));
        }
        return std::unique_ptr<MpqArchive>(new MpqArchive(path, handle, maxHandles, limits));
    }

    MpqArchive::MpqArchive(std::filesystem::path path, void* first, uint32_t maxHandles, const Limits& limits)
        : m_path(std::move(path)),
          m_limits(limits),
          m_maxNameBytes(limits.maxPathBytes + kViewPrefixRoom),
          m_sectorBytes(ArchiveCount(first, SFileMpqSectorSize)),
          m_handles(
              first, maxHandles,
              [](void* user) -> void* {
                  HANDLE handle = nullptr;
                  return OpenArchiveHandle(static_cast<const MpqArchive*>(user)->m_path, handle) ? handle : nullptr;
              },
              [](void* handle) { SFileCloseArchive(handle); }, this) {
    }

    // Listing, step 3: each name looked up once, by its normalised form (the one a read will ask for):
    // present or not, its size, its flags, its entry (two names that differ by case only reach the same
    // entry, which is listed once).
    ArchiveListing MpqArchive::List(std::string_view prefix) const {
        const HandlePool::Lease lease(m_handles);
        HANDLE archive = lease.get();
        const std::string list = ReadNameList(archive, m_limits.maxFileBytes);
        const std::string foldedPrefix = NormalizePath(prefix);
        const DWORD entryCount = ArchiveCount(archive, SFileMpqFileTableSize);
        const DWORD fileCount = ArchiveCount(archive, SFileMpqNumberOfFiles);

        ArchiveListing listing;
        if (foldedPrefix.empty()) {
            // A whole archive: about one name per entry, and paths no longer than the list they come from.
            listing.entries.reserve(entryCount);
            listing.paths.reserve(list.size());
        }
        std::vector<uint8_t> listed(entryCount, 0);
        uint32_t named = 0;
        uint64_t namesLeft = std::max<uint64_t>(m_limits.minNamesTried, uint64_t{m_limits.namesTriedPerEntry} * entryCount);
        std::string path;
        const auto lookUp = [&](std::string_view name) {
            if (named >= entryCount || namesLeft == 0) {
                return false; // every entry is listed, or this is not a list of this archive
            }
            --namesLeft;
            NormalizePath(name, path);
            HANDLE file = nullptr;
            if (!OpenByHash(archive, path, m_maxNameBytes, file)) {
                return true;
            }
            FileFacts facts;
            const bool known = ReadFacts(file, facts);
            SFileCloseFile(file);
            if (!known || facts.entry >= listed.size() || listed[facts.entry]) {
                return true;
            }
            listed[facts.entry] = 1;
            ++named;
            if (StripPrefix(path, foldedPrefix)) {
                listing.entries.push_back({static_cast<uint32_t>(listing.paths.size()), static_cast<uint32_t>(path.size()),
                                           facts.size, (facts.flags & MPQ_FILE_DELETE_MARKER) != 0,
                                           (facts.flags & MPQ_FILE_SINGLE_UNIT) != 0});
                listing.paths += path;
            }
            return true;
        };
        for (std::string_view name : kInternalNames) {
            lookUp(name);
        }
        ForEachListedName(list, lookUp);

        // What the archive holds beyond the named files.
        if (foldedPrefix.empty() && fileCount > named) {
            listing.unlisted = fileCount - named;
        }
        return listing;
    }

    MpqArchive::Probe MpqArchive::Find(std::string_view path) const {
        Probe probe;
        const HandlePool::Lease lease(m_handles);
        HANDLE file = nullptr;
        if (!OpenByHash(lease.get(), path, m_maxNameBytes, file)) {
            return probe;
        }
        FileFacts facts;
        const bool known = ReadFacts(file, facts);
        SFileCloseFile(file);
        if (known) {
            probe.deleted = (facts.flags & MPQ_FILE_DELETE_MARKER) != 0;
            probe.found = !probe.deleted;
            probe.oneUnit = (facts.flags & MPQ_FILE_SINGLE_UNIT) != 0;
            probe.size = facts.size;
        }
        return probe;
    }

    core::Result<size_t> MpqArchive::ReadInto(std::string_view path, uint64_t fileSize, uint64_t offset,
                                              std::span<std::byte> buffer) const {
        const HandlePool::Lease lease(m_handles);
        HANDLE file = nullptr;
        if (!OpenByHash(lease.get(), path, m_maxNameBytes, file)) {
            return StormError("cannot open file", path);
        }
        core::Result<size_t> read = ReadOpenFile(file, path, fileSize, offset, buffer);
        SFileCloseFile(file);
        return read;
    }

    core::Result<size_t> MpqArchive::ReadRangesInto(std::string_view path, uint64_t fileSize, std::span<const FileRange> ranges) const {
        const HandlePool::Lease lease(m_handles);
        HANDLE file = nullptr;
        if (!OpenByHash(lease.get(), path, m_maxNameBytes, file)) {
            return StormError("cannot open file", path);
        }
        size_t total = 0;
        for (const FileRange& range : ranges) {
            core::Result<size_t> read = ReadOpenFile(file, path, fileSize, range.offset, range.bytes);
            if (!read) {
                SFileCloseFile(file);
                return read;
            }
            total += read.value();
        }
        SFileCloseFile(file);
        return total;
    }

} // namespace wxl::host::assets::internal
