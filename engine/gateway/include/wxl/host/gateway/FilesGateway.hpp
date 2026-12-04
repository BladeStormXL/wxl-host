// The file calls of the terminal (protocol messages 200-212) turned into wxl::host::assets::ClientFiles calls:
// Wow.exe asks for its archives and files, the engine opens and reads them.
//
// Where each call is served:
// - the requests thread answers what needs no disk: lookups (open, exists), closes, and small reads of a file whose
//   disk handle is open already. It never waits for a drive or an antivirus, so a call never waits behind another's
//   first touch of a file;
// - the latency lane: the first touch of a loose file (opened on disk ahead of its reads, right after the client's
//   open), small reads of an untouched file, whole small files;
// - the bulk lane: reads of IoPlan::largeBytes or more (Storage.hpp).
// An open of a loose file is answered from the index at once, without its first bytes (the client's open in
// Wow.exe 12340 reads nothing either: SFile::OpenEx 0x00424B50 on an archive only finds the entry; the bytes come
// with the reads, AsyncFileReadThread 0x004BA680 for textures and models).
//
// Log lines (Logs\wxl-host.log):
//   assets: archive <path> priority <p> asked by the client -> token <t>
//   assets: chain as the client built it: <n> archives [...]; planned: same order | differs at <i>
//   files (periodic, 10 s): opens <n> (chain a, archive b, disk c, missing d), reads <n> <MiB> in <ms> ms, open files <n>
//   files missing (periodic, 10 s): <n> new names, <d> distinct, <c> calls; storm finds what the engine did not <a>, other
//     spelling <f>, companion of a file that exists <p>, same file name elsewhere <w>, existence probes <e>, absent <x>;
//     journal <path>
//   files missing: the engine did not find '<name>', which Storm finds in <archive> (first 20 of a session)
//   files latency (periodic, 10 s, us p50/p99): <class> <n> wait <p50>/<p99> service <p50>/<p99>; ...; first touches
//       <n> <p50>/<p99>; lanes latency <now>/<peak> bulk <now>/<peak>
//   files: trace <path> (cap <MiB> MiB): every file call with its times, for the replay bench
//   assets: zlib sectors of the archives inflated by <libdeflate 1.26|zlib 1.2.5 (StormLib)> (Files.Inflate <n>; ...)

#pragma once

#include "wxl/host/assets/Inflate.hpp"
#include "wxl/host/foundation/Histogram.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace wxl::host::link
{
    class EngineLink;
}
namespace wxl::host::runtime
{
    class Scheduler;
}
namespace wxl::host::assets
{
    class ClientFiles;
}

namespace wxl::host::gateway
{
    struct FilesOptions
    {
        /// What an open sends with its reply when the terminal asks for its first bytes (not a whole file):
        ///   Inline: read on the requests thread, sent with the reply;
        ///   Lane:   read on the latency lane, sent with the reply;
        ///   None:   nothing for an untouched loose file: the reply is the lookup's, and the file is touched on the
        ///           latency lane meanwhile.
        enum class OpenData : uint8_t
        {
            Inline,
            Lane,
            None,
        };
        OpenData openData = OpenData::None;
        /// Bytes read by the touch after an open (into the system cache), 0 = open the handle only.
        uint32_t touchBytes = 0;
        /// Small reads (they fit the slot) on the requests thread: always, only when the file needs no first touch,
        /// or never.
        enum class SmallReads : uint8_t
        {
            Always,
            IfTouched,
            Never,
        };
        SmallReads smallReads = SmallReads::IfTouched;
        /// Keep a loose file's disk handle from its first read to its close (ClientFilesOptions::keepHandles).
        bool keepHandles = true;
        /// Close disk handles on the bulk lane instead of the requests thread.
        bool deferClose = true;
        /// Tests and bench: loose files read without the system cache (ClientFilesOptions::coldReads).
        bool coldReads = false;
        /// What inflates the zlib sectors of the archives (wxl/host/assets/Inflate.hpp): libdeflate, or the zlib
        /// StormLib bundles. Set for the whole process when the gateway is made.
        assets::Inflater inflater = assets::Inflater::Libdeflate;
        /// The trace file (empty: none) and its size cap.
        std::filesystem::path tracePath;
        uint64_t              traceCapBytes = 64ull << 20;
        /// The journal of the names the client did not find (empty: none), and the terminal's process, whose
        /// modules name the callers.
        std::filesystem::path missingPath;
        uint32_t              terminalPid = 0;
    };

    const char* OpenDataName(FilesOptions::OpenData mode);
    const char* SmallReadsName(FilesOptions::SmallReads mode);

    class FilesGateway
    {
    public:
        FilesGateway(link::EngineLink& link, runtime::Scheduler& scheduler, FilesOptions options = {});
        ~FilesGateway();

        /// Registers the call handlers on the link (before EngineLink::Start).
        void Register();

        /// @p ready is called once, on the requests thread, when the client says its archives are all open
        /// (FilesReport): the chain is the game's, whole, for the engine's own reads. It must return at once (start a
        /// thread). Set before Register.
        void OnChainReady(std::function<void(assets::ClientFiles&)> ready) { m_chainReady = std::move(ready); }

        /// The periodic lines, then the counters start again (from the periodic thread). Also flushes the trace.
        void LogPeriodic();

        /// Writes what the trace holds (at the engine's end).
        void Flush();

        /// The call classes measured.
        enum class Class : uint8_t
        {
            Open,       ///< FileOpen, no data or the first bytes
            OpenWhole,  ///< FileOpen with a whole file or more than a slot holds
            Missing,    ///< FileOpen of a file not found
            SmallRead,  ///< FileRead that fits the slot
            LargeRead,  ///< FileRead through an arena lease
            Close,
            Exists,
            Count
        };

        struct Counters
        {
            std::atomic<uint64_t> opensChain{ 0 };
            std::atomic<uint64_t> opensArchive{ 0 };
            std::atomic<uint64_t> opensDisk{ 0 };
            std::atomic<uint64_t> opensMissing{ 0 };
            std::atomic<uint64_t> reads{ 0 };
            std::atomic<uint64_t> readBytes{ 0 };
            std::atomic<uint64_t> readMicros{ 0 };
            std::atomic<uint64_t> exists{ 0 };
            foundation::Histogram wait[static_cast<int>(Class::Count)];     ///< posted -> service began
            foundation::Histogram service[static_cast<int>(Class::Count)];  ///< service began -> replied
            foundation::Histogram touches;                                  ///< first opens on disk
        };

        class Trace;
        class MissingJournal;

    private:
        void OnStart(const void* request, uint32_t size, uint8_t* reply, uint32_t& replySize);
        void LogChain();

        link::EngineLink&                    m_link;
        runtime::Scheduler&                  m_scheduler;
        FilesOptions                         m_options;
        std::unique_ptr<assets::ClientFiles> m_files;
        std::atomic<assets::ClientFiles*>    m_ready{ nullptr };
        std::mutex                           m_startLock;
        Counters                             m_counters;
        std::atomic<bool>                    m_chainLogged{ false };
        std::function<void(assets::ClientFiles&)> m_chainReady;
        std::unique_ptr<Trace>               m_trace;
        std::unique_ptr<MissingJournal>      m_missing;
    };
}
