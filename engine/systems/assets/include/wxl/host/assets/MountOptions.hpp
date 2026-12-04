// What FileSystem::Mount needs to know: the data folder, the locale, and the few choices that change
// which archives are mounted or how they are read. Each field has its default; the application decides
// which of them it exposes as settings, with the log line the project rule asks for.

#pragma once

#include "wxl/host/assets/ArchiveChain.hpp"

#include <cstdint>
#include <filesystem>
#include <string>

namespace wxl::host::assets {

    /// The bounds put on what an archive or a caller may ask. An archive is a file anyone can edit: the
    /// sizes and the names it announces are held against these before memory is allocated for them.
    /// The defaults are the 3.3.5a data's own figures with a wide margin.
    struct MountLimits {
        /// The largest file a read accepts; a larger one is seen (Exists, Info) but every read of it
        /// fails with code 223, before any allocation. The format allows 4 GiB per file, so one edited
        /// block table could ask for that much on every thread that reads it. GUESSED: 256 MiB, five
        /// times the largest file of the 3.3.5a data (Spell.dbc, 47.8 MiB). A value above
        /// kFileBytesCeiling is taken as that: a position inside a file is handed to StormLib as a
        /// signed 32-bit value.
        uint64_t maxFileBytes = uint64_t{256} << 20;
        static constexpr uint64_t kFileBytesCeiling = 0x7FFFFFFFu;

        /// The longest path a lookup accepts and the longest name an archive's list may give; a longer
        /// one is absent. GUESSED: 512 bytes, four times the longest path of the 3.3.5a data (123
        /// bytes). Taken between 1 and kPathBytesCeiling: a name is copied to the stack before
        /// StormLib reads it.
        uint32_t maxPathBytes = 512;
        static constexpr uint32_t kPathBytesCeiling = 4096;

        /// A listing tries at most this many names per entry of the archive, and never fewer than
        /// minNamesTried: a list is one name per file, so a longer one is not a list of this archive,
        /// and each name costs a lookup. GUESSED: 16 and 4,096, wide enough for a list shared by
        /// several archives.
        uint32_t namesTriedPerEntry = 16;
        uint32_t minNamesTried = 4096;

        /// The most entries the header of an archive may announce for a table when the format may
        /// compress its tables (format versions 3 and 4), where the file's size says nothing of the
        /// count. Versions 1 and 2, those of the 3.3.5a data, are held against the file's size
        /// instead. GUESSED: 4,194,304 entries, sixteen times the largest table of the 3.3.5a data.
        uint32_t maxCompressedTableEntries = uint32_t{1} << 22;
    };

    struct MountOptions {
        /// The client's "Data" folder.
        std::filesystem::path dataFolder;

        /// The player's locale ("frFR"). Empty means "enUS"; a locale without its archives falls back
        /// to the next one that has them (ChooseLocale).
        std::string locale;

        /// Custom patch names. AnyName (the default) also mounts "patch-interface.MPQ" and the like;
        /// SingleCharacter keeps to one character after "patch-". GUESSED: AnyName by default, because the
        /// data folders we are given carry such patches.
        PatchNames patchNames = PatchNames::AnyName;

        /// StormLib handles per archive, opened on demand when several threads read the same archive at
        /// once (a handle is never shared by two threads). 1 makes every archive a single handle behind
        /// a lock. 0 (the default) means one per hardware thread, at most kDefaultHandleCap: the pool
        /// reads 1.3 GB/s on 4 threads where the lock reads 0.54, but every handle holds its own copy
        /// of the archive's tables (20 MiB for the largest archive). GUESSED: the cap of 8.
        uint32_t handlesPerArchive = 0;
        static constexpr uint32_t kDefaultHandleCap = 8;

        /// What an archive or a caller may ask at most.
        MountLimits limits;
    };

} // namespace wxl::host::assets
