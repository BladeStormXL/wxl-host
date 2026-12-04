// How the zlib sectors of the MPQ archives are inflated.
//
// StormLib bundles zlib 1.2.5 and inflates every zlib sector with it (SCompression.cpp, Decompress_ZLIB):
// one inflateInit/inflate/inflateEnd per sector, 4 KiB of output for most files of the 3.3.5a archives.
// libdeflate 1.26 (deps/libdeflate) decodes the same streams faster, with code picked at run time for the
// processor (BMI2 on x86-64). The choice is process-wide: every FileSystem and ClientFiles reads through it.
//
// A stream libdeflate refuses (a corrupt sector, or a zlib header asking for a preset dictionary, which zlib
// answers with 0 bytes and success) is given to zlib, which decides: a read ends exactly as it did with zlib
// alone, success or failure, byte for byte. On a valid stream both decoders write the same bytes (DEFLATE is
// exactly specified, and both check the stream's Adler-32).

#pragma once

#include <cstdint>

namespace wxl::host::assets {

    enum class Inflater : uint8_t {
        Zlib,       ///< zlib 1.2.5, bundled in StormLib: how StormLib reads by itself
        Libdeflate, ///< libdeflate 1.26, zlib when it refuses a stream (the default)
    };

    /// The inflater of every later read, on every thread (a thread under ScopedInflater excepted).
    void SetInflater(Inflater inflater) noexcept;

    [[nodiscard]] Inflater CurrentInflater() noexcept;

    /// "zlib 1.2.5 (StormLib)" or "libdeflate 1.26", for the log.
    [[nodiscard]] const char* InflaterName(Inflater inflater) noexcept;

    /// For the calling thread only, as long as it lives: @p inflater in place of the process-wide one. Lets a
    /// test or a bench read one file through both on one mount.
    class ScopedInflater {
        public:
        explicit ScopedInflater(Inflater inflater) noexcept;
        ~ScopedInflater();
        ScopedInflater(const ScopedInflater&) = delete;
        ScopedInflater& operator=(const ScopedInflater&) = delete;

        private:
        int m_previous;
    };

    /// What the inflater did since the last call, on every thread. Counted only while CountInflates(true):
    /// each sector then costs two reads of the clock (bench and tests only).
    struct InflateCounters {
        uint64_t sectors = 0;   ///< zlib streams inflated
        uint64_t inBytes = 0;   ///< compressed bytes
        uint64_t outBytes = 0;  ///< bytes written
        uint64_t nanos = 0;     ///< time inside the inflater
        uint64_t refused = 0;   ///< streams libdeflate refused, decided by zlib
    };

    void CountInflates(bool on) noexcept;

    [[nodiscard]] InflateCounters TakeInflateCounters() noexcept;

} // namespace wxl::host::assets
