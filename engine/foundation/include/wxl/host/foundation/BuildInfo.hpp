// What the binary knows of itself: name, version, protocol. Written in the first line of the log.

#pragma once

#include <cstdint>
#include <string_view>

namespace wxl::host::foundation
{
    struct BuildInfo
    {
        std::string_view name;
        std::string_view version;
        uint32_t         protocolMajor;
        uint32_t         protocolMinor;
        uint64_t         schemaHash;
    };

    const BuildInfo& Build();
}
