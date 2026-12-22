// The engine's side of the client's file layer (ClientFiles.hpp): the service's start, its open files and their
// reads. The chain is in ClientFilesChain.cpp, the lookup in ClientFilesLookup.cpp, the diagnosis of missing names
// in ClientFilesDiagnosis.cpp (Internal/ClientFilesState.hpp).

#include "Internal/ClientFilesState.hpp"

#include "Internal/MountedChain.hpp"

#include "wxl/host/assets/Path.hpp"

#include <windows.h>

#include <algorithm>
#include <format>
#include <thread>
#include <utility>

namespace wxl::host::assets {

    using internal::IndexEntry;
    using internal::LooseFolder;
    using internal::MpqArchive;
    using internal::client::ChainEntry;
    using internal::client::Found;
    using internal::client::OpenFile;
    using internal::client::Source;
    using internal::client::NotFound;
    using internal::DiskHandle;
    using internal::ReadDiskFile;
    using internal::ReadHandleAt;

    void ClientFiles::State::AttachHandle(OpenFile& file) const {
        if (!options.keepHandles || file.loose == nullptr || !file.source || !file.source->folder) {
            return;
        }
        file.handle = std::make_shared<DiskHandle>();
        file.handle->path = file.source->folder->DiskPath(*file.loose).native();
        file.handle->unbuffered = options.coldReads;
    }

    FileToken ClientFiles::State::AddFile(OpenFile file) {
        std::lock_guard lock(filesMutex);
        uint32_t slot = 0;
        if (!freeFiles.empty()) {
            slot = freeFiles.front();
            freeFiles.erase(freeFiles.begin()); // GUESSED: oldest freed first, as the engine's handles
            // (wxl_docs: host/architecture/design-patterns.md#handles-instead-of-pointers)
            // 12 bits of generation above 20 bits of slot (same page), never 0.
            file.generation = static_cast<uint16_t>(files[slot].generation % 4095 + 1);
            files[slot] = std::move(file);
        } else {
            slot = static_cast<uint32_t>(files.size());
            files.push_back(std::move(file));
        }
        files[slot].used = true;
        ++openFiles;
        return (slot + 1) | (static_cast<uint32_t>(files[slot].generation) << 20);
    }

    FileLayout ClientFiles::State::LayoutOf(const OpenFile& file) const {
        FileLayout out;
        out.size = file.size;
        out.origin = file.origin;
        out.sectorBytes = file.source && file.source->archive != nullptr ? internal::SectorBytesOf(*file.source->archive, file.oneUnit)
                                                                         : internal::kLooseSectorBytes;
        return out;
    }

    bool ClientFiles::State::GetFile(FileToken token, OpenFile& out) {
        const uint32_t slot = (token & 0xFFFFF) - 1;
        const auto generation = static_cast<uint16_t>(token >> 20);
        std::lock_guard lock(filesMutex);
        if (slot >= files.size() || !files[slot].used || files[slot].generation != generation) {
            return false;
        }
        out = files[slot];
        return true;
    }

    ClientFiles::ClientFiles(std::unique_ptr<State> state) noexcept : m_state(std::move(state)) {
    }

    ClientFiles::~ClientFiles() = default;

    core::Result<std::unique_ptr<ClientFiles>> ClientFiles::Start(const ClientFilesOptions& options, core::Logger log) {
        auto state = std::make_unique<State>();
        state->options = options;
        if (state->options.basePath.empty()) {
            state->options.basePath = std::filesystem::current_path();
        }
        state->log = log;
        state->limits = internal::Honoured(options.limits);
        const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
        state->handlesPerArchive =
            options.handlesPerArchive != 0 ? options.handlesPerArchive : std::min(hardware, MountOptions::kDefaultHandleCap);
        state->diskHash = std::make_shared<internal::DiskHash>(state->options.basePath, state->options.dataPath, state->options.dataPath2);

        auto files = std::unique_ptr<ClientFiles>(new ClientFiles(std::move(state)));
        if (!options.locale.empty()) {
            files->PrefetchChain(options.locale);
        }
        return files;
    }

    void ClientFiles::SetDataPath2(std::string_view dataPath2) {
        State* state = m_state.get();
        std::string path(dataPath2);
        if (!path.empty() && path.back() != '\\' && path.back() != '/') {
            path.push_back('\\'); // SFile::SetDataPathAlternate 0x00421B50 adds the separator
        }
        std::lock_guard lock(state->diskHashLock);
        if (path == state->options.dataPath2) {
            return;
        }
        // SFile::RebuildHash 0x00423D70 follows it in InitializeGlobal: the table is listed again at its next use.
        state->options.dataPath2 = path;
        state->diskHash = std::make_shared<internal::DiskHash>(state->options.basePath, state->options.dataPath, path);
        state->diskHashLogged = false;
        state->log.Info("assets: the client's data path 2 is now '{}' (SetDataPathAlternate 0x00421B50); the loose files table is "
                        "listed again at its next use",
                        path);
    }

