// The Win32 error codes the file calls answer with, shared by the start of the service (FilesGateway.cpp) and the call
// handlers (FilesCalls.cpp): a private part of the file service.

#pragma once

#include "wxl/host/assets/Core.hpp"

#include <cstdint>

namespace wxl::host::gateway::filecalls
{
    inline constexpr uint32_t kNotReady = 21;  ///< ERROR_NOT_READY: a file call before FilesStart
    inline constexpr uint32_t kBadCall  = 87;  ///< ERROR_INVALID_PARAMETER: a request shorter than it says
    inline constexpr uint32_t kNoMemory = 8;   ///< ERROR_NOT_ENOUGH_MEMORY: no arena lease within its wait

    /// The error a failed asset call answers with: its own code when it lies in 1..0xFFFF, else ERROR_GEN_FAILURE.
    inline uint32_t ErrorOf(const assets::core::Error& error)
    {
        return error.code > 0 && error.code < 0x10000 ? static_cast<uint32_t>(error.code) : 31; // ERROR_GEN_FAILURE
    }
}
