// In-memory writer of an MSCP v2 capture stream (chunks + deltas), header-only.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
#include "wxl/host/capture/Format.hpp"

namespace wxl::host::capture {

    class Writer {
        public:
        const std::vector<uint8_t>& Bytes() const {
            return m_bytes;
        }

        void Clear() {
            m_bytes.clear();
        }

        /// A word written before, at @p at (a count known only once what follows it is written).
        void Patch32(size_t at, uint32_t value) {
            std::memcpy(&m_bytes[at], &value, sizeof(value));
        }

        void Reserve(size_t size) {
            m_bytes.reserve(size);
        }

        void Put(const void* data, size_t size) {
            if (!size) {
                return;
            }
            const uint8_t* bytes = static_cast<const uint8_t*>(data);
            m_bytes.insert(m_bytes.end(), bytes, bytes + size);
        }

        void Put32(uint32_t value) {
            Put(&value, sizeof(value));
        }

        void Put64(uint64_t value) {
            Put(&value, sizeof(value));
        }

        template <class T>
        void PutRecord(const T& record) {
            Put(&record, sizeof(T));
        }

        size_t Begin(uint32_t id) {
            Put32(id);
            Put32(0);
            return m_bytes.size();
        }

        void End(size_t start) {
            const uint32_t size = static_cast<uint32_t>(m_bytes.size() - start);
            std::memcpy(&m_bytes[start - 4], &size, sizeof(size));

            while (m_bytes.size() % 4) {
                m_bytes.push_back(0);
            }
        }

        void Delta(uint32_t id, const void* now, size_t size, std::vector<uint8_t>& last) {
            const uint8_t* bytes = static_cast<const uint8_t*>(now);

            struct Run {
                uint32_t offset;
                uint32_t length;
            };

            // One run per 64-byte block at most, kept on the stack: a delta is written at every draw (a heap
            // vector would be allocated on each call).
            constexpr size_t kBlock   = 64;
            constexpr size_t kMaxRuns = 256;
            Run              runs[kMaxRuns];
            size_t           count = 0;

            if (last.size() != size || (size + kBlock - 1) / kBlock > kMaxRuns) {
                runs[count++] = { 0, static_cast<uint32_t>(size) };
            } else {
                for (size_t at = 0; at < size; at += kBlock) {
                    const size_t length = size - at < kBlock ? size - at : kBlock;
                    if (std::memcmp(bytes + at, last.data() + at, length) == 0) {
                        continue;
                    }
                    if (count && runs[count - 1].offset + runs[count - 1].length == at) {
                        runs[count - 1].length += static_cast<uint32_t>(length);
                    } else {
                        runs[count++] = { static_cast<uint32_t>(at), static_cast<uint32_t>(length) };
                    }
                }
            }

            if (!count) {
                return;
            }

            const size_t start = Begin(id);
            Put32(static_cast<uint32_t>(size));
            Put32(static_cast<uint32_t>(count));
            for (size_t i = 0; i < count; ++i) {
                Put32(runs[i].offset);
                Put32(runs[i].length);
                Put(bytes + runs[i].offset, runs[i].length);
            }
            End(start);
            if (last.size() != size) {
                last.assign(bytes, bytes + size);
            } else {
                for (size_t i = 0; i < count; ++i) std::memcpy(last.data() + runs[i].offset, bytes + runs[i].offset, runs[i].length);
            }
        }

        private:
        std::vector<uint8_t> m_bytes;
    };

} // namespace wxl::host::capture
