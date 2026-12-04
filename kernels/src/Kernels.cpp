// The kernels' table and the choice of the level (Kernels.hpp). Compiled without /arch: this unit runs on every
// machine and only reads the features.

#include "wxl/host/kernels/Kernels.hpp"

#include "Variants.hpp"
#include "wxl/host/cpu/Features.hpp"

#include <cstdio>

namespace wxl::host::kernels
{
    static_assert(kStreamMinimum == variants::kStreamMinimumBytes, "Kernels.hpp and Variants.hpp give the same threshold");

    namespace
    {
        // Constant: the base variants are active from the first instruction, before any static constructor.
        constexpr Table kBase = {
            &variants::Hash64Sse2,
            &variants::Crc32cSse2,
            &variants::CopyStreamSse2,
            &variants::CullFrustumIndicesSse2,
            &variants::CullFrustumMaskSse2,
            Level::Sse2,
            Level::Sse2,
            Level::Sse2,
            Level::Sse2,
        };
    }

    namespace detail
    {
        constinit Table g_active = kBase;
    }

    namespace
    {
        constinit Choice g_choice = { Request{}, Level::Sse2, Level::Sse2, kBase, "kernels: not selected yet (base variants)" };

        bool SameText(std::string_view a, const char* b)
        {
            size_t i = 0;
            for (; i < a.size() && b[i]; ++i)
            {
                char c = a[i];
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                if (c != b[i]) return false;
            }
            return i == a.size() && !b[i];
        }

        /// The first requirement of @p level the machine lacks, or nullptr. The sets are MSVC's /arch levels
        /// (x86-64-v2, v3, v4 of the System V psABI 1.0, section 3.1.1): what code compiled with that /arch may use.
        const char* Missing(Level level, const cpu::Features& f)
        {
            switch (level)
            {
            case Level::Sse2:
                return f.sse2 ? nullptr : "sse2: no sse2";
            case Level::Sse42:
                if (!f.sse3) return "sse4.2: no sse3";
                if (!f.ssse3) return "sse4.2: no ssse3";
                if (!f.sse41) return "sse4.2: no sse4.1";
                if (!f.sse42) return "sse4.2: no sse4.2";
                if (!f.popcnt) return "sse4.2: no popcnt";
                return nullptr;
            case Level::Avx2:
                if (f.avxCpu && !f.ymmOs) return "avx2: the OS does not save the YMM state (XCR0 bits 1-2)";
                if (!f.avx) return "avx2: no avx";
                if (!f.avx2) return "avx2: no avx2";
                if (!f.fma) return "avx2: no fma";
                if (!f.bmi1) return "avx2: no bmi1";
                if (!f.bmi2) return "avx2: no bmi2";
                if (!f.lzcnt) return "avx2: no lzcnt";
                if (!f.movbe) return "avx2: no movbe";
                if (!f.f16c) return "avx2: no f16c";
                return nullptr;
            case Level::Avx512:
                if (f.avx512fCpu && !f.zmmOs) return "avx512: the OS does not save the ZMM state (XCR0 bits 5-7)";
                if (!f.avx512f) return "avx512: no avx512f";
                if (!f.avx512cd) return "avx512: no avx512cd";
                if (!f.avx512bw) return "avx512: no avx512bw";
                if (!f.avx512dq) return "avx512: no avx512dq";
                if (!f.avx512vl) return "avx512: no avx512vl";
                return nullptr;
            }
            return "unknown level";
        }

        template <size_t N>
        void Append(char (&line)[N], size_t& at, const char* format, auto... args)
        {
            if (at >= N) return;
            const int n = std::snprintf(line + at, N - at, format, args...);
            if (n > 0) at = (at + static_cast<size_t>(n) < N) ? at + static_cast<size_t>(n) : N - 1;
        }
    }

    const char* LevelName(Level level)
    {
        switch (level)
        {
        case Level::Sse2: return "sse2";
        case Level::Sse42: return "sse4.2";
        case Level::Avx2: return "avx2";
        case Level::Avx512: return "avx512";
        }
        return "?";
    }

    bool ParseRequest(std::string_view text, Request& out)
    {
        if (SameText(text, "auto") || text.empty()) out = Request{ true, Level::Avx512 };
        else if (SameText(text, "sse2")) out = Request{ false, Level::Sse2 };
        else if (SameText(text, "sse42") || SameText(text, "sse4.2")) out = Request{ false, Level::Sse42 };
        else if (SameText(text, "avx2")) out = Request{ false, Level::Avx2 };
        else if (SameText(text, "avx512")) out = Request{ false, Level::Avx512 };
        else return false;
        return true;
    }