    void ClientFiles::RefreshLooseFiles() {
        State* state = m_state.get();
        // A new table, not yet listed, in place of the old one: a lookup that already took the old one finishes on
        // it (it holds its own reference), every later one lists the folders again, once, under the table's lock.
        // The old one is freed outside the lock, by this call or by the last lookup that still holds it: some tens of
        // milliseconds for a hundred thousand names, during which the lock is free. The caller still waits for it.
        std::shared_ptr<internal::DiskHash> old;
        {
            std::lock_guard lock(state->diskHashLock);
            old = std::exchange(state->diskHash, std::make_shared<internal::DiskHash>(state->options.basePath, state->options.dataPath,
                                                                                      state->options.dataPath2));
            state->diskHashLogged = false;
        }
    }

    core::Result<ClientFiles::State::OpenFile> ClientFiles::State::Locate(ArchiveToken archive, std::string_view name, uint32_t flags,
                                                                     bool attach) {
        OpenFile file;
        if (archive != 0) {
            // OpenEx on an explicit archive: that archive only, no deletion marker beyond it.
            {
                std::shared_lock lock(chainMutex);
                if (archive > entries.size() || !entries[archive - 1].open) {
                    return core::Error{"no such archive", error::kInvalidHandle};
                }
                file.source = entries[archive - 1].source;
            }
            const std::string normalised = NormalizePath(name);
            if (file.source->folder) {
                file.loose = file.source->folder->Find(normalised);
                if (file.loose == nullptr) {
                    return NotFound(name);
                }
                file.size = file.loose->size;
                if (attach) {
                    AttachHandle(file);
                }
            } else {
                file.name = file.source->ArchiveName(normalised);
                const MpqArchive::Probe probe = file.source->archive->Find(file.name);
                if (!probe.found) {
                    return NotFound(name);
                }
                file.size = probe.size;
                file.oneUnit = probe.oneUnit;
            }
            file.origin = FileOrigin::Archive;
        } else {
            Found found = FindFile(name, flags);
            switch (found.kind) {
            case Found::Kind::None:
                return NotFound(name);
            case Found::Kind::Unopenable:
                return core::Error{std::format("{}: a compressed or archive file on disk, which the client does not open", name),
                                   error::kNotSupported};
            case Found::Kind::Disk: {
                WIN32_FILE_ATTRIBUTE_DATA data{};
                if (!GetFileAttributesExW(found.disk.c_str(), GetFileExInfoStandard, &data)) {
                    return NotFound(name);
                }
                file.disk = std::move(found.disk);
                file.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                file.origin = FileOrigin::Disk;
                break;
            }
            case Found::Kind::Chain: {
                std::shared_lock lock(chainMutex);
                file.source = entries[found.archive].source;
                lock.unlock();
                if (file.source->folder) {
                    file.loose = &file.source->folder->Files()[found.entry.local];
                    if (attach) {
                        AttachHandle(file);
                    }
                } else {
                    file.name = file.source->ArchiveName(NormalizePath(name));
                }
                file.size = found.entry.size;
                file.oneUnit = found.entry.IsOneUnit();
                file.origin = FileOrigin::Chain;
                break;
            }
            }
        }
        if (file.size > limits.maxFileBytes) {
            return core::Error{std::format("{}: {} bytes, above the limit of {}", name, file.size, limits.maxFileBytes),
                               internal::kTooLarge};
        }
        return file;
    }

    core::Result<OpenedFile> ClientFiles::Open(ArchiveToken archive, std::string_view name, uint32_t flags) {
        core::Result<OpenFile> located = m_state->Locate(archive, name, flags, true);
        if (!located) {
            return located.error();
        }
        OpenFile& file = located.value();
        const uint64_t size = file.size;
        const FileOrigin origin = file.origin;
        return OpenedFile{m_state->AddFile(std::move(file)), size, origin};
    }

    bool ClientFiles::Exists(std::string_view name, uint32_t flags) {
        return m_state->FindFile(name, flags).kind != Found::Kind::None;
    }

    core::Result<FileLayout> ClientFiles::Layout(std::string_view name, uint32_t flags) {
        core::Result<OpenFile> located = m_state->Locate(0, name, flags, false);
        if (!located) {
            return located.error();
        }
        return m_state->LayoutOf(located.value());
    }

    std::filesystem::path ClientFiles::LoosePath(std::string_view name, uint32_t flags) {
        core::Result<OpenFile> located = m_state->Locate(0, name, flags, false);
        if (!located) {
            return {};
        }
        const OpenFile& file = located.value();
        if (file.loose != nullptr && file.source && file.source->folder) {
            return file.source->folder->DiskPath(*file.loose);
        }
        if (!file.disk.empty()) {
            return std::filesystem::path(file.disk);
        }
        return {};
    }

