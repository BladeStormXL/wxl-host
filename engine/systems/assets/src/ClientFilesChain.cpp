// The archive chain of ClientFiles (ClientFiles.hpp): the archives and folders the client asks for
// (SFile::OpenArchive 0x00421950, SFile::OpenPathAsArchive 0x00421A10, SFile::CloseArchive 0x00421720), the
// archives of the planned chain opened ahead of its requests, and the merged index of every open source, in the
// client's order, rebuilt at the next lookup after a change.

#include "Internal/ClientFilesState.hpp"

#include "Internal/Win32Files.hpp"
#include "wxl/host/assets/ArchiveChain.hpp"
#include "wxl/host/assets/Path.hpp"

#include <algorithm>
#include <atomic>
#include <format>
#include <thread>

namespace wxl::host::assets {

    using internal::IndexEntry;
    using internal::LooseFolder;
    using internal::MpqArchive;
    using internal::client::ChainEntry;
    using internal::client::Found;
    using internal::client::OpenFile;
    using internal::client::Source;
    using internal::client::DiskKey;
    using internal::client::NotFound;
    using internal::client::Probe;
    using internal::ClientNameOnDisk;

    std::filesystem::path ClientFiles::State::Resolve(std::string_view clientPath) const {
        std::filesystem::path path(ClientNameOnDisk(clientPath));
        return path.is_absolute() ? path : options.basePath / path;
    }

    core::Result<std::shared_ptr<ClientFiles::State::Source>> ClientFiles::State::OpenSource(const std::filesystem::path& disk) {
        const std::wstring key = DiskKey(disk);
        {
            std::lock_guard lock(prefetchMutex);
            if (const auto it = prefetched.find(key); it != prefetched.end()) {
                std::shared_ptr<Source> source = std::move(it->second);
                prefetched.erase(it);
                return source;
            }
        }
        return OpenSourceNow(disk);
    }

    core::Result<std::shared_ptr<ClientFiles::State::Source>> ClientFiles::State::OpenSourceNow(const std::filesystem::path& disk) {
        auto source = std::make_shared<Source>();
        source->disk = disk.native();
        const int kind = Probe(source->disk);
        if (kind == 0) {
            return NotFound(internal::Narrow(source->disk));
        }
        if (kind == 2) {
            // Mopaq::SFileOpenArchive 0x0045C480: a folder is an archive of loose files
            // (OpenDirectPathAsArchive 0x00453E30).
            core::Result<std::unique_ptr<LooseFolder>> folder = LooseFolder::Scan(disk);
            if (!folder) {
                return folder.error();
            }
            source->folder = std::move(folder.value());
            return source;
        }
        core::Result<std::unique_ptr<MpqArchive>> archive = MpqArchive::Open(disk, handlesPerArchive, limits);
        if (!archive) {
            return archive.error();
        }
        source->ownArchive = std::move(archive.value());
        source->archive = source->ownArchive.get();
        source->listing = source->archive->List();
        return source;
    }

    ArchiveToken ClientFiles::State::AddToChain(std::string requested, int32_t priority, std::shared_ptr<Source> source) {
        std::unique_lock lock(chainMutex);
        entries.push_back(ChainEntry{std::move(requested), priority, nextSequence++, std::move(source), true});
        dirty = true;
        return static_cast<ArchiveToken>(entries.size());
    }

