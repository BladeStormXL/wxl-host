// The archive chain (ArchiveChain.hpp). The order has three tiers; each rule below names the tier it
// comes from.

#include "wxl/host/assets/ArchiveChain.hpp"

#include "wxl/host/assets/Core.hpp"
#include "wxl/host/assets/Path.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>

namespace wxl::host::assets {

    namespace {

        constexpr std::array<std::string_view, 12> kKnownLocales = {
            "deDE", "enGB", "enUS", "esES", "frFR", "koKR", "zhCN", "zhTW", "enCN", "enTW", "esMX", "ruRU",
        };

        // Locales whose players get the "alternate\" views of the patches even without alternate.MPQ.
        constexpr std::array<std::string_view, 4> kAlternateLocales = {"zhCN", "enCN", "zhTW", "enTW"};

        struct BaseArchive {
            std::string_view name; ///< "{}" stands for the locale
            bool inLocaleFolder;
            bool required;
        };

        // Base archives, highest priority first (tier "Base archives").
        constexpr std::array<BaseArchive, 10> kBaseArchives = {{
            {"expansion.MPQ", false, false},
            {"lichking.MPQ", false, false},
            {"common.MPQ", false, true},
            {"common-2.MPQ", false, false},
            {"locale-{}.MPQ", true, true},
            {"speech-{}.MPQ", true, true},
            {"expansion-locale-{}.MPQ", true, false},
            {"lichking-locale-{}.MPQ", true, false},
            {"expansion-speech-{}.MPQ", true, false},
            {"lichking-speech-{}.MPQ", true, false},
        }};

        const ListedEntry* FindEntry(std::span<const ListedEntry> listing, std::string_view name) noexcept {
            for (const ListedEntry& entry : listing) {
                if (core::EqualsNoCase(entry.name, name)) {
                    return &entry;
                }
            }
            return nullptr;
        }

        std::string WithLocale(std::string_view pattern, std::string_view locale) {
            std::string out;
            const size_t at = pattern.find("{}");
            out.append(pattern.substr(0, at));
            if (at != std::string_view::npos) {
                out.append(locale);
                out.append(pattern.substr(at + 2));
            }
            return out;
        }

        struct SortedPatch {
            std::string key; ///< the relative path, folded: what the order compares
            PlannedSource source;
        };

        /// "frFR\" and @p name: a source of the locale folder, relative to the data folder.
        std::string InLocaleFolder(std::string_view locale, std::string_view name) {
            return std::format("{}\\{}", locale, name);
        }

        // Tier "Patches", first part: the numbered and named patches, matched by name, then sorted on
        // their relative path, folded, in descending byte order. The data folder's "patch-*" and the
        // locale folder's "<locale>\patch-<locale>-*" are sorted together.
        std::vector<PlannedSource> NamedPatches(std::span<const ListedEntry> root, std::span<const ListedEntry> localeFolder,
                                                std::string_view locale, PatchNames patchNames) {
            const std::string foldedLocale = NormalizePath(locale);
            const char* wildcard = patchNames == PatchNames::AnyName ? "*" : "?";
            std::vector<SortedPatch> sorted;
            const std::string rootPattern = std::format("patch-{}.mpq", wildcard);
            for (const ListedEntry& entry : root) {
                const std::string name = NormalizePath(entry.name);
                if (MatchPattern(name, rootPattern)) {
                    sorted.push_back({name, {entry.name, SourceTier::Patch, entry.isFolder, {}}});
                }
            }
            const std::string localePattern = std::format("patch-{}-{}.mpq", foldedLocale, wildcard);
            for (const ListedEntry& entry : localeFolder) {
                const std::string name = NormalizePath(entry.name);
                if (MatchPattern(name, localePattern)) {
                    sorted.push_back({InLocaleFolder(foldedLocale, name),
                                      {InLocaleFolder(locale, entry.name), SourceTier::Patch, entry.isFolder, {}}});
                }
            }
            std::sort(sorted.begin(), sorted.end(),
                      [](const SortedPatch& a, const SortedPatch& b) { return a.key > b.key; });

            std::vector<PlannedSource> patches;
            patches.reserve(sorted.size() + 2); // and the two general patches
            for (SortedPatch& patch : sorted) {
                patches.push_back(std::move(patch.source));
            }
            return patches;
        }

