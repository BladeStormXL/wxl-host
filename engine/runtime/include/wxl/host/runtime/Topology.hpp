// What the engine detects of the machine at start, and the thread plan it derives
// (wxl_docs: host/architecture/threading.md#what-is-detected-at-startup, host/architecture/threading.md#engine-threads,
// host/architecture/adaptive-spin.md). Nothing is tuned for one machine: every number comes from the detected
// topology and power state, and every derived value has a setting that forces it (0 = automatic).

#pragma once

#include "wxl/host/cpu/Features.hpp"
#include "wxl/host/transport/Wake.hpp"

#include <cstdint>
#include <string>

namespace wxl::host::runtime
{
    struct Topology
    {
        uint32_t    logical   = 0;  ///< logical processors (all groups)
        uint32_t    pCores    = 0;  ///< physical cores of the highest efficiency class (all when not hybrid)
        uint32_t    eCores    = 0;  ///< the other physical cores
        uint32_t    pThreads  = 1;  ///< logical processors per P core (1 or 2)
        uint32_t    l3Domains = 0;  ///< level-3 caches (one per CCD on a multi-CCD Ryzen)
        uint32_t    groups    = 1;  ///< processor groups
        bool        hybrid    = false;
        cpu::Features cpu;      ///< what the processor and the OS allow (wxl/host/cpu/Features.hpp)
    };

    /// GetLogicalProcessorInformationEx(RelationAll) (Microsoft documentation) and cpu::Detect().
    Topology DetectTopology();

    struct Power
    {
        bool onBattery = false;  ///< GetSystemPowerStatus: ACLineStatus == 0
        bool saver     = false;  ///< GetSystemPowerStatus: SystemStatusFlag == 1 (battery saver on)
    };
    Power DetectPower();

    /// The thread rule (wxl_docs: host/architecture/threading.md#the-rule). P, E, t as in Topology; R = client reserve.
    struct ThreadPlan
    {
        uint32_t reserve    = 0;  ///< R: P cores left to the client's main thread, the D3D9 driver and the system
        int32_t  spareCores = 0;  ///< P - R - 1: cores left once the client and the frame thread have theirs
        uint32_t requests   = 0;  ///< q: 1 when the request thread may spin (spareCores >= 4), else 0
        uint32_t workers    = 0;  ///< W = max(2, t * (P - R) - 1 - q)
        uint32_t background = 0;  ///< B = E cores on a hybrid (halved on battery), else 0
        // The I/O threads: Storage.hpp PlanIo, from the drive as well as the processor.
    };

    struct PlanOverrides
    {
        uint32_t workers = 0, background = 0, reserve = 0;  ///< 0 = automatic (settings WorkerThreads...)
    };

    /// Assumed constants (wxl_docs: host/architecture/design-decisions.md#default-constants-that-are-guessed):
    /// R = 2 when P >= 6 else 1; spin threshold 4 spare cores; at least 2 workers; B halved on battery.
    ThreadPlan PlanThreads(const Topology& topology, const Power& power, const PlanOverrides& overrides = {});

    /// The spin level (wxl_docs: host/architecture/adaptive-spin.md): full on mains with 4 spare cores and the
    /// client active; short with 1 to 3 spare cores or on battery; none with the battery saver, no spare core, or
    /// the client idle (no frame for 100 ms, background, loading).
    transport::SpinLevel ChooseSpinLevel(const ThreadPlan& plan, const Power& power, bool clientActive);
}
