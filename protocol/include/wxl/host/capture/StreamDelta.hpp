// The decoding primitives of the capture reader (Stream.hpp), header-only for x86 and x64: the states the deltas apply
// to, the runs of a data patch and of a delta, and the cursor over a chunk body.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "wxl/host/capture/Format.hpp"

namespace wxl::host::capture {

    /// The states the deltas apply to: the structures themselves, decoded in place and handed to the sink as they are.
    struct StreamState {
        DeviceState state = {};
        RenderState states[kRenderStates] = {};

        void Reset() {
            state = {};
            std::memset(states, 0, sizeof(states));
        }
    };

    /// The runs of a kChunkDataPatch applied to @p range, the reader's copy of the pool at @p record's offset (at least
    /// record.size bytes). False if a run lies outside the range or the bytes are short.
    inline bool ApplyDataPatch(const DataRecord& record, uint32_t runs, const uint8_t* bytes, size_t size, uint8_t* range) {
        size_t at = 0;
        for (uint32_t i = 0; i < runs; ++i) {
            uint32_t offset = 0, length = 0;
            if (size - at < 8) {
                return false;
            }
            std::memcpy(&offset, bytes + at, 4);
            std::memcpy(&length, bytes + at + 4, 4);
            at += 8;
            if (offset > record.size || length > record.size - offset || size - at < length) {
                return false;
            }
            std::memcpy(range + offset, bytes + at, length);
            at += length;
        }
        return true;
    }

    namespace detail {
        struct SpanCursor {
            const uint8_t* data;
            size_t         size;
            size_t         at = 0;

            bool Take(void* out, size_t n) {
                if (size - at < n) {
                    return false;
                }
                std::memcpy(out, data + at, n);
                at += n;
                return true;
            }

            template <class T>
            bool Take(T& out) {
                return Take(&out, sizeof(T));
            }

            const uint8_t* Slice(size_t n) {
                if (size - at < n) {
                    return nullptr;
                }
                const uint8_t* ptr = data + at;
                at += n;
                return ptr;
            }
        };

        inline bool ApplyDelta(SpanCursor& c, void* targetBytes, size_t targetSize, std::string* error) {
            uint8_t* const target = static_cast<uint8_t*>(targetBytes);
            uint32_t total = 0;
            uint32_t runs = 0;
            if (!c.Take(total) || !c.Take(runs) || total != targetSize) {
                if (error) *error = "delta with an invalid size";
                return false;
            }
            for (uint32_t i = 0; i < runs; i++) {
                uint32_t offset = 0;
                uint32_t length = 0;
                if (!c.Take(offset) || !c.Take(length) || offset > total || length > total - offset ||
                    !c.Take(target + offset, length)) {
                    if (error) *error = "delta run out of bounds";
                    return false;
                }
            }
            return true;
        }

        /// A delta over a byte copy of the state (the capture bench keeps its own).
        inline bool ApplyDelta(SpanCursor& c, std::vector<uint8_t>& target, std::string* error) {
            return ApplyDelta(c, target.data(), target.size(), error);
        }
    } // namespace detail

} // namespace wxl::host::capture
