// What the processor and the operating system let the code use: cpuid leaves 0, 1, 7 (subleaves 0 and 1),
// 0x80000001 and the brand string, and XCR0 read by xgetbv. Header-only and without dependency: the terminal (x86)
// and the engine (x64) both include it.
//
// A vector extension is usable only when the processor has it AND the OS saves its registers on a context switch:
// cpuid alone is never enough for AVX, AVX2 or AVX-512 (Intel SDM vol. 1, 14.3 "Detection of Intel AVX instructions"
// and 15.2 "Detection of AVX-512 foundation instructions": OSXSAVE, then XCR0 bits 1-2 for YMM, 5-7 for the opmask
// and ZMM state). Bits: Intel SDM vol. 2A, CPUID (table 3-8, 3-10), AMD APM vol. 3, appendix E.
//
// Do not include this header in a kernel's translation unit compiled with its own /arch (kernels/src/*Avx2.cpp...):
// its inline functions would be compiled with that /arch, and the linker may keep that copy for every caller (ODR).

#pragma once

#include <cstdint>
#include <cstring>

#if defined(_M_IX86) || defined(_M_X64)
#include <immintrin.h>
#include <intrin.h>
#define WXL_HOST_CPU_X86 1
#else
#define WXL_HOST_CPU_X86 0
#endif

namespace wxl::host::cpu
{
    struct Features
    {
        // Leaf 1, EDX and ECX.
        bool sse2 = false, sse3 = false, ssse3 = false, sse41 = false, sse42 = false;
        bool popcnt = false, cx16 = false, pclmul = false, aes = false, movbe = false, f16c = false, fma = false;
        bool xsave = false, osxsave = false;
        bool avxCpu = false;  ///< leaf 1 ECX bit 28: the processor has AVX (not yet usable, see avx)
        // Leaf 7, subleaf 0.
        bool bmi1 = false, bmi2 = false, avx2Cpu = false, erms = false, fsrm = false, sha = false, adx = false;
        bool avx512fCpu = false, avx512dqCpu = false, avx512cdCpu = false, avx512bwCpu = false, avx512vlCpu = false;
        bool avx512vbmiCpu = false, vaes = false, vpclmul = false;
        // Leaf 7, subleaf 1.
        bool avxVnni = false;
        // Leaf 0x80000001.
        bool lzcnt = false, prefetchw = false;

        // XCR0 (xgetbv 0), when OSXSAVE.
        uint64_t xcr0  = 0;
        bool     ymmOs = false;  ///< XCR0 bits 1 and 2: the OS saves XMM and YMM
        bool     zmmOs = false;  ///< XCR0 bits 1, 2, 5, 6, 7: the OS saves XMM, YMM, the opmask and all of ZMM

        // Usable: the processor's bit and the OS' state.
        bool avx = false, avx2 = false;
        bool avx512f = false, avx512dq = false, avx512cd = false, avx512bw = false, avx512vl = false, avx512vbmi = false;
        bool crc32 = false;  ///< the CRC32 instruction (CRC-32C): part of SSE4.2

        char     vendor[13] = {};
        char     brand[49]  = {};  ///< leaves 0x80000002-4, spaces trimmed
        uint32_t family = 0, model = 0, stepping = 0;
    };

    /// Reads the processor once per call (cpuid is slow under a hypervisor: call it at start and keep the result).
#if WXL_HOST_CPU_X86
    /// XCR0, the register states the OS saves. Call only when cpuid says OSXSAVE. MSVC's _xgetbv compiles at any
    /// /arch; clang's needs the xsave feature on the caller, so clang and GCC read it with the instruction itself.
    inline uint64_t ReadXcr0()
    {
#if defined(__GNUC__) || defined(__clang__)
        uint32_t low = 0, high = 0;
        __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0u));
        return (static_cast<uint64_t>(high) << 32) | low;
#else
        return _xgetbv(0);
#endif
    }
