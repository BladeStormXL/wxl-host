// The mount, in named steps (MountedChain.hpp): list the data folder, choose the locale, plan the chain,
// open every source (on several threads), wire the views, merge the
// index, write the mount line. Everything a lookup needs is prepared here once, so that a lookup is one
// hash and one probe.

#include "Internal/MountedChain.hpp"

#include "Internal/Win32Files.hpp"
#include "wxl/host/assets/Path.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <iterator>
#include <thread>

namespace wxl::host::assets::internal {

    namespace {

        uint32_t HardwareThreads() {
            const unsigned count = std::thread::hardware_concurrency();
            return count == 0 ? 4u : count;
        }

        /// Runs @p work(i) for i in [0, count) on up to @p threads threads (0: one per hardware thread),
        /// the calling thread among them; 1 runs them one after the other on the calling thread. Returns
        /// the number of threads that ran an item. The threads are created here, not taken from the engine's
        /// scheduler.
        template <class Work>
        uint32_t RunOnThreads(uint32_t threads, uint32_t count, Work&& work) {
            const uint32_t wanted = std::min(threads == 0 ? HardwareThreads() : threads, count);
            if (wanted <= 1) {
                for (uint32_t i = 0; i < count; ++i) {
                    work(i);
                }
                return 1;
            }
            std::atomic<uint32_t> next{0};
            std::atomic<uint32_t> ran{0};
            const auto loop = [&] {
                bool any = false;
                for (uint32_t i = next.fetch_add(1); i < count; i = next.fetch_add(1)) {
                    work(i);
                    any = true;
                }
                if (any) {
                    ran.fetch_add(1);
                }
            };
            std::vector<std::jthread> helpers;
            helpers.reserve(wanted - 1);
            for (uint32_t t = 1; t < wanted; ++t) {
                helpers.emplace_back(loop);
            }
            loop();
            helpers.clear(); // joins
            return ran.load();
        }

        // Step 1: the data folder's listing; an empty or absent folder stops the mount.
        core::Result<std::vector<ListedEntry>> ListDataFolder(const std::filesystem::path& folder) {
            std::vector<ListedEntry> root = ListFolder(folder);
            if (root.empty()) {
                return core::Error{std::format("data folder {} is missing or empty", Narrow(folder.native())), kNotFound};
            }
            return root;
        }

        // Step 2: the locale, among those whose locale archive is present.
        core::Result<std::string> ChooseMountedLocale(const MountOptions& options, core::Logger log) {
            std::vector<std::string> available;
            for (std::string_view locale : KnownLocales()) {
                const std::filesystem::path archive =
                    options.dataFolder / std::string(locale) / std::format("locale-{}.MPQ", locale);
                std::error_code unreadable; // an archive that cannot be probed is an absent one, not an exception
                if (std::filesystem::exists(archive, unreadable)) {
                    available.emplace_back(locale);
                }
            }
            core::Result<std::string> chosen = ChooseLocale(options.locale, available);
            if (chosen && !options.locale.empty() && NormalizePath(options.locale) != NormalizePath(chosen.value())) {
                log.Warning("filesystem: locale {} has no archives, {} mounted instead", options.locale, chosen.value());
            }
            return chosen;
        }

        // What the log and Sources() call a planned source: a view adds its folder to the path.
        std::string DisplayPath(const PlannedSource& planned) {
            if (planned.viewPrefix.empty()) {
                return planned.relativePath;
            }
            const std::string_view folder(planned.viewPrefix.data(), planned.viewPrefix.size() - 1); // no trailing '\'
            return std::format("{}\\{}", planned.relativePath, folder);
        }

        SourceKind KindOf(const PlannedSource& planned) {
            if (planned.isFolder) {
                return SourceKind::LooseFolder;
            }
            return planned.viewPrefix.empty() ? SourceKind::Archive : SourceKind::ArchiveView;
        }

        // Step 4a: a loose folder. The alternate view of a folder patch is its "alternate" subfolder,
        // which may well not exist: then the view is empty, not an error.
        core::Result<void> OpenFolder(const std::filesystem::path& disk, const PlannedSource& planned, MountedSource& source) {
            const bool view = !planned.viewPrefix.empty();
            core::Result<std::unique_ptr<LooseFolder>> folder = LooseFolder::Scan(view ? disk / L"alternate" : disk);
            if (!folder) {
                source.folder = std::make_unique<LooseFolder>();
                return view ? core::Result<void>{} : core::Result<void>{folder.error()};
            }
            source.folder = std::move(folder.value());
            return {};
        }

