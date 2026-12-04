// Fixed-size types shared by the terminal (x86, C++20) and the engine (x64, C++23).
// Nothing here may change size between architectures: no pointer, size_t or bool.

#pragma once

#include <cstdint>

namespace wxl::host::protocol
{
    /// Generational handle: 20 bits of index, 12 bits of generation (wxl_docs: host/architecture/design-patterns.md#handles-instead-of-pointers).
    /// 0 is the null handle.
    struct Handle
    {
        uint32_t value;
    };
    static_assert(sizeof(Handle) == 4 && alignof(Handle) == 4);

    inline constexpr uint32_t kHandleIndexBits      = 20;
    inline constexpr uint32_t kHandleGenerationBits = 12;
    static_assert(kHandleIndexBits + kHandleGenerationBits == 32);

    // What the generator assumes of MSVC, on both architectures.
    static_assert(alignof(uint64_t) == 8, "MSVC aligns uint64_t on 8 in a struct, on x86 as on x64");
    static_assert(alignof(double) == 8);
    static_assert(sizeof(float) == 4 && sizeof(double) == 8);
}
