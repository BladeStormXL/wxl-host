// What the binary knows of itself.

#include "wxl/host/foundation/BuildInfo.hpp"

#include "wxl/host/protocol/Protocol.gen.hpp"

namespace wxl::host::foundation
{
    const BuildInfo& Build()
    {
        static constexpr BuildInfo kBuild{
            .name          = "wxl-host64",
            .version       = "0.1.0",
            .protocolMajor = protocol::kVersionMajor,
            .protocolMinor = protocol::kVersionMinor,
            .schemaHash    = protocol::kSchemaHash,
        };
        return kBuild;
    }
}
