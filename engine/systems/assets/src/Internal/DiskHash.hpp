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
// Keys are UTF-8, as the client's names are (DiskNameAsListed below); _stricmp compares their bytes, so only the
// ASCII letters are without case.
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

    /// The client's names and paths are UTF-8; its file layer turns each into the ANSI code page before it calls
    /// Windows (Blizzard::StringConversion_CodepageToUTF8::ToNative 0x00433650 in System_File::Open 0x00455730,
    /// GetFileInfo 0x00454CF0, ProcessDirFast 0x00454B50: UTF-8 to UTF-16, then WideCharToMultiByte(CP_ACP) with
    /// "_" for what the code page cannot hold), and Windows turns that back into UTF-16. The path on disk that
    /// @p name reaches that way: the same file as the client, and none where the client reaches none.
    /// Bytes that are not UTF-8 are read as Windows reads them, not as the client's own decoder (0x00428B00) does.
    [[nodiscard]] std::wstring ClientNameOnDisk(std::string_view name);

    /// A name of the disk as the client's scan gets it: FindFirstFileA gives it in the ANSI code page (best fit,
    /// '?' for what the code page cannot hold) and System_File::FromNativeName 0x00433590 reads that back. A name
    /// the code page holds comes back unchanged; another one comes back as a name the client cannot open.
    [[nodiscard]] std::wstring DiskNameAsListed(std::wstring_view name);

    /// UTF-16 as UTF-8 (WideCharToMultiByte(CP_UTF8), which replaces an unpaired surrogate and never fails).
    [[nodiscard]] std::string ToUtf8(std::wstring_view text);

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