    core::Result<size_t> ClientFiles::ReadRanges(std::string_view name, std::span<const FileRange> ranges, uint32_t flags,
                                                 FileLayout* layout) {
        core::Result<OpenFile> located = m_state->Locate(0, name, flags, false);
        if (!located) {
            return located.error();
        }
        const OpenFile& file = located.value();
        if (layout != nullptr) {
            *layout = m_state->LayoutOf(file);
        }
        // Every range checked before any is read: the offset and the count are the caller's, compared in 64 bits and
        // without a sum, so that no pair of them can wrap into the file.
        for (const FileRange& range : ranges) {
            if (range.offset > file.size || range.bytes.size() > file.size - range.offset) {
                return core::Error{std::format("{}: the range {} + {} is outside its {} bytes", name, range.offset, range.bytes.size(),
                                               file.size),
                                   error::kHandleEof};
            }
        }
        if (file.source && file.source->archive != nullptr) {
            return file.source->archive->ReadRangesInto(file.name, file.size, ranges);
        }
        size_t total = 0;
        for (const FileRange& range : ranges) {
            if (range.bytes.empty()) {
                continue;
            }
            core::Result<size_t> read = file.loose != nullptr ? file.source->folder->ReadInto(*file.loose, range.offset, range.bytes)
                                                              : ReadDiskFile(file.disk, range.offset, range.bytes);
            if (!read) {
                return read;
            }
            if (read.value() != range.bytes.size()) {
                // A loose file that the disk no longer holds as the lookup saw it.
                return core::Error{std::format("{}: {} bytes read of the range {} + {}", name, read.value(), range.offset,
                                               range.bytes.size()),
                                   error::kHandleEof};
            }
            total += read.value();
        }
        return total;
    }

    core::Result<size_t> ClientFiles::Read(FileToken token, uint64_t offset, std::span<std::byte> buffer, ReadInfo* info) {
        OpenFile file;
        if (!m_state->GetFile(token, file)) {
            return core::Error{"no such file", error::kInvalidHandle};
        }
        if (offset >= file.size || buffer.empty()) {
            return size_t{0};
        }
        buffer = buffer.first(static_cast<size_t>(std::min<uint64_t>(buffer.size(), file.size - offset)));
        if (file.handle) {
            const HANDLE handle = file.handle->Get(info != nullptr ? &info->touchMicros : nullptr);
            if (handle == INVALID_HANDLE_VALUE) {
                return core::Error{"cannot open a loose file", static_cast<int64_t>(file.handle->error)};
            }
            return ReadHandleAt(handle, file.handle->unbuffered, offset, buffer);
        }
        if (!file.disk.empty()) {
            return ReadDiskFile(file.disk, offset, buffer);
        }
        if (file.loose != nullptr) {
            return file.source->folder->ReadInto(*file.loose, offset, buffer);
        }
        return file.source->archive->ReadInto(file.name, file.size, offset, buffer);
    }

    void ClientFiles::Touch(FileToken token, uint32_t bytes, ReadInfo* info) {
        OpenFile file;
        if (!m_state->GetFile(token, file) || !file.handle) {
            return;
        }
        const HANDLE handle = file.handle->Get(info != nullptr ? &info->touchMicros : nullptr);
        if (handle == INVALID_HANDLE_VALUE || bytes == 0 || file.size == 0) {
            return;
        }
        thread_local std::vector<std::byte> scratch;
        const size_t n = static_cast<size_t>(std::min<uint64_t>(bytes, file.size));
        if (scratch.size() < n) {
            scratch.resize(n);
        }
        (void)ReadHandleAt(handle, file.handle->unbuffered, 0, std::span(scratch.data(), n));
    }

    bool ClientFiles::Touched(FileToken token) {
        OpenFile file;
        if (!m_state->GetFile(token, file)) {
            return true;
        }
        return !file.handle || file.handle->opened.load(std::memory_order_acquire);
    }

    void ClientFiles::SetReleaser(std::function<void(std::shared_ptr<void>)> releaser) {
        m_state->releaser = std::move(releaser);
    }

    bool ClientFiles::Close(FileToken token) {
        const uint32_t slot = (token & 0xFFFFF) - 1;
        const auto generation = static_cast<uint16_t>(token >> 20);
        std::shared_ptr<DiskHandle> handle;
        {
            std::lock_guard lock(m_state->filesMutex);
            if (slot >= m_state->files.size() || !m_state->files[slot].used || m_state->files[slot].generation != generation) {
                return false;
            }
            OpenFile& file = m_state->files[slot];
            file.used = false;
            handle = std::move(file.handle);
            file.source.reset();
            file.disk.clear();
            file.name.clear();
            file.loose = nullptr;
            m_state->freeFiles.push_back(slot);
            --m_state->openFiles;
        }
        // The handle's close (an antivirus may scan then) goes where the caller said, outside the lock.
        if (handle && handle->opened.load(std::memory_order_acquire) && m_state->releaser) {
            m_state->releaser(std::move(handle));
        }
        return true;
    }

    size_t ClientFiles::OpenFileCount() {
        std::lock_guard lock(m_state->filesMutex);
        return m_state->openFiles;
    }

} // namespace wxl::host::assets