        // Step 4b: an archive, and the list of its named files.
        core::Result<void> OpenArchive(const std::filesystem::path& disk, uint32_t handles, const Limits& limits,
                                       MountedSource& source, ArchiveListing& listing) {
            core::Result<std::unique_ptr<MpqArchive>> archive = MpqArchive::Open(disk, handles, limits);
            if (!archive) {
                return archive.error();
            }
            source.ownedArchive = std::move(archive.value());
            source.archive = source.ownedArchive.get();
            listing = source.archive->List();
            return {};
        }

        // Step 4: every source opened and listed, side by side on worker threads (they are
        // independent). The views of archives wait for step 5, which needs their archive open.
        // @p threads receives the number of threads that opened a source.
        core::Result<void> OpenSources(const MountOptions& options, uint32_t mountThreads,
                                       std::span<const PlannedSource> planned, MountedChain& chain,
                                       std::vector<ArchiveListing>& listings, uint32_t& threads) {
            const uint32_t handles = options.handlesPerArchive != 0
                                         ? options.handlesPerArchive
                                         : std::min(HardwareThreads(), MountOptions::kDefaultHandleCap);
            chain.sources.resize(planned.size());
            chain.infos.resize(planned.size());
            listings.resize(planned.size());
            std::vector<core::Result<void>> results(planned.size());
            threads = RunOnThreads(mountThreads, static_cast<uint32_t>(planned.size()), [&](uint32_t i) {
                const PlannedSource& plannedSource = planned[i];
                MountedSource& source = chain.sources[i];
                source.kind = KindOf(plannedSource);
                chain.infos[i] = {DisplayPath(plannedSource), source.kind, plannedSource.tier, 0, 0, 0};
                const std::filesystem::path disk = options.dataFolder / Widen(plannedSource.relativePath);
                if (source.kind == SourceKind::LooseFolder) {
                    results[i] = OpenFolder(disk, plannedSource, source);
                } else if (source.kind == SourceKind::Archive) {
                    results[i] = OpenArchive(disk, handles, chain.limits, source, listings[i]);
                }
            });
            for (core::Result<void>& result : results) {
                if (!result) {
                    return result.error();
                }
            }
            return {};
        }

        // Step 5: each archive view looks into the archive of the same path, now open. The plan always
        // holds that archive (a view is made from a patch of the chain); a plan that did not would be
        // a fault of PlanChain, reported rather than followed.
        core::Result<void> WireViews(std::span<const PlannedSource> planned, MountedChain& chain,
                                     std::vector<ArchiveListing>& listings) {
            for (size_t i = 0; i < planned.size(); ++i) {
                if (chain.sources[i].kind != SourceKind::ArchiveView) {
                    continue;
                }
                const auto owner = std::find_if(planned.begin(), planned.end(), [&](const PlannedSource& other) {
                    return other.viewPrefix.empty() && other.relativePath == planned[i].relativePath;
                });
                if (owner == planned.end()) {
                    return core::Error{std::format("the view {} has no archive in the chain", DisplayPath(planned[i]))};
                }
                MountedSource& view = chain.sources[i];
                view.archive = chain.sources[static_cast<size_t>(owner - planned.begin())].archive;
                view.prefix = planned[i].viewPrefix;
                listings[i] = view.archive->List(view.prefix);
            }
            return {};
        }

