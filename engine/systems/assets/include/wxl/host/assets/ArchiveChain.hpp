// The archive chain of a 3.3.5a data folder: which archives are mounted, and which one wins when several
// hold the same path. This header is pure: it works on folder listings, so the order is unit tested
// without a single file on disk.

#pragma once

#include "wxl/host/assets/Core.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::assets {

    /// One entry of a folder listing: its name as the disk spells it, and whether it is a folder (a
    /// folder named like an archive is mounted as a loose archive).
    struct ListedEntry {
        std::string name;
        bool isFolder = false;
    };

    /// How custom patch archives are recognised.
    enum class PatchNames {
        /// "patch-<one character>.MPQ" and "patch-<locale>-<one character>.MPQ" only.
        SingleCharacter,
        /// "patch-<any name>.MPQ" and "patch-<locale>-<any name>.MPQ" ("patch-interface.MPQ").
        AnyName,
    };

    /// The tier of a source. Within the chain, an override beats every patch and a patch every base
    /// archive; inside a tier, the chain's own order decides.
    enum class SourceTier {
        Override, ///< alternate.MPQ, and the "alternate\" folder inside the patches when it applies
        Patch,
        Base,
    };

    /// A source the chain mounts. @c relativePath is relative to the data folder, with a backslash
    /// ("patch-3.MPQ", "frFR\locale-frFR.MPQ"). A view (@c viewPrefix not empty) is the part of another
    /// archive of the chain under that prefix, read as an archive of its own.
    struct PlannedSource {
        std::string relativePath;
        SourceTier tier = SourceTier::Base;
        bool isFolder = false;
        std::string viewPrefix; ///< "alternate\" for a view, else empty
    };

    /// The chain, highest priority first: the first source that holds a path is the one read.
    struct ChainPlan {
        std::string locale;
        std::vector<PlannedSource> sources;
    };

    /// The locales a 3.3.5a client knows, in the order used when the requested one is missing.
    [[nodiscard]] std::span<const std::string_view> KnownLocales() noexcept;

    /// The locale to mount. @p requested is the player's choice (empty: "enUS"); @p available lists the
    /// locales whose "<locale>\locale-<locale>.MPQ" exists. When the requested one is not available, the
    /// next available one after it in KnownLocales() is taken, wrapping around. Fails when none is.
    [[nodiscard]] core::Result<std::string> ChooseLocale(std::string_view requested,
                                                          std::span<const std::string> available);

    /// Builds the chain from the listing of the data folder (@p root) and of its locale folder
    /// (@p localeFolder). Fails when a required base archive (common.MPQ, the locale and speech archives
    /// of @p locale) is missing.
    [[nodiscard]] core::Result<ChainPlan> PlanChain(std::span<const ListedEntry> root,
                                                     std::span<const ListedEntry> localeFolder,
                                                     std::string_view locale, PatchNames patchNames);

} // namespace wxl::host::assets