    void ClientFiles::State::RebuildLocked() {
        order.clear();
        for (uint32_t i = 0; i < entries.size(); ++i) {
            if (entries[i].open) {
                order.push_back(i);
            }
        }
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            if (entries[a].priority != entries[b].priority) {
                return entries[a].priority > entries[b].priority;
            }
            return entries[a].sequence > entries[b].sequence; // GUESSED: the later of two equal priorities first
        });
        rank.assign(entries.size(), UINT32_MAX);
        unlisted.clear();
        auto fresh = std::make_unique<internal::FileIndex>();
        size_t total = 0;
        for (uint32_t i : order) {
            total += entries[i].source->FileCount();
        }
        fresh->Reserve(total);
        for (uint32_t r = 0; r < order.size(); ++r) {
            const uint32_t i = order[r];
            rank[i] = r;
            const Source& source = *entries[i].source;
            const auto id = static_cast<uint16_t>(i);
            if (source.folder) {
                const std::span<const LooseFolder::File> list = source.folder->Files();
                for (uint32_t f = 0; f < list.size(); ++f) {
                    fresh->AddIfAbsent(list[f].path, {static_cast<uint32_t>(list[f].size), id, 0, f});
                }
                continue;
            }
            for (const internal::ArchiveEntry& entry : source.listing.entries) {
                const uint16_t flags = (entry.deleted ? IndexEntry::kDeleted : uint16_t{0}) |
                                       (entry.oneUnit ? IndexEntry::kOneUnit : uint16_t{0});
                fresh->AddIfAbsent(source.listing.PathOf(entry), {entry.size, id, flags, 0});
            }
            if (source.listing.unlisted > 0) {
                unlisted.push_back(i);
            }
        }
        index = std::move(fresh);
        dirty = false;
        ++rebuilds;
    }

    bool ClientFiles::State::ResolveInChain(std::string_view path, uint32_t& archive, IndexEntry& out) const {
        const IndexEntry* entry = index->Find(path);
        const uint32_t limit = entry != nullptr ? rank[entry->source] : static_cast<uint32_t>(order.size());
        for (uint32_t i : unlisted) {
            if (rank[i] >= limit) {
                break;
            }
            const Source& source = *entries[i].source;
            const MpqArchive::Probe probe = source.archive->Find(source.ArchiveName(path));
            if (probe.found || probe.deleted) {
                archive = i;
                out = {probe.size, static_cast<uint16_t>(i),
                       static_cast<uint16_t>((probe.deleted ? IndexEntry::kDeleted : 0) | (probe.oneUnit ? IndexEntry::kOneUnit : 0)), 0};
                return probe.found; // ResolveInProvider: a deletion marker ends the search
            }
        }
        if (entry == nullptr || entry->IsDeleted()) {
            return false;
        }
        archive = entry->source;
        out = *entry;
        return true;
    }

    size_t ClientFiles::PrefetchChain(std::string_view localeView) {
        State* state = m_state.get();
        std::lock_guard once(state->prefetchOnce);
        if (state->prefetchDone) {
            return 0;
        }
        state->prefetchDone = true;
        const std::string locale(localeView);
        const auto started = std::chrono::steady_clock::now();
        const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
        const core::Logger& log = state->log;
        const ClientFilesOptions& options = state->options;
        // The chain the client will ask for, opened ahead on several threads. A planning failure is not
        // fatal: the requests then open their archives one by one.
        const std::filesystem::path data = state->options.basePath / std::filesystem::path(ClientNameOnDisk(state->options.dataPath));
        const std::vector<ListedEntry> root = internal::ListFolder(data);
        const std::vector<ListedEntry> localeFolder = internal::ListFolder(data / ClientNameOnDisk(locale));
        core::Result<ChainPlan> plan = PlanChain(root, localeFolder, locale, PatchNames::AnyName);
        std::vector<std::filesystem::path> toOpen;
        if (plan) {
            for (const PlannedSource& source : plan.value().sources) {
                state->planned.push_back(source.viewPrefix.empty() ? source.relativePath : source.relativePath + "\\alternate");
                if (source.viewPrefix.empty()) {
                    toOpen.push_back(data / internal::Widen(source.relativePath));
                }
            }
        } else {
            log.Warning("assets: no chain planned ahead ({}): archives open on request", plan.error().what);
        }
        std::vector<std::shared_ptr<Source>> opened(toOpen.size());
        std::atomic<uint32_t> next{0};
        const auto work = [&] {
            for (uint32_t i = next.fetch_add(1); i < toOpen.size(); i = next.fetch_add(1)) {
                core::Result<std::shared_ptr<Source>> source = state->OpenSourceNow(toOpen[i]);
                if (source) {
                    opened[i] = std::move(source.value());
                }
            }
        };
        const uint32_t threads = std::max<uint32_t>(
            1, std::min<uint32_t>(options.prefetchThreads == 0 ? hardware : options.prefetchThreads, static_cast<uint32_t>(toOpen.size())));
        {
            std::vector<std::jthread> helpers;
            for (uint32_t t = 1; t < threads; ++t) {
                helpers.emplace_back(work);
            }
            work();
        }
        size_t files = 0;
        size_t count = 0;
        for (size_t i = 0; i < opened.size(); ++i) {
            if (opened[i]) {
                opened[i]->prefetched = true;
                files += opened[i]->FileCount();
                ++count;
                std::lock_guard lock(state->prefetchMutex);
                state->prefetched.emplace(DiskKey(toOpen[i]), std::move(opened[i]));
            }
        }
        log.Info("assets: {} archives and patch folders of {} opened ahead in {:.0f} ms on {} threads ({} names), locale {}", count,
                 internal::Narrow(data.native()), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count(),
                 threads, files, locale);
        return count;
    }


    core::Result<ArchiveToken> ClientFiles::OpenArchive(std::string_view path, int32_t priority, uint32_t /*flags*/) {
        core::Result<std::shared_ptr<Source>> source = m_state->OpenSource(m_state->Resolve(path));
        if (!source) {
            return source.error();
        }
        return m_state->AddToChain(std::string(path), priority, std::move(source.value()));
    }

    core::Result<ArchiveToken> ClientFiles::OpenPathAsArchive(ArchiveToken parent, std::string_view prefix, int32_t priority,
                                                              uint32_t /*flags*/) {
        std::shared_ptr<Source> owner;
        std::string requested;
        {
            std::shared_lock lock(m_state->chainMutex);
            if (parent == 0 || parent > m_state->entries.size() || !m_state->entries[parent - 1].open) {
                return core::Error{"no such archive", error::kInvalidHandle};
            }
            owner = m_state->entries[parent - 1].source;
            requested = std::format("{}\\{}", m_state->entries[parent - 1].requested, prefix);
        }
        auto view = std::make_shared<Source>();
        if (owner->folder) {
            // A folder patch: its subfolder, which may well not exist (then the client's open fails).
            const std::filesystem::path disk = std::filesystem::path(owner->disk) / ClientNameOnDisk(prefix);
            if (Probe(disk.native()) != 2) {
                return NotFound(requested);
            }
            core::Result<std::unique_ptr<LooseFolder>> folder = LooseFolder::Scan(disk);
            if (!folder) {
                return folder.error();
            }
            view->folder = std::move(folder.value());
            view->disk = disk.native();
        } else {
            view->parent = owner;
            view->archive = owner->archive;
            view->prefix = NormalizePath(prefix) + "\\";
            view->listing = view->archive->List(view->prefix);
            view->disk = owner->disk;
            if (view->listing.entries.empty()) {
                return NotFound(requested); // GUESSED: an empty view is refused, as a missing folder is
            }
        }
        return m_state->AddToChain(std::move(requested), priority, std::move(view));
    }

    bool ClientFiles::CloseArchive(ArchiveToken token) {
        std::unique_lock lock(m_state->chainMutex);
        if (token == 0 || token > m_state->entries.size() || !m_state->entries[token - 1].open) {
            return false;
        }
        m_state->entries[token - 1].open = false;
        m_state->dirty = true;
        return true;
    }

    std::vector<std::string> ClientFiles::List(std::string_view folder) {
        const std::string prefix = NormalizePath(folder);
        std::vector<std::string> out;
        m_state->WithChain([&] {
            m_state->index->ForEach([&](std::string_view path, const IndexEntry& entry) {
                if (!entry.IsDeleted() && path.starts_with(prefix)) {
                    out.emplace_back(path);
                }
            });
            return 0;
        });
        return out;
    }

    std::vector<ChainArchive> ClientFiles::Chain() {
        return m_state->WithChain([&] {
            std::vector<ChainArchive> out;
            for (uint32_t i : m_state->order) {
                const ChainEntry& entry = m_state->entries[i];
                out.push_back({i + 1, entry.requested, entry.priority, entry.source->IsFolder(), entry.source->prefetched,
                               entry.source->FileCount()});
            }
            return out;
        });
    }

    std::vector<std::string> ClientFiles::PlannedChain() const {
        return m_state->planned;
    }

    size_t ClientFiles::OpenArchiveCount() {
        std::shared_lock lock(m_state->chainMutex);
        return static_cast<size_t>(std::count_if(m_state->entries.begin(), m_state->entries.end(), [](const ChainEntry& e) { return e.open; }));
    }

} // namespace wxl::host::assets