        // Step 6: the merge, highest source first: the first to name a path keeps it, a deletion marker
        // included, so that a lower source never shows a deleted path.
        void MergeIndex(MountedChain& chain, std::span<const ArchiveListing> listings, core::Logger log) {
            size_t total = 0;
            for (size_t i = 0; i < chain.sources.size(); ++i) {
                total += chain.sources[i].folder ? chain.sources[i].folder->Files().size() : listings[i].entries.size();
            }
            chain.index.Reserve(total);
            for (size_t i = 0; i < chain.sources.size(); ++i) {
                const auto id = static_cast<SourceId>(i);
                SourceInfo& info = chain.infos[i];
                if (const LooseFolder* folder = chain.sources[i].folder.get()) {
                    const std::span<const LooseFolder::File> files = folder->Files();
                    for (uint32_t f = 0; f < files.size(); ++f) {
                        chain.index.AddIfAbsent(files[f].path, {static_cast<uint32_t>(files[f].size), id, 0, f});
                    }
                    info.fileCount = static_cast<uint32_t>(files.size());
                    if (folder->SkippedLinks() > 0) {
                        log.Warning("filesystem: {} holds {} links (symbolic links, junctions): not followed",
                                    info.relativePath, folder->SkippedLinks());
                    }
                    continue;
                }
                const ArchiveListing& listing = listings[i];
                for (const ArchiveEntry& entry : listing.entries) {
                    const uint16_t flags = (entry.deleted ? IndexEntry::kDeleted : uint16_t{0}) |
                                           (entry.oneUnit ? IndexEntry::kOneUnit : uint16_t{0});
                    chain.index.AddIfAbsent(listing.PathOf(entry), {entry.size, id, flags, 0});
                    info.deletedCount += entry.deleted ? 1 : 0;
                }
                info.fileCount = static_cast<uint32_t>(listing.entries.size());
                info.unlistedCount = listing.unlisted;
                if (listing.unlisted > 0) {
                    chain.unlistedSources.push_back(id);
                    log.Warning("filesystem: {} holds {} files under no known name: looked up by hash on each miss",
                                info.relativePath, listing.unlisted);
                }
            }
        }

        // Step 7: the mount line, with the sources in their order.
        // The mount's two long steps, timed apart: opening and listing the sources (on worker
        // threads, as long as its slowest source) and merging the index (on the mounting thread).
        struct MountTimes {
            double open = 0.0;
            double merge = 0.0;
            double total = 0.0;
            uint32_t openThreads = 1; ///< threads that opened a source
        };

        double MillisecondsSince(std::chrono::steady_clock::time_point start) {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        }

        void WriteMountLine(const MountOptions& options, const MountedChain& chain, const MountTimes& times, core::Logger log) {
            std::string order;
            for (const SourceInfo& info : chain.infos) {
                std::format_to(std::back_inserter(order), "{}{}{}", order.empty() ? "" : ", ", info.relativePath,
                               info.kind == SourceKind::LooseFolder ? " (folder)" : "");
            }
            const size_t deleted = chain.index.Size() - chain.index.VisibleCount();
            log.Info("filesystem: mounted {} locale {}: {} sources [{}], {} files ({} deleted), index {:.1f} MiB, {:.0f} ms "
                     "(sources {:.0f} on {} thread{}, index {:.0f})",
                     Narrow(options.dataFolder.native()), chain.locale, chain.infos.size(), order, chain.index.VisibleCount(),
                     deleted, static_cast<double>(chain.index.MemoryBytes()) / (1024.0 * 1024.0), times.total, times.open,
                     times.openThreads, times.openThreads == 1 ? "" : "s", times.merge);
        }

    } // namespace

    core::Result<void> MountChain(const MountOptions& options, uint32_t mountThreads, core::Logger log,
                                  MountedChain& chain) {
        const auto started = std::chrono::steady_clock::now();
        chain.limits = Honoured(options.limits);

        core::Result<std::vector<ListedEntry>> root = ListDataFolder(options.dataFolder);
        if (!root) {
            return root.error();
        }
        core::Result<std::string> locale = ChooseMountedLocale(options, log);
        if (!locale) {
            return locale.error();
        }
        chain.locale = std::move(locale.value());

        // Step 3: the chain's order, from the two listings (ArchiveChain.hpp).
        const std::vector<ListedEntry> localeFolder = ListFolder(options.dataFolder / chain.locale);
        core::Result<ChainPlan> plan = PlanChain(root.value(), localeFolder, chain.locale, options.patchNames);
        if (!plan) {
            return plan.error();
        }
        const std::span<const PlannedSource> planned = plan.value().sources;
        if (planned.size() > 0xFFFF) {
            return core::Error{std::format("{} sources: a SourceId holds 65,535 at most", planned.size())};
        }

        MountTimes times;
        const auto openStarted = std::chrono::steady_clock::now();
        std::vector<ArchiveListing> listings;
        if (core::Result<void> opened = OpenSources(options, mountThreads, planned, chain, listings, times.openThreads); !opened) {
            return opened.error();
        }
        if (core::Result<void> wired = WireViews(planned, chain, listings); !wired) {
            return wired.error();
        }
        times.open = MillisecondsSince(openStarted);

        const auto mergeStarted = std::chrono::steady_clock::now();
        MergeIndex(chain, listings, log);
        times.merge = MillisecondsSince(mergeStarted);

        times.total = MillisecondsSince(started);
        WriteMountLine(options, chain, times, log);
        return {};
    }

} // namespace wxl::host::assets::internal