#endif

    inline Features Detect()
    {
        Features f;
#if WXL_HOST_CPU_X86
        int r[4] = {};
        __cpuid(r, 0);
        const unsigned maxLeaf = static_cast<unsigned>(r[0]);
        std::memcpy(f.vendor + 0, &r[1], 4);  // EBX, EDX, ECX: "GenuineIntel", "AuthenticAMD"
        std::memcpy(f.vendor + 4, &r[3], 4);
        std::memcpy(f.vendor + 8, &r[2], 4);
        const auto bit = [](int reg, int n) { return ((static_cast<unsigned>(reg) >> n) & 1u) != 0; };

        if (maxLeaf >= 1)
        {
            __cpuid(r, 1);
            const unsigned eax   = static_cast<unsigned>(r[0]);
            const unsigned base  = (eax >> 8) & 0xF;
            f.family             = base == 0xF ? base + ((eax >> 20) & 0xFF) : base;
            f.model              = (base == 0x6 || base == 0xF) ? (((eax >> 16) & 0xF) << 4) | ((eax >> 4) & 0xF) : (eax >> 4) & 0xF;
            f.stepping           = eax & 0xF;
            f.sse2               = bit(r[3], 26);
            f.sse3               = bit(r[2], 0);
            f.pclmul             = bit(r[2], 1);
            f.ssse3              = bit(r[2], 9);
            f.fma                = bit(r[2], 12);
            f.cx16               = bit(r[2], 13);
            f.sse41              = bit(r[2], 19);
            f.sse42              = bit(r[2], 20);
            f.movbe              = bit(r[2], 22);
            f.popcnt             = bit(r[2], 23);
            f.aes                = bit(r[2], 25);
            f.xsave              = bit(r[2], 26);
            f.osxsave            = bit(r[2], 27);
            f.avxCpu             = bit(r[2], 28);
            f.f16c               = bit(r[2], 29);
        }
        if (maxLeaf >= 7)
        {
            __cpuidex(r, 7, 0);
            const unsigned maxSub = static_cast<unsigned>(r[0]);
            f.bmi1                = bit(r[1], 3);
            f.avx2Cpu             = bit(r[1], 5);
            f.bmi2                = bit(r[1], 8);
            f.erms                = bit(r[1], 9);
            f.avx512fCpu          = bit(r[1], 16);
            f.avx512dqCpu         = bit(r[1], 17);
            f.adx                 = bit(r[1], 19);
            f.avx512cdCpu         = bit(r[1], 28);
            f.sha                 = bit(r[1], 29);
            f.avx512bwCpu         = bit(r[1], 30);
            f.avx512vlCpu         = bit(r[1], 31);
            f.avx512vbmiCpu       = bit(r[2], 1);
            f.vaes                = bit(r[2], 9);
            f.vpclmul             = bit(r[2], 10);
            f.fsrm                = bit(r[3], 4);
            if (maxSub >= 1)
            {
                __cpuidex(r, 7, 1);
                f.avxVnni = bit(r[0], 4);
            }
        }
        __cpuid(r, static_cast<int>(0x80000000u));
        const unsigned maxExt = static_cast<unsigned>(r[0]);
        if (maxExt >= 0x80000001u)
        {
            __cpuid(r, static_cast<int>(0x80000001u));
            f.lzcnt     = bit(r[2], 5);  // ABM on AMD, LZCNT on Intel
            f.prefetchw = bit(r[2], 8);
        }
        if (maxExt >= 0x80000004u)
        {
            char brand[49] = {};
            for (int i = 0; i < 3; ++i)
            {
                __cpuid(r, static_cast<int>(0x80000002u) + i);
                std::memcpy(brand + 16 * i, r, 16);
            }
            const char* first = brand;
            while (*first == ' ') ++first;
            size_t length = std::strlen(first);
            while (length && first[length - 1] == ' ') --length;
            std::memcpy(f.brand, first, length);
            f.brand[length] = 0;
        }

        if (f.osxsave) f.xcr0 = ReadXcr0();
        f.ymmOs = (f.xcr0 & 0x6) == 0x6;
        f.zmmOs = (f.xcr0 & 0xE6) == 0xE6;

        f.avx        = f.avxCpu && f.ymmOs;
        f.avx2       = f.avx && f.avx2Cpu;
        f.avx512f    = f.avx512fCpu && f.zmmOs;
        f.avx512dq   = f.avx512f && f.avx512dqCpu;
        f.avx512cd   = f.avx512f && f.avx512cdCpu;
        f.avx512bw   = f.avx512f && f.avx512bwCpu;
        f.avx512vl   = f.avx512f && f.avx512vlCpu;
        f.avx512vbmi = f.avx512f && f.avx512vbmiCpu;
        f.crc32      = f.sse42;
#endif
        return f;
    }

    /// The floor the engine x64 asks for at start (wxl_docs: host/architecture/instruction-sets.md#baseline-and-floor): SSE4.2, POPCNT and CMPXCHG16B.
    inline bool MeetsEngineFloor(const Features& f)
    {
        return f.sse42 && f.popcnt && f.cx16;
    }

    /// The usable features, by name, for a log line: Each(f, [](const char* name, bool on) {...}).
    template <class F>
    void EachFlag(const Features& f, F&& visit)
    {
        visit("sse4.2", f.sse42);
        visit("popcnt", f.popcnt);
        visit("cx16", f.cx16);
        visit("crc32", f.crc32);
        visit("pclmul", f.pclmul);
        visit("avx", f.avx);
        visit("avx2", f.avx2);
        visit("fma", f.fma);
        visit("bmi1", f.bmi1);
        visit("bmi2", f.bmi2);
        visit("lzcnt", f.lzcnt);
        visit("movbe", f.movbe);
        visit("erms", f.erms);
        visit("fsrm", f.fsrm);
        visit("avx512f", f.avx512f);
        visit("avx512dq", f.avx512dq);
        visit("avx512cd", f.avx512cd);
        visit("avx512bw", f.avx512bw);
        visit("avx512vl", f.avx512vl);
        visit("avx512vbmi", f.avx512vbmi);
        visit("vaes", f.vaes);
        visit("sha", f.sha);
    }
}