    Level Supported(const cpu::Features& features, const char** refused)
    {
        Level best = Level::Sse2;
        const char* why = "";
        for (int l = 1; l < kLevelCount; ++l)
        {
            if (const char* missing = Missing(static_cast<Level>(l), features))
            {
                why = missing;
                break;
            }
            best = static_cast<Level>(l);
        }
        if (refused) *refused = why;
        return best;
    }

    Table TableFor(Level cap)
    {
        Table t;
        t.hash64             = cap >= Level::Avx512 ? &variants::Hash64Avx512 : cap >= Level::Avx2 ? &variants::Hash64Avx2 : &variants::Hash64Sse2;
        t.hash64Level        = cap >= Level::Avx512 ? Level::Avx512 : cap >= Level::Avx2 ? Level::Avx2 : Level::Sse2;
        t.crc32c             = cap >= Level::Sse42 ? &variants::Crc32cSse42 : &variants::Crc32cSse2;
        t.crc32cLevel        = cap >= Level::Sse42 ? Level::Sse42 : Level::Sse2;
        t.copyStream         = cap >= Level::Avx512 ? &variants::CopyStreamAvx512 : cap >= Level::Avx2 ? &variants::CopyStreamAvx2 : &variants::CopyStreamSse2;
        t.copyLevel          = cap >= Level::Avx512 ? Level::Avx512 : cap >= Level::Avx2 ? Level::Avx2 : Level::Sse2;
        t.cullFrustumIndices = cap >= Level::Avx512 ? &variants::CullFrustumIndicesAvx512
                             : cap >= Level::Avx2   ? &variants::CullFrustumIndicesAvx2
                                                    : &variants::CullFrustumIndicesSse2;
        t.cullFrustumMask    = cap >= Level::Avx512 ? &variants::CullFrustumMaskAvx512
                             : cap >= Level::Avx2   ? &variants::CullFrustumMaskAvx2
                                                    : &variants::CullFrustumMaskSse2;
        t.cullLevel          = cap >= Level::Avx512 ? Level::Avx512 : cap >= Level::Avx2 ? Level::Avx2 : Level::Sse2;
        return t;
    }

    const Choice& Select(const Request& request, const cpu::Features& features)
    {
        Choice c;
        c.request              = request;
        const char* refused    = "";
        c.supported            = Supported(features, &refused);
        c.chosen               = request.automatic ? c.supported : (request.cap < c.supported ? request.cap : c.supported);
        c.table                = TableFor(c.chosen);

        size_t at = 0;
        Append(c.line, at, "kernels: %s -> %s (", request.automatic ? "auto" : LevelName(request.cap), LevelName(c.chosen));
        if (request.automatic)
            Append(c.line, at, "the best this machine allows%s%s)", *refused ? "; refused " : "", refused);
        else if (request.cap > c.supported)
            Append(c.line, at, "the setting asks %s, the machine allows %s; refused %s)", LevelName(request.cap), LevelName(c.supported), refused);
        else if (request.cap < c.supported)
            Append(c.line, at, "forced by the setting; the machine allows %s)", LevelName(c.supported));
        else
            Append(c.line, at, "the setting; the machine allows it)");
        Append(c.line, at, ": hash64 xxh3 %s, crc32c %s, copy-stream %s (non-temporal from %u KiB), cull-frustum %s; cpu %s, %s:",
               LevelName(c.table.hash64Level), LevelName(c.table.crc32cLevel), LevelName(c.table.copyLevel),
               static_cast<unsigned>(kStreamMinimum >> 10), LevelName(c.table.cullLevel),
               features.brand[0] ? features.brand : "?", features.vendor[0] ? features.vendor : "?");
        cpu::EachFlag(features, [&](const char* name, bool on) {
            if (on) Append(c.line, at, " %s", name);
        });
        Append(c.line, at, ", xcr0 0x%llx", static_cast<unsigned long long>(features.xcr0));

        detail::g_active = c.table;
        g_choice         = c;
        return g_choice;
    }

    const Choice& Current()
    {
        return g_choice;
    }

    size_t CullFrustumIndicesScalar(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint32_t* outIndices)
    {
        return variants::CullFrustumIndicesScalar(nx, ny, nz, d, minX, minY, minZ, maxX, maxY, maxZ, count, outIndices);
    }

    void CullFrustumMaskScalar(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint8_t* outMask)
    {
        variants::CullFrustumMaskScalar(nx, ny, nz, d, minX, minY, minZ, maxX, maxY, maxZ, count, outMask);
    }
}
