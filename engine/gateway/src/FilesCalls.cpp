// The call handlers of the file service (FilesGateway::Register): each file call of the terminal answered from
// wxl::host::assets::ClientFiles, measured for the periodic lines (FilesStats.cpp) and the trace (FilesTrace.hpp). The
// start of the service is in FilesGateway.cpp, the error codes in FilesErrors.hpp.

#include "wxl/host/gateway/FilesGateway.hpp"

#include "FilesErrors.hpp"
#include "FilesMissingJournal.hpp"
#include "FilesTrace.hpp"

#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/protocol/FileTrace.hpp"
#include "wxl/host/runtime/Scheduler.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::gateway
{
    namespace filetrace = protocol::filetrace;
    using filetrace::Kind;

    namespace
    {
        using protocol::MessageId;
        using Class = FilesGateway::Class;

        using filecalls::ErrorOf;
        using filecalls::kBadCall;
        using filecalls::kNoMemory;
        using filecalls::kNotReady;

        /// The fixed part of a request and the variable bytes after it; false when the request is shorter.
        template <class T>
        bool Parse(const transport::SlotRequest& request, T& fixed, std::string_view& tail)
        {
            if (request.size < sizeof(T)) return false;
            std::memcpy(&fixed, request.payload, sizeof(T));
            tail = std::string_view(reinterpret_cast<const char*>(request.payload) + sizeof(T), request.size - sizeof(T));
            return true;
        }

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

        // SFile::RebuildHash 0x00423D70 in the client: its loose files changed. Before the start there is no table yet.
        m_link.OnCall(MessageId::FilesRefresh, [this](const transport::SlotRequest& request) {
            if (assets::ClientFiles* files = m_ready.load(std::memory_order_acquire))
            {
                files->RefreshLooseFiles();
                foundation::Log::Info("assets: the client cleared its table of loose files (SFile::RebuildHash 0x00423D70); ours is "
                                      "listed again at its next use");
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
