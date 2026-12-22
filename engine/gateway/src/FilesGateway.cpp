// File calls of the terminal -> wxl::host::assets::ClientFiles (FilesGateway.hpp): the start of the service. The call
// handlers are in FilesCalls.cpp, their error codes in FilesErrors.hpp, the trace in FilesTrace.hpp, the journal of
// missing names in FilesMissingJournal.hpp, the periodic lines in FilesStats.cpp.

#include "wxl/host/gateway/FilesGateway.hpp"

#include "FilesErrors.hpp"
#include "FilesMissingJournal.hpp"
#include "FilesTrace.hpp"

#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/runtime/Scheduler.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::gateway
{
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
        using filecalls::ErrorOf;
        using filecalls::kBadCall;

        void LogSink(void*, assets::core::LogLevel, std::string_view line) { foundation::Log::Line(line); }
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
                                  assets::PathText(m_options.missingPath));
        }
        if (!m_options.tracePath.empty())
        {
            m_trace = std::make_unique<Trace>(m_options.tracePath, m_options.traceCapBytes, m_scheduler.Io());
            if (m_trace->Valid())
                foundation::Log::Info("files: trace {} (cap {} MiB): every file call with its times, for the replay bench (bench/FilesReplay)",
                                      assets::PathText(m_options.tracePath), m_options.traceCapBytes >> 20);
            else
            {
                foundation::Log::Info("files: trace {} could not be created (error {})", assets::PathText(m_options.tracePath), GetLastError());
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
        options.basePath    = assets::ClientPath(take(start.basePathBytes)); // UTF-8, as the client holds it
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
        // The base path is logged in UTF-8, as the data paths and the locale beside it are.
        foundation::Log::Info("assets: the client's base path '{}', data path '{}', data path 2 '{}', locale {}",
                              assets::PathText(options.basePath), options.dataPath, options.dataPath2, options.locale);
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
}
