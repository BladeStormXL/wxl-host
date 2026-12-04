// wxl-host-protocol-layout-<arch>: compiles the generated header and the section layout (their static_asserts are
// the check) and prints the architecture, the fingerprint and the layout, to compare the two outputs.

#include "wxl/host/capture/NativeM2.hpp"
#include "wxl/host/protocol/Protocol.gen.hpp"
#include "wxl/host/transport/Section.hpp"

#include <cstdio>

int main()
{
    static_assert(sizeof(void*) == 4 || sizeof(void*) == 8);
    static_assert(sizeof(wxl::host::capture::NativeM2ModelTintHeader) == 8);
    static_assert(sizeof(wxl::host::capture::NativeM2ModelTintRecord) == 32);
    static_assert(offsetof(wxl::host::capture::NativeM2ModelTintRecord, diffuse) == 8);
    static_assert(offsetof(wxl::host::capture::NativeM2ModelTintRecord, emissive) == 20);
    const auto layout = wxl::host::transport::PlanLayout();
    std::printf("protocol %u.%u schema 0x%016llX, %u message(s), %d-bit build; section layout %u: header %zu, slot %zu, "
                "arena at %u (%u MiB), committed %u bytes\n",
                wxl::host::protocol::kVersionMajor, wxl::host::protocol::kVersionMinor, static_cast<unsigned long long>(wxl::host::protocol::kSchemaHash),
                wxl::host::protocol::kMessageCount, static_cast<int>(sizeof(void*) * 8), wxl::host::transport::kLayoutVersion,
                sizeof(wxl::host::transport::SectionHeader), sizeof(wxl::host::transport::SyncSlot), layout.arenaOffset, layout.arenaBytes >> 20,
                layout.committedBytes);
    return 0;
}
