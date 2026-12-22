// The client's table of loose files on disk, rebuilt in the engine: what Wow.exe 12340 looks up first for an
// open whose flags have bit 0 or 1 set (addon .toc files, Interface\FrameXML\FrameXML.toc, WTF\...\AddOns.txt).
//
// Source (wow_x64, same addresses as the x86): System_SFile2::BuildFileSystemHash 0x00424690 scans the base
// path, then base path + data path; ScanDirForFileSystemHash 0x00424610 and
// Blizzard::Streaming::ScanDirectoryForManifest 0x00424280 recurse into every folder except ".svn" (any case)
// and, from the base path, the folder whose relative path equals the data path ("Data\", case-sensitive); then
// s_dataPath2 when set (InitializeGlobal 0x00406983 sets it to "Data\<locale>\" through
// SFile::SetDataPathAlternate 0x00421B50, then SFile::RebuildHash 0x00423D70).
// A file is keyed by its path relative to the folder scanned; ".MPQ" and ".bz" files are keyed without their
// extension and typed as an archive and a compressed file, which the client's OpenEx then refuses
// (SFile2-Core.cpp OpenEx: those types open nothing). The first key wins: the base path's files before the
// data path's. Keys compare without case (FileHashCompare 0x00430580, _stricmp), '/' is not folded.
//
// A table is built once, at its first lookup (s_fileHashBuilt), and is not kept up to date with the disk. The
// client throws its own away with SFile::RebuildHash 0x00423D70 whenever it has made or removed a loose file
// itself: after SetDataPathAlternate in InitializeGlobal 0x004067F0, in CGGameUI::SaveSavedVariables 0x00527130
// and UnloadAddOns 0x005F5620 (a saved variables file made or deleted), SaveAddOnEnableState 0x005F76A0 (a new
// AddOns.txt) and DeleteInterfaceFiles 0x005F4D90; its next lookup builds it again. Here the same: the owner
// replaces the table by a new one (ClientFiles::SetDataPath2, ClientFiles::RefreshLooseFiles), listed at its
// first lookup.

#pragma once

#include "wxl/host/assets/Core.hpp"

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

namespace wxl::host::assets::internal {

    /// SFILE_TYPE of the client, as far as the engine needs it.
    enum class DiskFileType : uint8_t {
        Plain,      ///< a loose file, opened and read from disk
        Archive,    ///< "<name>.MPQ" keyed as "<name>": found, but OpenEx opens nothing
        Compressed, ///< "<name>.bz" keyed as "<name>": found, but OpenEx opens nothing
    };

    class DiskHash {
        public:
        struct Entry {
            std::wstring fullPath;
            DiskFileType type = DiskFileType::Plain;
        };

        /// @p basePath, @p dataPath and @p dataPath2 as the client holds them (SFile::m_basePath 0x00B32360,
        /// s_dataPath 0x00B32258, s_dataPath2 0x00B32150): "D:\Game\", "Data\" and "Data\frFR\".
        DiskHash(std::filesystem::path basePath, std::string dataPath, std::string dataPath2);

        /// The entry of @p name (any case), building the table on first use; null when absent.
        [[nodiscard]] const Entry* Find(std::string_view name);

        /// Files keyed, and the time the scan took (0 before the first lookup).
        [[nodiscard]] size_t Size();
        [[nodiscard]] double BuildMilliseconds();

        private:
        void BuildLocked();
        void ScanFolder(const std::wstring& root, bool skipData);

        std::filesystem::path m_basePath;
        std::string m_dataPath;
        std::string m_dataPath2;
        std::mutex m_mutex;
        bool m_built = false;
        double m_buildMs = 0.0;
        core::HashMap<std::string, Entry, core::StringHash, core::StringEqual> m_entries; ///< key: ASCII lower case
    };

} // namespace wxl::host::assets::internal
