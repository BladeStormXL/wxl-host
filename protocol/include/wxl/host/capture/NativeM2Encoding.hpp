// SPDX-License-Identifier: GPL-3.0-or-later
// The encoding helpers the native M2 chunk codecs share (NativeM2Instances.hpp, NativeM2SlotState.hpp): uint16
// length-prefixed strings and fixed-size POD record batches behind an { abi, count } header. Header-only, x86 and x64.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "wxl/host/capture/NativeM2Types.hpp"
#include "wxl/host/capture/Writer.hpp"

namespace wxl::host::capture {

    namespace detail {

        /// Reads a uint16 length-prefixed UTF-8 string view from a chunk payload.
        inline bool ReadLenString(const uint8_t* body, size_t size, size_t& at, std::string_view& out, const char*& why) {
            if (size - at < 2u) {
                why = "M2MD string length truncated";
                return false;
            }
            uint16_t len = 0u;
            std::memcpy(&len, body + at, 2u);
            at += 2u;
            if (len > kNativeM2MaxPathBytes) {
                why = "M2MD string exceeds maximum path length";
                return false;
            }
            if (size - at < len) {
                why = "M2MD string payload truncated";
                return false;
            }
            out = std::string_view(reinterpret_cast<const char*>(body + at), len);
            at += len;
            return true;
        }

        /// Writes a uint16 length-prefixed UTF-8 string to the capture writer.
        inline void WriteLenString(Writer& out, std::string_view str) {
            const uint16_t len = static_cast<uint16_t>(str.size());
            out.Put(&len, 2u);
            if (len > 0u) {
                out.Put(str.data(), len);
            }
        }

        /// Decodes a fixed-size POD record batch preceded by an { abi, count } header.
        template <typename HeaderT, typename RecordT>
        inline bool DecodeRecordBatch(const uint8_t* body,
                                      size_t size,
                                      uint32_t maxCount,
                                      const RecordT*& records,
                                      uint32_t& count,
                                      const char*& why) {
            why     = nullptr;
            records = nullptr;
            count   = 0u;
            if (!body || size < sizeof(HeaderT)) {
                why = "M2 batch chunk shorter than header";
                return false;
            }
            HeaderT hdr = {};
            std::memcpy(&hdr, body, sizeof(hdr));
            if (hdr.abi != kNativeM2Abi) {
                why = "M2 batch chunk unknown abi";
                return false;
            }
            if (hdr.count > maxCount) {
                why = "M2 batch chunk count exceeds maximum";
                return false;
            }
            const size_t expected = sizeof(HeaderT) + static_cast<size_t>(hdr.count) * sizeof(RecordT);
            if (size != expected) {
                why = size < expected ? "M2 batch chunk shorter than count" : "M2 batch chunk longer than count";
                return false;
            }
            count   = hdr.count;
            records = count ? reinterpret_cast<const RecordT*>(body + sizeof(HeaderT)) : nullptr;
            return true;
        }

        /// Serializes a fixed-size POD record batch preceded by an { abi, count } header.
        template <typename HeaderT, typename RecordT>
        inline void WriteRecordBatch(Writer& out, uint32_t chunkId, const RecordT* records, uint32_t count) {
            HeaderT hdr = {};
            hdr.abi     = kNativeM2Abi;
            hdr.count   = count;
            const size_t start = out.Begin(chunkId);
            out.PutRecord(hdr);
            if (count > 0u && records) {
                out.Put(records, static_cast<size_t>(count) * sizeof(RecordT));
            }
            out.End(start);
        }

    } // namespace detail

} // namespace wxl::host::capture
