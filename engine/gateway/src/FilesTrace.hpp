// The trace of the file calls (FilesGateway::Trace, protocol/FileTrace.hpp), for the replay bench (bench/FilesReplay):
// a private part of FilesGateway.cpp and FilesCalls.cpp.

#pragma once

#include "wxl/host/gateway/FilesGateway.hpp"
#include "wxl/host/protocol/FileTrace.hpp"
#include "wxl/host/runtime/Scheduler.hpp"
#include "wxl/host/transport/Wake.hpp"

#include <windows.h>

#include <cstring>
#include <filesystem>
#include <mutex>
#include <string_view>
#include <vector>

namespace wxl::host::gateway
{
    namespace filetrace = protocol::filetrace;

    /// The trace file (protocol/FileTrace.hpp): records appended under a lock into a buffer, written by the periodic
    /// thread (and when the buffer passes 4 MiB). Past the cap, records are counted and dropped.
    class FilesGateway::Trace
    {
    public:
        Trace(const std::filesystem::path& path, uint64_t cap, const runtime::IoPlan& io) : m_cap(cap)
        {
            std::error_code ignored;
            std::filesystem::path previous = path;
            previous.replace_extension(L".previous.trace");
            if (std::filesystem::exists(path, ignored)) std::filesystem::rename(path, previous, ignored);
            m_file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (m_file == INVALID_HANDLE_VALUE) return;
            filetrace::Header header{};
            header.magic                = filetrace::kMagic;
            header.version              = filetrace::kVersion;
            header.qpcFrequency         = transport::Clock::Frequency();
            header.startQpc             = transport::Clock::Now();
            header.engineThreadsLatency = io.latency;
            header.engineThreadsBulk    = io.bulk;
            DWORD written               = 0;
            WriteFile(m_file, &header, sizeof(header), &written, nullptr);
            m_written = written;
        }
        ~Trace()
        {
            Flush();
            if (m_file != INVALID_HANDLE_VALUE) CloseHandle(m_file);
        }
        bool Valid() const { return m_file != INVALID_HANDLE_VALUE; }

        void Append(filetrace::Record record, std::string_view name)
        {
            if (m_file == INVALID_HANDLE_VALUE) return;
            name             = name.substr(0, 1024);
            record.nameBytes = static_cast<uint16_t>(name.size());
            record.bytes     = static_cast<uint16_t>(sizeof(record) + name.size());
            bool flush       = false;
            {
                std::lock_guard lock(m_bufferLock);
                if (m_written + m_buffer.size() + record.bytes > m_cap)
                {
                    ++m_dropped;
                    return;
                }
                const size_t at = m_buffer.size();
                m_buffer.resize(at + record.bytes);
                std::memcpy(m_buffer.data() + at, &record, sizeof(record));
                if (!name.empty()) std::memcpy(m_buffer.data() + at + sizeof(record), name.data(), name.size());
                ++m_records;
                flush = m_buffer.size() >= (4u << 20);
            }
            if (flush) Flush();
        }

        void Flush()
        {
            std::lock_guard file(m_fileLock);
            std::vector<uint8_t> out;
            {
                std::lock_guard lock(m_bufferLock);
                out.swap(m_buffer);
                m_written += out.size();  // counted now, so the cap holds while it is written
            }
            if (out.empty() || m_file == INVALID_HANDLE_VALUE) return;
            DWORD written = 0;
            WriteFile(m_file, out.data(), static_cast<DWORD>(out.size()), &written, nullptr);
        }

        uint64_t Records()
        {
            std::lock_guard lock(m_bufferLock);
            return m_records;
        }
        uint64_t Dropped()
        {
            std::lock_guard lock(m_bufferLock);
            return m_dropped;
        }

    private:
        HANDLE               m_file = INVALID_HANDLE_VALUE;
        uint64_t             m_cap;
        uint64_t             m_written = 0;
        uint64_t             m_records = 0;
        uint64_t             m_dropped = 0;
        std::vector<uint8_t> m_buffer;
        std::mutex           m_bufferLock;
        std::mutex           m_fileLock;
    };
}
