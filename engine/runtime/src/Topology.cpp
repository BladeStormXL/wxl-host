// Topology detection and the thread plan (Topology.hpp).

#include "wxl/host/runtime/Topology.hpp"

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <vector>

namespace wxl::host::runtime
{
    Topology DetectTopology()
    {
        Topology t;
        t.cpu = cpu::Detect();

        DWORD length = 0;
        GetLogicalProcessorInformationEx(RelationAll, nullptr, &length);
        std::vector<uint8_t> buffer(length);
        if (!GetLogicalProcessorInformationEx(RelationAll, reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data()), &length))
        {
            SYSTEM_INFO info;
            GetSystemInfo(&info);
            t.logical = t.pCores = info.dwNumberOfProcessors;
            return t;
        }

        struct Core
        {
            uint32_t efficiency, threads;
        };
        std::vector<Core> cores;
        for (size_t at = 0; at < length;)
        {
            const auto* r = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + at);
            switch (r->Relationship)
            {
            case RelationProcessorCore:
            {
                uint32_t threads = 0;
                for (WORD g = 0; g < r->Processor.GroupCount; ++g)
                    threads += static_cast<uint32_t>(__popcnt64(r->Processor.GroupMask[g].Mask));
                cores.push_back({ r->Processor.EfficiencyClass, threads });
                t.logical += threads;
                break;
            }
            case RelationCache:
                if (r->Cache.Level == 3) ++t.l3Domains;
                break;
            case RelationGroup:
                t.groups = r->Group.ActiveGroupCount;
                break;
            default: break;
            }
            at += r->Size;
        }

        uint32_t best = 0;
        for (const Core& c : cores) best = std::max(best, c.efficiency);
        for (const Core& c : cores)
        {
            if (c.efficiency == best)
            {
                ++t.pCores;
                t.pThreads = std::max(t.pThreads, c.threads);
            }
            else
            {
                ++t.eCores;
            }
        }
        t.hybrid   = t.eCores > 0;
        t.pThreads = std::min<uint32_t>(t.pThreads, 2);
        if (t.pCores == 0) t.pCores = 1;
        return t;
    }

    Power DetectPower()
    {
        Power               p;
        SYSTEM_POWER_STATUS status{};
        if (GetSystemPowerStatus(&status))
        {
            p.onBattery = status.ACLineStatus == 0;
            p.saver     = status.SystemStatusFlag == 1;
        }
        return p;
    }

    ThreadPlan PlanThreads(const Topology& topology, const Power& power, const PlanOverrides& overrides)
    {
        ThreadPlan    plan;
        const int32_t p = static_cast<int32_t>(topology.pCores);
        const int32_t t = static_cast<int32_t>(topology.pThreads);
        plan.reserve    = overrides.reserve ? overrides.reserve : (p >= 6 ? 2u : 1u);
        plan.spareCores = p - static_cast<int32_t>(plan.reserve) - 1;
        plan.requests   = plan.spareCores >= 4 ? 1u : 0u;
        const int32_t w = t * (p - static_cast<int32_t>(plan.reserve)) - 1 - static_cast<int32_t>(plan.requests);
        plan.workers    = overrides.workers ? overrides.workers : static_cast<uint32_t>(std::max(2, w));
        uint32_t b      = topology.hybrid ? topology.eCores : 0;
        if (power.onBattery) b /= 2;
        plan.background = overrides.background ? overrides.background : b;
        return plan;
    }

    transport::SpinLevel ChooseSpinLevel(const ThreadPlan& plan, const Power& power, bool clientActive)
    {
        using transport::SpinLevel;
        if (power.saver || plan.spareCores <= 0 || !clientActive) return SpinLevel::None;
        if (power.onBattery || plan.spareCores < 4) return SpinLevel::Short;
        return SpinLevel::Full;
    }
}