        // Tier "Patches", second part: the two general patches, below every numbered or named one.
        void AppendGeneralPatches(std::span<const ListedEntry> root, std::span<const ListedEntry> localeFolder,
                                  std::string_view locale, std::vector<PlannedSource>& patches) {
            if (const ListedEntry* entry = FindEntry(root, "patch.MPQ")) {
                patches.push_back({entry->name, SourceTier::Patch, entry->isFolder, {}});
            }
            if (const ListedEntry* entry = FindEntry(localeFolder, WithLocale("patch-{}.MPQ", locale))) {
                patches.push_back({InLocaleFolder(locale, entry->name), SourceTier::Patch, entry->isFolder, {}});
            }
        }

        // Tier "Overrides": above every patch. When alternate.MPQ exists, or for the Chinese locales,
        // each patch also lends its "alternate\" folder as an archive of its own, above alternate.MPQ,
        // in the patches' own order.
        void AppendOverrides(std::span<const ListedEntry> root, std::string_view locale,
                             std::span<const PlannedSource> patches, std::vector<PlannedSource>& chain) {
            const ListedEntry* alternate = FindEntry(root, "alternate.MPQ");
            const bool alternateLocale = std::any_of(kAlternateLocales.begin(), kAlternateLocales.end(),
                                                     [&](std::string_view item) { return core::EqualsNoCase(item, locale); });
            if (alternate != nullptr || alternateLocale) {
                for (const PlannedSource& patch : patches) {
                    PlannedSource view = patch;
                    view.tier = SourceTier::Override;
                    view.viewPrefix = "alternate\\";
                    chain.push_back(std::move(view));
                }
            }
            if (alternate != nullptr) {
                chain.push_back({alternate->name, SourceTier::Override, alternate->isFolder, {}});
            }
        }

        // Tier "Base archives": in their fixed order; a required one that is missing stops the plan.
        core::Result<void> AppendBaseArchives(std::span<const ListedEntry> root, std::span<const ListedEntry> localeFolder,
                                              std::string_view locale, std::vector<PlannedSource>& chain) {
            for (const BaseArchive& base : kBaseArchives) {
                const std::string name = WithLocale(base.name, locale);
                const ListedEntry* entry = FindEntry(base.inLocaleFolder ? localeFolder : root, name);
                if (entry == nullptr) {
                    if (base.required) {
                        return core::Error{std::format("required archive {} is missing",
                                                       base.inLocaleFolder ? InLocaleFolder(locale, name) : name)};
                    }
                    continue;
                }
                chain.push_back({base.inLocaleFolder ? InLocaleFolder(locale, entry->name) : entry->name, SourceTier::Base,
                                 entry->isFolder, {}});
            }
            return {};
        }

    } // namespace

    std::span<const std::string_view> KnownLocales() noexcept {
        return kKnownLocales;
    }

    core::Result<std::string> ChooseLocale(std::string_view requested, std::span<const std::string> available) {
        if (requested.empty()) {
            requested = "enUS";
        }
        auto isAvailable = [&](std::string_view locale) {
            return std::any_of(available.begin(), available.end(),
                               [&](const std::string& item) { return core::EqualsNoCase(item, locale); });
        };
        size_t start = 0;
        for (size_t i = 0; i < kKnownLocales.size(); ++i) {
            if (core::EqualsNoCase(kKnownLocales[i], requested)) {
                start = i;
                break;
            }
        }
        if (isAvailable(requested)) {
            for (std::string_view known : kKnownLocales) {
                if (core::EqualsNoCase(known, requested)) {
                    return std::string(known); // the canonical spelling: "frFR", whatever was typed
                }
            }
        }
        for (size_t step = 1; step <= kKnownLocales.size(); ++step) {
            const std::string_view candidate = kKnownLocales[(start + step) % kKnownLocales.size()];
            if (isAvailable(candidate)) {
                return std::string(candidate);
            }
        }
        return core::Error{std::format("no locale archive found (requested {})", requested)};
    }

    core::Result<ChainPlan> PlanChain(std::span<const ListedEntry> root, std::span<const ListedEntry> localeFolder,
                                      std::string_view locale, PatchNames patchNames) {
        ChainPlan plan;
        plan.locale = std::string(locale);
        std::vector<PlannedSource> patches = NamedPatches(root, localeFolder, locale, patchNames);
        AppendGeneralPatches(root, localeFolder, locale, patches);
        AppendOverrides(root, locale, patches, plan.sources);
        std::move(patches.begin(), patches.end(), std::back_inserter(plan.sources));
        if (core::Result<void> base = AppendBaseArchives(root, localeFolder, locale, plan.sources); !base) {
            return base.error();
        }
        return plan;
    }

} // namespace wxl::host::assets
