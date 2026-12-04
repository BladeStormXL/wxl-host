// The zlib sectors' inflater (wxl/host/assets/Inflate.hpp): installed into StormLib once, by the first archive
// open (SCompSetInflate, a local change of deps/StormLib), it sends each zlib stream to libdeflate or to
// StormLib's own zlib.

#include "Internal/Inflate.hpp"

#include "wxl/host/assets/Inflate.hpp"

#include <StormLib.h>
#include <libdeflate.h>

#include <atomic>
#include <chrono>
#include <mutex>

namespace wxl::host::assets {

    namespace {

        constexpr int kNoOverride = -1;

        std::atomic<Inflater> g_inflater{Inflater::Libdeflate};
        thread_local int t_override = kNoOverride;

        std::atomic<bool> g_counting{false};
        std::atomic<uint64_t> g_sectors{0};
        std::atomic<uint64_t> g_inBytes{0};
        std::atomic<uint64_t> g_outBytes{0};
        std::atomic<uint64_t> g_nanos{0};
        std::atomic<uint64_t> g_refused{0};

        /// One decompressor per thread, made at the thread's first zlib sector and freed with the thread
        /// (libdeflate's decompressor is not to be shared between threads: libdeflate.h).
        struct ThreadDecompressor {
            libdeflate_decompressor* decompressor = nullptr;

            ~ThreadDecompressor() {
                if (decompressor != nullptr) {
                    libdeflate_free_decompressor(decompressor);
                }
            }

            libdeflate_decompressor* Get() {
                if (decompressor == nullptr) {
                    decompressor = libdeflate_alloc_decompressor();
                }
                return decompressor;
            }
        };

        thread_local ThreadDecompressor t_decompressor;

        /// StormLib's zlib entry: one zlib stream of @p inBytes into at most *@p outBytes; *@p outBytes gets the
        /// bytes written; non-zero on success (SCompression.cpp, Decompress_ZLIB).
        int Inflate(void* out, int* outBytes, void* in, int inBytes, Inflater inflater) {
            if (inflater == Inflater::Libdeflate && inBytes >= 0 && *outBytes >= 0) {
                if (libdeflate_decompressor* decompressor = t_decompressor.Get()) {
                    size_t used = 0;
                    size_t written = 0;
                    const libdeflate_result result =
                        libdeflate_zlib_decompress_ex(decompressor, in, static_cast<size_t>(inBytes), out,
                                                      static_cast<size_t>(*outBytes), &used, &written);
                    if (result == LIBDEFLATE_SUCCESS) {
                        *outBytes = static_cast<int>(written);
                        return 1;
                    }
                }
                // Refused: zlib decides, so the read ends as it does with zlib alone (Inflate.hpp). Whatever libdeflate wrote
                // is overwritten by zlib's bytes, or by StormLib's zero fill behind them, or the read fails.
                g_refused.fetch_add(1, std::memory_order_relaxed);
            }
            return SCompInflateZlib(out, outBytes, in, inBytes);
        }

        int WINAPI InflateHook(void* out, int* outBytes, void* in, int inBytes) {
            const Inflater inflater =
                t_override != kNoOverride ? static_cast<Inflater>(t_override) : g_inflater.load(std::memory_order_relaxed);
            if (!g_counting.load(std::memory_order_relaxed)) {
                return Inflate(out, outBytes, in, inBytes, inflater);
            }
            const auto started = std::chrono::steady_clock::now();
            const int result = Inflate(out, outBytes, in, inBytes, inflater);
            const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count();
            g_sectors.fetch_add(1, std::memory_order_relaxed);
            g_inBytes.fetch_add(static_cast<uint64_t>(inBytes), std::memory_order_relaxed);
            g_outBytes.fetch_add(result != 0 ? static_cast<uint64_t>(*outBytes) : 0, std::memory_order_relaxed);
            g_nanos.fetch_add(static_cast<uint64_t>(nanos), std::memory_order_relaxed);
            return result;
        }

    } // namespace

    void SetInflater(Inflater inflater) noexcept {
        g_inflater.store(inflater, std::memory_order_relaxed);
    }

    Inflater CurrentInflater() noexcept {
        return t_override != kNoOverride ? static_cast<Inflater>(t_override) : g_inflater.load(std::memory_order_relaxed);
    }

    const char* InflaterName(Inflater inflater) noexcept {
        return inflater == Inflater::Zlib ? "zlib 1.2.5 (StormLib)" : "libdeflate " LIBDEFLATE_VERSION_STRING;
    }

    ScopedInflater::ScopedInflater(Inflater inflater) noexcept : m_previous(t_override) {
        t_override = static_cast<int>(inflater);
    }

    ScopedInflater::~ScopedInflater() {
        t_override = m_previous;
    }

    void CountInflates(bool on) noexcept {
        g_counting.store(on, std::memory_order_relaxed);
    }

    InflateCounters TakeInflateCounters() noexcept {
        InflateCounters out;
        out.sectors = g_sectors.exchange(0, std::memory_order_relaxed);
        out.inBytes = g_inBytes.exchange(0, std::memory_order_relaxed);
        out.outBytes = g_outBytes.exchange(0, std::memory_order_relaxed);
        out.nanos = g_nanos.exchange(0, std::memory_order_relaxed);
        out.refused = g_refused.exchange(0, std::memory_order_relaxed);
        return out;
    }

    namespace internal {

        void InstallInflater() {
            static std::once_flag once;
            std::call_once(once, [] { SCompSetInflate(&InflateHook); });
        }

    } // namespace internal

} // namespace wxl::host::assets
