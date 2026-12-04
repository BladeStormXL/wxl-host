// The storage under the game folder and the I/O plan derived from it (wxl_docs: host/architecture/file-io.md#the-rule).
// Nothing is tuned for one machine: the kind of drive comes from Windows, the thread counts from the drive, the
// topology and the power state; every derived value can be forced (0 = automatic) and the log says why.

#pragma once

#include "wxl/host/runtime/Topology.hpp"

#include <cstdint>
#include <string>

namespace wxl::host::runtime
{
    enum class StorageKind : uint8_t
    {
        Unknown,   ///< no answer from Windows (a virtual disk, a driver that does not say)
        Nvme,      ///< STORAGE_BUS_TYPE BusTypeNvme
        Ssd,       ///< no seek penalty on another bus (SATA, SAS, USB, RAID of SSDs)
        Hdd,       ///< DEVICE_SEEK_PENALTY_DESCRIPTOR.IncursSeekPenalty
        Network,   ///< GetDriveType DRIVE_REMOTE
    };

    const char* StorageKindName(StorageKind kind);

    struct Storage
    {
        StorageKind kind            = StorageKind::Unknown;
        std::string volume;            ///< "D:\"
        std::string bus;               ///< the bus Windows reports ("NVMe", "SATA"...), empty when unknown
        std::string product;           ///< STORAGE_DEVICE_DESCRIPTOR product id
        int         seekPenalty     = -1;  ///< 1 yes, 0 no, -1 unknown
        uint32_t    disks           = 0;   ///< physical disks under the volume
        uint32_t    maxTransfer     = 0;   ///< STORAGE_ADAPTER_DESCRIPTOR.MaximumTransferLength (bytes)
        std::string how;               ///< what answered, for the log
    };

    /// GetVolumePathName, GetDriveType, then IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS on the volume and
    /// IOCTL_STORAGE_QUERY_PROPERTY (StorageAdapterProperty, StorageDeviceProperty, StorageDeviceSeekPenaltyProperty) on
    /// each physical disk, opened with no access right (see the Microsoft documentation of IOCTL_STORAGE_QUERY_PROPERTY,
    /// STORAGE_BUS_TYPE, DEVICE_SEEK_PENALTY_DESCRIPTOR; no administrator right needed for these queries). A volume on
    /// several disks takes the slowest kind.
    Storage DetectStorage(const std::wstring& path);

    /// The file service's threads. Two lanes:
    ///   latency: what a client thread waits for at once: opens, headers, small reads, whole small files;
    ///   bulk:    large reads (textures, models, tables read in 4 MiB pieces).
    /// A bulk thread takes latency work when its own lane is empty; a latency thread never takes bulk work, so a
    /// small request never waits behind a large read.
    struct IoPlan
    {
        uint32_t    latency     = 1;
        uint32_t    bulk        = 1;
        uint32_t    largeBytes  = 0;  ///< a read of at least this goes to the bulk lane
        std::string reason;           ///< for the log
    };

    struct IoOverrides
    {
        uint32_t latency = 0, bulk = 0, largeBytes = 0;  ///< 0 = automatic
    };

    IoPlan PlanIo(const Topology& topology, const Power& power, const Storage& storage, const IoOverrides& overrides = {});
}
