// The engine's side of LinkBench (Bench.hpp).
//
// BenchBlob modes (protocol.lua): the data starts in the engine's own memory (what a decompressor writes
// into a private buffer), then crosses:
//   0 arena:    copied into an arena lease, the reply names the lease (one copy here, one in the terminal);
//   1 ring:     copied into ring records of `chunk` bytes for the terminal's receiver thread (two copies);
//   2 wpm:      WriteProcessMemory straight into the terminal's buffer (one copy, by the kernel);
//   3 in place: an arena lease the producer would have written in place: no copy here (the transport only);
//   4 inline:   copied into the slot's inline reply (up to kSlotPayload bytes: small files, DBC fields).

#include "Bench.hpp"

#include "wxl/host/foundation/Log.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace wxl::host::app
{
    using namespace wxl::host::transport;

    namespace
    {
        struct BenchState
        {
            std::vector<uint32_t> source;  ///< the pattern, kArenaBytes long
            HANDLE                terminalVm  = nullptr;
            uint32_t              received    = 0;
            uint32_t              outOfOrder  = 0;
            uint32_t              nextSeq     = 0;
            uint64_t              bytes       = 0;
        };

        BenchState& State()
        {
            static BenchState state;
            if (state.source.empty())
            {
                state.source.resize(kArenaBytes / 4);
                for (uint32_t i = 0; i < state.source.size(); ++i) state.source[i] = BenchWord(i);
            }
            return state;
        }
    }

    void RegisterBench(link::EngineLink& link, runtime::Scheduler&)
    {
        link.OnMessage(protocol::MessageId::BenchEcho, [&link](const RecordView& record) {
            if (const auto* echo = record.As<protocol::BenchEcho>()) link.Out().Post(protocol::BenchEchoReply{ echo->seq, 0, echo->sentQpc });
        });
        link.OnMessage(protocol::MessageId::BenchData, [](const RecordView& record) {
            if (const auto* data = record.As<protocol::BenchData>())
            {
                BenchState& s = State();
                if (data->seq != s.nextSeq) ++s.outOfOrder;
                s.nextSeq = data->seq + 1;
                ++s.received;
                s.bytes += record.size;
            }
        });
        link.OnMessage(protocol::MessageId::BenchDataEnd, [&link](const RecordView&) {
            BenchState& s = State();
            link.Out().Post(protocol::BenchDataReport{ s.received, s.outOfOrder, s.bytes });
            s.received = s.outOfOrder = s.nextSeq = 0;
            s.bytes                               = 0;
        });

        link.OnCall(protocol::MessageId::BenchEcho, [&link](const SlotRequest& request) {
            protocol::BenchEchoReply reply{};
            std::memcpy(&reply, request.payload, std::min<uint32_t>(request.size, sizeof reply));
            link.CompleteWith(request, reply);
        });

        link.OnCall(protocol::MessageId::BenchBlob, [&link](const SlotRequest& request) {
            if (request.size < sizeof(protocol::BenchBlob))
            {
                link.Complete(request, static_cast<uint32_t>(CallStatus::BadRequest));
                return;
            }
            protocol::BenchBlob blob;
            std::memcpy(&blob, request.payload, sizeof blob);
            BenchState&    s     = State();
            const uint8_t* src   = reinterpret_cast<const uint8_t*>(s.source.data());
            const uint32_t bytes = std::min<uint32_t>(blob.bytes, static_cast<uint32_t>(s.source.size() * 4));
            protocol::BenchBlobReply reply{ bytes, 1 };
            switch (blob.mode)
            {
            case 0:
            case 3:
            {
                Lease    lease;
                uint8_t* at = nullptr;
                if (!link.AllocateLease(bytes, lease, at))
                {
                    link.Complete(request, static_cast<uint32_t>(CallStatus::ArenaFull));
                    return;
                }
                if (blob.mode == 0) std::memcpy(at, src, bytes);
                link.CompleteData(request, 0, &reply, sizeof reply, lease);
                return;
            }
            case 1:
            {
                const uint32_t chunk = std::max<uint32_t>(64, std::min<uint32_t>(blob.chunk, link.Out().MaxPayload() - 16));
                reply.chunks         = 0;
                for (uint32_t offset = 0; offset < bytes; offset += chunk)
                {
                    const uint32_t size = std::min(chunk, bytes - offset);
                    const bool     ok   = link.Out().PostWith(static_cast<uint16_t>(protocol::MessageId::BenchBlobChunk),
                                                              static_cast<uint32_t>(sizeof(protocol::BenchBlobChunk)) + size, [&](uint8_t* at) {
                                                                  const protocol::BenchBlobChunk header{ offset, size, bytes, 0 };
                                                                  std::memcpy(at, &header, sizeof header);
                                                                  std::memcpy(at + sizeof header, src + offset, size);
                                                              });
                    if (!ok)
                    {
                        link.Complete(request, static_cast<uint32_t>(CallStatus::Failed));
                        return;
                    }
                    ++reply.chunks;
                }
                link.CompleteWith(request, reply);
                return;
            }
            case 2:
            {
                if (!s.terminalVm)
                    s.terminalVm = OpenProcess(PROCESS_VM_WRITE | PROCESS_VM_OPERATION, FALSE, link.Header().terminalPid);
                SIZE_T written = 0;
                const bool ok  = s.terminalVm && WriteProcessMemory(s.terminalVm, reinterpret_cast<void*>(static_cast<uintptr_t>(blob.dstAddress)),
                                                                     src, bytes, &written) && written == bytes;
                link.Complete(request, ok ? 0u : static_cast<uint32_t>(CallStatus::Failed), &reply, sizeof reply);
                return;
            }
            case 4:
            {
                // The inline reply: BenchBlobReply then the data, in the slot itself.
                const uint32_t room = kSlotPayload - static_cast<uint32_t>(sizeof reply);
                const uint32_t n    = std::min(bytes, room);
                reply.bytes         = n;
                uint8_t* out        = link.ReplyBuffer(request);
                std::memcpy(out, &reply, sizeof reply);
                std::memcpy(out + sizeof reply, src, n);
                link.CompleteInPlace(request, 0, static_cast<uint32_t>(sizeof reply) + n);
                return;
            }
            default: link.Complete(request, static_cast<uint32_t>(CallStatus::BadRequest)); return;
            }
        });
    }
}
