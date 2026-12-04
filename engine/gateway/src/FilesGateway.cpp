// File calls of the terminal -> wxl::host::assets::ClientFiles (FilesGateway.hpp): the start of the service and its call
// handlers. The trace is in FilesTrace.hpp, the journal of missing names in FilesMissingJournal.hpp, the periodic
// lines in FilesStats.cpp.

#include "wxl/host/gateway/FilesGateway.hpp"

#include "FilesMissingJournal.hpp"
#include "FilesTrace.hpp"

#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/protocol/FileTrace.hpp"
#include "wxl/host/runtime/Scheduler.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <map>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::gateway
{
    namespace filetrace = protocol::filetrace;
    using filetrace::Kind;

    const char* OpenDataName(FilesOptions::OpenData mode)
    {
        switch (mode)
        {
        case FilesOptions::OpenData::Inline: return "inline";
        case FilesOptions::OpenData::Lane: return "lane";
        default: return "none";
        }
    }

    const char* SmallReadsName(FilesOptions::SmallReads mode)
    {
        switch (mode)
        {
        case FilesOptions::SmallReads::Always: return "always";
        case FilesOptions::SmallReads::Never: return "never";
        default: return "if-touched";
        }
    }

    namespace
    {
        using protocol::MessageId;
        using Class = FilesGateway::Class;

        constexpr uint32_t kNotReady = 21;  ///< ERROR_NOT_READY: a file call before FilesStart
        constexpr uint32_t kBadCall  = 87;  ///< ERROR_INVALID_PARAMETER: a request shorter than it says
        constexpr uint32_t kNoMemory = 8;   ///< ERROR_NOT_ENOUGH_MEMORY: no arena lease within its wait

        /// The fixed part of a request and the variable bytes after it; false when the request is shorter.
        template <class T>
        bool Parse(const transport::SlotRequest& request, T& fixed, std::string_view& tail)
        {
            if (request.size < sizeof(T)) return false;
            std::memcpy(&fixed, request.payload, sizeof(T));
            tail = std::string_view(reinterpret_cast<const char*>(request.payload) + sizeof(T), request.size - sizeof(T));
            return true;
        }

        uint32_t ErrorOf(const assets::core::Error& error)
        {
            return error.code > 0 && error.code < 0x10000 ? static_cast<uint32_t>(error.code) : 31; // ERROR_GEN_FAILURE
        }

        void LogSink(void*, assets::core::LogLevel, std::string_view line) { foundation::Log::Line(line); }

        uint64_t MicrosOf(int64_t ticks) { return ticks > 0 ? static_cast<uint64_t>(transport::Clock::ToMicros(ticks)) : 0; }

        /// One call's times and facts, finished once its reply is published (on whichever thread replied).
        struct Measure
        {
            filetrace::Record record{};
            std::string       name;
            Class             cls = Class::Open;
        };

        Measure Begin(const transport::SlotRequest& request, Kind kind, Class cls)
        {
            Measure m;
            m.cls            = cls;
            m.record.kind    = static_cast<uint8_t>(kind);
            m.record.lane    = static_cast<uint8_t>(filetrace::Lane::Requests);
            m.record.caller  = request.caller;
            m.record.posted  = request.posted;
            m.record.drained = request.drained;
            m.record.started = request.drained;
            return m;
        }

        /// Marks a measure as queued on a lane: its service starts when the lane's thread takes it.
        void Queued(Measure& m, runtime::IoLane lane, uint64_t aheadBytes)
        {
            m.record.lane     = static_cast<uint8_t>(lane == runtime::IoLane::Latency ? filetrace::Lane::Latency : filetrace::Lane::Bulk);
            m.record.aheadKiB = static_cast<uint32_t>(std::min<uint64_t>(aheadBytes >> 10, UINT32_MAX));
        }
    }

    FilesGateway::FilesGateway(link::EngineLink& link, runtime::Scheduler& scheduler, FilesOptions options)
        : m_link(link), m_scheduler(scheduler), m_options(std::move(options))
    {
        // Set before any archive is read.
        assets::SetInflater(m_options.inflater);
        foundation::Log::Info("assets: zlib sectors of the archives inflated by {} (Files.Inflate {}; 1 libdeflate, 0 {}, how StormLib "
                              "read them: the same bytes, decoded slower)",
                              assets::InflaterName(m_options.inflater), m_options.inflater == assets::Inflater::Zlib ? 0 : 1,
                              assets::InflaterName(assets::Inflater::Zlib));
        if (!m_options.missingPath.empty())
        {
            m_missing = std::make_unique<MissingJournal>(m_options.missingPath, m_options.terminalPid);
            foundation::Log::Info("files: names the client does not find kept in {}, each with its count, callers and what it is "
                                  "(storm's own lookup replayed, other forms)",
                                  m_options.missingPath.string());
        }
        if (!m_options.tracePath.empty())
        {
            m_trace = std::make_unique<Trace>(m_options.tracePath, m_options.traceCapBytes, m_scheduler.Io());
            if (m_trace->Valid())
                foundation::Log::Info("files: trace {} (cap {} MiB): every file call with its times, for the replay bench (bench/FilesReplay)",
                                      m_options.tracePath.string(), m_options.traceCapBytes >> 20);
            else
            {
                foundation::Log::Info("files: trace {} could not be created (error {})", m_options.tracePath.string(), GetLastError());
                m_trace.reset();
            }
        }
        foundation::Log::Info("files: opens send {} first bytes (touch {} KiB), small reads on the requests thread {}, disk handles {}{}, "
                              "closes {}{} (FilesOptions)",
                              m_options.openData == FilesOptions::OpenData::None ? "no" : OpenDataName(m_options.openData),
                              m_options.touchBytes >> 10, SmallReadsName(m_options.smallReads), m_options.keepHandles ? "kept" : "per read",
                              m_options.coldReads ? " (cold reads: no system cache)" : "", m_options.deferClose ? "on the bulk lane" : "at once",
                              "");
    }

    FilesGateway::~FilesGateway() = default;

    void FilesGateway::Flush()
    {
        if (m_trace) m_trace->Flush();
        if (m_missing) m_missing->Flush(m_ready.load(std::memory_order_acquire), false);
    }

    namespace
    {
        void Finish(FilesGateway::Counters& counters, FilesGateway::Trace* trace, Measure& m);
    }

    void FilesGateway::OnStart(const void* payload, uint32_t size, uint8_t* replyBuffer, uint32_t& replySize)
    {
        protocol::FilesStartReply reply{};
        replySize = sizeof(reply);
        protocol::FilesStart start{};
        const auto* bytes = static_cast<const char*>(payload);
        if (size < sizeof(start))
        {
            reply.error = kBadCall;
            std::memcpy(replyBuffer, &reply, sizeof(reply));
            return;
        }
        std::memcpy(&start, bytes, sizeof(start));
        const uint64_t need = uint64_t(start.basePathBytes) + start.dataPathBytes + start.dataPath2Bytes + start.localeBytes;
        if (sizeof(start) + need > size)
        {
            reply.error = kBadCall;
            std::memcpy(replyBuffer, &reply, sizeof(reply));
            return;
        }
        const char* at   = bytes + sizeof(start);
        const auto  take = [&](uint32_t n) {
            std::string s(at, n);
            at += n;
            return s;
        };
        assets::ClientFilesOptions options;
        options.basePath    = std::filesystem::path(take(start.basePathBytes)); // ANSI, as the client holds it
        options.dataPath    = take(start.dataPathBytes);
        options.dataPath2   = take(start.dataPath2Bytes);
        options.locale      = take(start.localeBytes);
        options.keepHandles = m_options.keepHandles;
        options.coldReads   = m_options.coldReads;

        std::lock_guard lock(m_startLock);
        if (assets::ClientFiles* files = m_ready.load(std::memory_order_acquire))
        {
            // The terminal starts the service at the client's first file call (LoadCDKey 0x006B0190 runs before the
            // locale CVar exists), then sends the locale from OpenArchives 0x00405DD0: the chain is opened ahead then.
            // s_dataPath2 is set by SFile::SetDataPathAlternate 0x00421B50 at 0x00406983, after the startup stage.
            files->SetDataPath2(options.dataPath2);
            if (!options.locale.empty()) files->PrefetchChain(options.locale);
            reply.archives = static_cast<uint32_t>(files->PlannedChain().size());
            std::memcpy(replyBuffer, &reply, sizeof(reply));
            return;
        }
        foundation::Log::Info("assets: the client's base path '{}', data path '{}', data path 2 '{}', locale {}", options.basePath.string(),
                              options.dataPath, options.dataPath2, options.locale);
        auto started = assets::ClientFiles::Start(options, assets::core::Logger(&LogSink, nullptr));
        if (!started)
        {
            reply.error = ErrorOf(started.error());
            foundation::Log::Info("assets: the file service did not start: {}", started.error().what);
            std::memcpy(replyBuffer, &reply, sizeof(reply));
            return;
        }
        m_files = std::move(started.value());
        if (m_options.deferClose)
        {
            m_files->SetReleaser([this](std::shared_ptr<void> handle) {
                m_scheduler.SubmitIo(runtime::IoLane::Bulk, [held = std::move(handle)]() mutable { held.reset(); });
            });
        }
        m_ready.store(m_files.get(), std::memory_order_release);
        reply.archives = static_cast<uint32_t>(m_files->PlannedChain().size());
        std::memcpy(replyBuffer, &reply, sizeof(reply));
    }

    void FilesGateway::LogChain()
    {
        assets::ClientFiles* files = m_ready.load(std::memory_order_acquire);
        if (!files || m_chainLogged.exchange(true)) return;
        if (m_chainReady) m_chainReady(*files);
        const std::vector<assets::ChainArchive> chain   = files->Chain();
        const std::vector<std::string>          planned = files->PlannedChain();
        std::string                             order;
        size_t                                  differsAt = SIZE_MAX;
        for (size_t i = 0; i < chain.size(); ++i)
        {
            order += (i ? ", " : "") + chain[i].requested + (chain[i].folder ? " (folder)" : "");
            const std::string expected = i < planned.size() ? "Data\\" + planned[i] : std::string();
            if (differsAt == SIZE_MAX && _stricmp(chain[i].requested.c_str(), expected.c_str()) != 0) differsAt = i;
        }
        if (differsAt == SIZE_MAX && planned.size() != chain.size()) differsAt = std::min(planned.size(), chain.size());
        foundation::Log::Info("assets: chain as the client built it: {} archives [{}]; planned {}: {}", chain.size(), order, planned.size(),
                              differsAt == SIZE_MAX ? std::string("same order") : "differs at " + std::to_string(differsAt));
    }

    namespace
    {
        void Finish(FilesGateway::Counters& counters, FilesGateway::Trace* trace, Measure& m)
        {
            m.record.done      = transport::Clock::Now();
            const int64_t from = m.record.posted ? m.record.posted : m.record.drained;
            counters.wait[static_cast<int>(m.cls)].Add(MicrosOf(m.record.started - from));
            counters.service[static_cast<int>(m.cls)].Add(MicrosOf(m.record.done - m.record.started));
            if (m.record.touchMicros) counters.touches.Add(m.record.touchMicros);
            if (trace) trace->Append(m.record, m.name);
        }

        /// Reads [offset, offset + count) of `file` and answers `request` with `Header` (its `bytes`/`dataBytes`
        /// and `error` filled by `fill`) then the data: inline when it fits the slot, else in an arena lease.
        template <class Header, class Fill>
        void ReplyWithData(link::EngineLink& link, assets::ClientFiles& files, FilesGateway::Counters& counters, FilesGateway::Trace* trace,
                           Measure& m, const transport::SlotRequest& request, Header header, assets::FileToken file, uint64_t offset,
                           uint32_t count, Fill&& fill)
        {
            m.record.started = transport::Clock::Now();
            assets::ReadInfo info;
            if (count <= transport::kSlotPayload - sizeof(Header))
            {
                uint8_t* buffer = link.ReplyBuffer(request);
                auto     read   = files.Read(file, offset, std::span(reinterpret_cast<std::byte*>(buffer + sizeof(Header)), count), &info);
                const uint32_t n = read ? static_cast<uint32_t>(read.value()) : 0;
                fill(header, n, read ? 0u : ErrorOf(read.error()));
                std::memcpy(buffer, &header, sizeof(Header));
                counters.reads.fetch_add(1, std::memory_order_relaxed);
                counters.readBytes.fetch_add(n, std::memory_order_relaxed);
                counters.readMicros.fetch_add(MicrosOf(transport::Clock::Now() - m.record.started), std::memory_order_relaxed);
                m.record.result      = n;
                m.record.touchMicros = info.touchMicros;
                link.CompleteInPlace(request, 0, static_cast<uint32_t>(sizeof(Header)) + n);
                Finish(counters, trace, m);
                return;
            }
            count = std::min(count, link.MaxLeaseBytes());
            transport::Lease lease{};
            uint8_t*         data = nullptr;
            if (!link.AllocateLease(count, lease, data))
            {
                fill(header, 0, kNoMemory);
                m.record.error = kNoMemory;
                link.CompleteWith(request, header);
                Finish(counters, trace, m);
                return;
            }
            auto           read = files.Read(file, offset, std::span(reinterpret_cast<std::byte*>(data), count), &info);
            const uint32_t n    = read ? static_cast<uint32_t>(read.value()) : 0;
            lease.bytes         = n;
            fill(header, n, read ? 0u : ErrorOf(read.error()));
            counters.reads.fetch_add(1, std::memory_order_relaxed);
            counters.readBytes.fetch_add(n, std::memory_order_relaxed);
            counters.readMicros.fetch_add(MicrosOf(transport::Clock::Now() - m.record.started), std::memory_order_relaxed);
            m.record.result      = n;
            m.record.touchMicros = info.touchMicros;
            link.CompleteData(request, 0, &header, sizeof(Header), lease);
            Finish(counters, trace, m);
        }
    }

    void FilesGateway::Register()
    {
        m_link.OnCall(MessageId::FilesStart, [this](const transport::SlotRequest& request) {
            uint32_t replySize = 0;
            OnStart(request.payload, request.size, m_link.ReplyBuffer(request), replySize);
            if (m_trace && request.size >= sizeof(protocol::FilesStart))
            {
                // The start's paths, as the replay bench needs them (base, data, data 2, locale, in order).
                Measure m = Begin(request, Kind::FilesStart, Class::Exists);
                protocol::FilesStart start{};
                std::memcpy(&start, request.payload, sizeof(start));
                m.record.a = start.dataPathBytes;
                m.record.b = start.dataPath2Bytes;
                m.record.c = start.localeBytes;
                m.record.size = start.basePathBytes;
                m.name.assign(reinterpret_cast<const char*>(request.payload) + sizeof(start), request.size - sizeof(start));
                m.record.done = transport::Clock::Now();
                m_trace->Append(m.record, m.name);
            }
            m_link.CompleteInPlace(request, 0, replySize);
        });

        m_link.OnCall(MessageId::ArchiveOpen, [this](const transport::SlotRequest& request) {
            Measure                    m = Begin(request, Kind::ArchiveOpen, Class::Exists);
            protocol::ArchiveOpenReply reply{};
            protocol::ArchiveOpen      ask{};
            std::string_view           path;
            assets::ClientFiles*       files = m_ready.load(std::memory_order_acquire);
            if (!files) reply.error = kNotReady;
            else if (!Parse(request, ask, path) || ask.pathBytes > path.size()) reply.error = kBadCall;
            else
            {
                path     = path.substr(0, ask.pathBytes);
                m.name   = path;
                m.record.a = ask.parent;
                m.record.b = ask.flags;
                m.record.c = static_cast<uint32_t>(ask.priority);
                auto opened = ask.parent ? files->OpenPathAsArchive(ask.parent, path, ask.priority, ask.flags)
                                         : files->OpenArchive(path, ask.priority, ask.flags);
                if (opened)
                {
                    reply.token = opened.value();
                    foundation::Log::Info("assets: archive '{}' priority {} asked by the client -> token {}", path, ask.priority, reply.token);
                }
                else
                {
                    reply.error = ErrorOf(opened.error());
                    foundation::Log::Info("assets: archive '{}' priority {} asked by the client -> refused, error {} ({})", path,
                                          ask.priority, reply.error, opened.error().what);
                }
            }
            m.record.result = reply.token;
            m.record.error  = reply.error;
            m_link.CompleteWith(request, reply);
            if (m_trace)
            {
                m.record.done = transport::Clock::Now();
                m_trace->Append(m.record, m.name);
            }
        });

        m_link.OnCall(MessageId::ArchiveClose, [this](const transport::SlotRequest& request) {
            protocol::ArchiveClose ask{};
            std::string_view       rest;
            assets::ClientFiles*   files = m_ready.load(std::memory_order_acquire);
            uint32_t               error = 0;
            if (!files) error = kNotReady;
            else if (!Parse(request, ask, rest)) error = kBadCall;
            else if (!files->CloseArchive(ask.token)) error = 6; // ERROR_INVALID_HANDLE
            m_link.Complete(request, 0, &error, sizeof(error));
        });

        // A name the client did not find, posted by the terminal after the call (a message: no reply).
        m_link.OnMessage(MessageId::FileMissing, [this](const transport::RecordView& record) {
            const auto* missing = record.As<protocol::FileMissing>();
            if (!missing || !m_missing || sizeof(protocol::FileMissing) + missing->nameBytes > record.size) return;
            m_missing->Add(*missing, std::string_view(reinterpret_cast<const char*>(record.payload) + sizeof(protocol::FileMissing),
                                                      missing->nameBytes));
        });

        m_link.OnCall(MessageId::FilesReport, [this](const transport::SlotRequest& request) {
            protocol::FilesReport report{};
            std::string_view      rest;
            if (Parse(request, report, rest))
            {
                foundation::Log::Info("assets: the client asked {} archives through the engine ({} refused); Wow.exe's own archive open "
                                      "reached {} times since the bridge attached",
                                      report.archivesAsked, report.archivesRefused, report.nativeOpensBlocked);
                LogChain();
            }
            m_link.Complete(request, 0);
        });

        m_link.OnCall(MessageId::FileOpen, [this](const transport::SlotRequest& request) {
            Measure                 m = Begin(request, Kind::FileOpen, Class::Open);
            protocol::FileOpenReply reply{};
            protocol::FileOpen      ask{};
            std::string_view        name;
            assets::ClientFiles*    files = m_ready.load(std::memory_order_acquire);
            if (!files) reply.error = kNotReady;
            else if (!Parse(request, ask, name) || ask.nameBytes > name.size()) reply.error = kBadCall;
            if (reply.error)
            {
                m_link.CompleteWith(request, reply);
                return;
            }
            name       = name.substr(0, ask.nameBytes);
            m.name     = name;
            m.record.a = ask.archive;
            m.record.b = ask.flags;
            m.record.c = ask.prefetch;
            auto opened = files->Open(ask.archive, name, ask.flags);
            if (!opened)
            {
                m_counters.opensMissing.fetch_add(1, std::memory_order_relaxed);
                reply.error    = ErrorOf(opened.error());
                m.cls          = Class::Missing;
                m.record.error = reply.error;
                m_link.CompleteWith(request, reply);
                Finish(m_counters, m_trace.get(), m);
                return;
            }
            const assets::OpenedFile file = opened.value();
            (file.origin == assets::FileOrigin::Chain     ? m_counters.opensChain
             : file.origin == assets::FileOrigin::Archive ? m_counters.opensArchive
                                                          : m_counters.opensDisk)
                .fetch_add(1, std::memory_order_relaxed);
            reply.file      = file.token;
            reply.size      = file.size;
            reply.origin    = static_cast<uint32_t>(file.origin);
            m.record.result = file.token;
            m.record.size   = file.size;
            const uint32_t prefetch = static_cast<uint32_t>(std::min<uint64_t>(ask.prefetch, file.size));
            constexpr uint32_t kInline = transport::kSlotPayload - sizeof(reply);
            const bool small = prefetch <= kInline;
            // The first bytes of an untouched loose file are not read on the requests thread; the reply
            // carries the lookup only, and the file is opened on disk on the latency lane meanwhile.
            // A whole file asked (OpenEx 0x20000: more than the slot holds) always comes with the reply: the client
            // reads it at once.
            const bool noData = prefetch == 0 || (ask.prefetch <= kInline && m_options.openData == FilesOptions::OpenData::None &&
                                                  !files->Touched(file.token));
            if (noData)
            {
                const assets::FileToken token = file.token;
                m_link.CompleteWith(request, reply);
                Finish(m_counters, m_trace.get(), m);
                if (m_options.openData == FilesOptions::OpenData::None && !files->Touched(token))
                {
                    const uint32_t bytes = m_options.touchBytes;
                    m_scheduler.SubmitIo(runtime::IoLane::Latency, [this, files, token, bytes] {
                        assets::ReadInfo info;
                        files->Touch(token, bytes, &info);
                        if (info.touchMicros) m_counters.touches.Add(info.touchMicros);
                    });
                }
                return;
            }
            // The whole file came back: the engine closes it, the terminal keeps the bytes.
            const bool whole = prefetch == file.size;
            m.cls            = small ? Class::Open : Class::OpenWhole;
            // Captured by value: the read may run on an I/O thread after this handler has returned (a
            // reference to `files` would dangle in ClientFiles::Close).
            const auto fill = [files, whole, file](protocol::FileOpenReply& h, uint32_t n, uint32_t error) {
                h.dataBytes = n;
                h.error     = error;
                if (whole && !error && n == file.size)
                {
                    files->Close(file.token);
                    h.file = 0;
                }
            };
            m.record.dataBytes = prefetch;
            if (small && (m_options.openData != FilesOptions::OpenData::Lane || files->Touched(file.token)))
            {
                ReplyWithData(m_link, *files, m_counters, m_trace.get(), m, request, reply, file.token, 0, prefetch, fill);
                return;
            }
            const runtime::IoLane lane = prefetch >= m_scheduler.Io().largeBytes ? runtime::IoLane::Bulk : runtime::IoLane::Latency;
            Queued(m, lane, m_scheduler.QueuedBytes(lane));
            m_scheduler.SubmitIo(
                lane,
                [this, request, reply, files, file, prefetch, fill, m = std::move(m)]() mutable {
                    ReplyWithData(m_link, *files, m_counters, m_trace.get(), m, request, reply, file.token, 0, prefetch, fill);
                },
                prefetch);
        });

        m_link.OnCall(MessageId::FileRead, [this](const transport::SlotRequest& request) {
            Measure                 m = Begin(request, Kind::FileRead, Class::SmallRead);
            protocol::FileReadReply reply{};
            protocol::FileRead      ask{};
            std::string_view        rest;
            assets::ClientFiles*    files = m_ready.load(std::memory_order_acquire);
            if (!files) reply.error = kNotReady;
            else if (!Parse(request, ask, rest)) reply.error = kBadCall;
            if (reply.error)
            {
                m_link.CompleteWith(request, reply);
                return;
            }
            m.record.a = ask.file;
            m.record.b = ask.bytes;
            m.record.c = ask.offset;
            const auto fill = [](protocol::FileReadReply& h, uint32_t n, uint32_t error) {
                h.bytes = n;
                h.error = error;
            };
            constexpr uint32_t kInline = transport::kSlotPayload - sizeof(reply);
            if (ask.bytes <= kInline)
            {
                const bool here = m_options.smallReads == FilesOptions::SmallReads::Always ||
                                  (m_options.smallReads == FilesOptions::SmallReads::IfTouched && files->Touched(ask.file));
                if (here)
                {
                    ReplyWithData(m_link, *files, m_counters, m_trace.get(), m, request, reply, ask.file, ask.offset, ask.bytes, fill);
                    return;
                }
            }
            else
            {
                m.cls = Class::LargeRead;
            }
            const runtime::IoLane lane = ask.bytes >= m_scheduler.Io().largeBytes ? runtime::IoLane::Bulk : runtime::IoLane::Latency;
            Queued(m, lane, m_scheduler.QueuedBytes(lane));
            m_scheduler.SubmitIo(
                lane,
                [this, request, reply, files, ask, fill, m = std::move(m)]() mutable {
                    ReplyWithData(m_link, *files, m_counters, m_trace.get(), m, request, reply, ask.file, ask.offset, ask.bytes, fill);
                },
                ask.bytes);
        });

        m_link.OnCall(MessageId::FileClose, [this](const transport::SlotRequest& request) {
            Measure              m = Begin(request, Kind::FileClose, Class::Close);
            protocol::FileClose  ask{};
            std::string_view     rest;
            assets::ClientFiles* files = m_ready.load(std::memory_order_acquire);
            uint32_t             error = 0;
            if (!files) error = kNotReady;
            else if (!Parse(request, ask, rest)) error = kBadCall;
            else if (!files->Close(ask.file)) error = 6;
            m.record.a     = ask.file;
            m.record.error = error;
            m_link.Complete(request, 0, &error, sizeof(error));
            Finish(m_counters, m_trace.get(), m);
        });

        m_link.OnCall(MessageId::FileExists, [this](const transport::SlotRequest& request) {
            Measure                   m = Begin(request, Kind::FileExists, Class::Exists);
            protocol::FileExistsReply reply{};
            protocol::FileExists      ask{};
            std::string_view          name;
            assets::ClientFiles*      files = m_ready.load(std::memory_order_acquire);
            m_counters.exists.fetch_add(1, std::memory_order_relaxed);
            if (files && Parse(request, ask, name) && ask.nameBytes <= name.size())
            {
                name        = name.substr(0, ask.nameBytes);
                m.name      = name;
                m.record.b  = ask.flags;
                reply.found = files->Exists(name, ask.flags) ? 1 : 0;
                if (reply.found)
                {
                    if (auto opened = files->Open(0, name, ask.flags))
                    {
                        reply.opens = 1;
                        reply.size  = opened.value().size;
                        files->Close(opened.value().token);
                    }
                }
            }
            m.record.result = reply.found;
            m.record.size   = reply.size;
            m_link.CompleteWith(request, reply);
            Finish(m_counters, m_trace.get(), m);
        });
    }
}
