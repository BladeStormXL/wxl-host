// Storage detection and the I/O plan (Storage.hpp).

#include "wxl/host/runtime/Storage.hpp"

#include <windows.h>

#include <winioctl.h>

#include <algorithm>
#include <format>
#include <vector>

namespace wxl::host::runtime
{
    namespace
    {
        std::string Narrow(const wchar_t* text)
        {
            const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
            std::string out(n > 0 ? static_cast<size_t>(n - 1) : 0, '\0');
            if (n > 1) WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
            return out;
        }

        const char* BusName(STORAGE_BUS_TYPE bus)
        {
            switch (bus)
            {
            case BusTypeScsi: return "SCSI";
            case BusTypeAtapi: return "ATAPI";
            case BusTypeAta: return "ATA";
            case BusType1394: return "1394";
            case BusTypeSsa: return "SSA";
            case BusTypeFibre: return "Fibre";
            case BusTypeUsb: return "USB";
            case BusTypeRAID: return "RAID";
            case BusTypeiScsi: return "iSCSI";
            case BusTypeSas: return "SAS";
            case BusTypeSata: return "SATA";
            case BusTypeSd: return "SD";
            case BusTypeMmc: return "MMC";
            case BusTypeVirtual: return "Virtual";
            case BusTypeFileBackedVirtual: return "FileBackedVirtual";
            case BusTypeSpaces: return "Spaces";
            case BusTypeNvme: return "NVMe";
            case BusTypeSCM: return "SCM";
            case BusTypeUfs: return "UFS";
            default: return "other";
            }
        }

        template <class Out>
        bool Query(HANDLE device, STORAGE_PROPERTY_ID id, Out& out, std::vector<uint8_t>* raw = nullptr)
        {
            STORAGE_PROPERTY_QUERY query{};
            query.PropertyId = id;
            query.QueryType  = PropertyStandardQuery;
            std::vector<uint8_t> buffer(1024);
            DWORD                returned = 0;
            if (!DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), buffer.data(),
                                 static_cast<DWORD>(buffer.size()), &returned, nullptr) ||
                returned < sizeof(Out))
                return false;
            std::memcpy(&out, buffer.data(), sizeof(Out));
            if (raw) *raw = std::move(buffer);
            return true;
        }

        /// One physical disk: its kind and what Windows said.
        struct Disk
        {
            StorageKind kind = StorageKind::Unknown;
            std::string bus, product;
            int         seekPenalty = -1;
            uint32_t    maxTransfer = 0;
        };

        Disk QueryDisk(HANDLE device)
        {
            Disk                       disk;
            STORAGE_ADAPTER_DESCRIPTOR adapter{};
            STORAGE_BUS_TYPE           bus = BusTypeUnknown;
            if (Query(device, StorageAdapterProperty, adapter))
            {
                bus              = static_cast<STORAGE_BUS_TYPE>(adapter.BusType);
                disk.maxTransfer = adapter.MaximumTransferLength;
            }
            STORAGE_DEVICE_DESCRIPTOR device_{};
            std::vector<uint8_t>      raw;
            if (Query(device, StorageDeviceProperty, device_, &raw))
            {
                if (bus == BusTypeUnknown) bus = device_.BusType;
                if (device_.ProductIdOffset && device_.ProductIdOffset < raw.size())
                {
                    std::string product(reinterpret_cast<const char*>(raw.data() + device_.ProductIdOffset));
                    while (!product.empty() && product.back() == ' ') product.pop_back();
                    disk.product = product;
                }
            }
            DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
            if (Query(device, StorageDeviceSeekPenaltyProperty, seek)) disk.seekPenalty = seek.IncursSeekPenalty ? 1 : 0;
            disk.bus = bus == BusTypeUnknown ? std::string() : BusName(bus);
            if (bus == BusTypeNvme) disk.kind = StorageKind::Nvme;
            else if (disk.seekPenalty == 1) disk.kind = StorageKind::Hdd;
            else if (disk.seekPenalty == 0) disk.kind = StorageKind::Ssd;
            return disk;
        }

        /// The slower of two kinds (a volume over several disks reads at the pace of its slowest).
        StorageKind Slower(StorageKind a, StorageKind b)
        {
            const auto rank = [](StorageKind k) {
                switch (k)
                {
                case StorageKind::Nvme: return 0;
                case StorageKind::Ssd: return 1;
                case StorageKind::Unknown: return 2;
                case StorageKind::Hdd: return 3;
                case StorageKind::Network: return 4;
                }
                return 2;
            };
            return rank(a) >= rank(b) ? a : b;
        }
    }

    const char* StorageKindName(StorageKind kind)
    {
        switch (kind)
        {
        case StorageKind::Nvme: return "NVMe SSD";
        case StorageKind::Ssd: return "SSD";
        case StorageKind::Hdd: return "HDD";
        case StorageKind::Network: return "network";
        default: return "unknown";
        }
    }

    Storage DetectStorage(const std::wstring& path)
    {
        Storage storage;
        wchar_t volumePath[MAX_PATH] = {};
        if (!GetVolumePathNameW(path.empty() ? L"." : path.c_str(), volumePath, MAX_PATH))
        {
            storage.how = std::format("GetVolumePathName failed (error {})", GetLastError());
            return storage;
        }
        storage.volume = Narrow(volumePath);
        const UINT type = GetDriveTypeW(volumePath);
        if (type == DRIVE_REMOTE)
        {
            storage.kind = StorageKind::Network;
            storage.how  = "GetDriveType: remote";
            return storage;
        }
        wchar_t volumeName[MAX_PATH] = {};
        std::wstring device;
        if (GetVolumeNameForVolumeMountPointW(volumePath, volumeName, MAX_PATH))
        {
            device = volumeName;
            if (!device.empty() && device.back() == L'\\') device.pop_back();  // the volume device, not its root folder
        }
        else
        {
            device = L"\\\\.\\" + std::wstring(volumePath, 2);  // "\\.\D:"
        }
        // No access right: enough for the storage queries (Microsoft documentation, IOCTL_STORAGE_QUERY_PROPERTY).
        HANDLE volume = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (volume == INVALID_HANDLE_VALUE)
        {
            storage.how = std::format("cannot open the volume (error {})", GetLastError());
            return storage;
        }
        std::vector<uint8_t> extents(sizeof(VOLUME_DISK_EXTENTS) + 31 * sizeof(DISK_EXTENT));
        DWORD                returned = 0;
        std::vector<DWORD>   disks;
        if (DeviceIoControl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, extents.data(), static_cast<DWORD>(extents.size()),
                            &returned, nullptr))
        {
            const auto* list = reinterpret_cast<const VOLUME_DISK_EXTENTS*>(extents.data());
            for (DWORD i = 0; i < list->NumberOfDiskExtents && i < 32; ++i)
                if (std::find(disks.begin(), disks.end(), list->Extents[i].DiskNumber) == disks.end()) disks.push_back(list->Extents[i].DiskNumber);
        }
        bool first = true;
        for (DWORD number : disks)
        {
            const std::wstring name   = L"\\\\.\\PhysicalDrive" + std::to_wstring(number);
            HANDLE             handle = CreateFileW(name.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (handle == INVALID_HANDLE_VALUE) continue;
            const Disk disk = QueryDisk(handle);
            CloseHandle(handle);
            ++storage.disks;
            storage.kind = first ? disk.kind : Slower(storage.kind, disk.kind);
            if (first || disk.kind == storage.kind)
            {
                storage.bus         = disk.bus;
                storage.product     = disk.product;
                storage.seekPenalty = disk.seekPenalty;
                storage.maxTransfer = disk.maxTransfer;
            }
            first = false;
        }
        if (storage.disks == 0)
        {
            // No extents (a virtual volume): ask the volume itself.
            const Disk disk     = QueryDisk(volume);
            storage.kind        = disk.kind;
            storage.bus         = disk.bus;
            storage.product     = disk.product;
            storage.seekPenalty = disk.seekPenalty;
            storage.maxTransfer = disk.maxTransfer;
            storage.how         = "storage queries on the volume";
        }
        else
        {
            storage.how = std::format("storage queries on {} physical disk{}", storage.disks, storage.disks > 1 ? "s" : "");
        }
        CloseHandle(volume);
        return storage;
    }

    IoPlan PlanIo(const Topology& topology, const Power& power, const Storage& storage, const IoOverrides& overrides)
    {
        // Measured on a 16-core desktop (NVMe, Windows Defender on access):
        // the first touch of a loose file costs about 0.5 ms (open 0.24, first read 0.16, close 0.14) and that cost
        // is waiting, not computing: 1 thread opens about 2 100 cold files a second, 8 threads 16 000, 16 threads
        // 35 000, 32 threads no more (20 000). The latency lane is therefore wide, and sized on the logical
        // processors (the waits land in the antivirus' threads and the disk, not in ours).
        const uint32_t logical = std::max(1u, topology.logical ? topology.logical : topology.pCores * topology.pThreads + topology.eCores);
        IoPlan         plan;
        const auto     clamp = [](uint32_t v, uint32_t lo, uint32_t hi) { return std::min(hi, std::max(lo, v)); };
        switch (storage.kind)
        {
        case StorageKind::Nvme:
            // NVMe: deep queues (NVM Express base specification: up to 64 Ki queues of 64 Ki commands).
            plan.latency = clamp(logical / 2, 4, 16);
            plan.bulk    = 4;
            plan.reason  = "NVMe: deep queues; latency lane = logical / 2 in [4, 16]";
            break;
        case StorageKind::Ssd:
        case StorageKind::Unknown:
        case StorageKind::Network:
            // SATA/AHCI: 32 commands in flight at most (Serial ATA NCQ, AHCI 1.3 section 1.2: 32 slots). An assumption for
            // an unknown or network drive: treated as a SATA SSD.
            plan.latency = clamp(logical / 4, 2, 8);
            plan.bulk    = 2;
            plan.reason  = storage.kind == StorageKind::Ssd ? "SSD (not NVMe): 32 commands in flight; latency lane = logical / 4 in [2, 8]"
                                                            : "drive kind not known: as a SATA SSD";
            break;
        case StorageKind::Hdd:
            // A seek costs milliseconds (DEVICE_SEEK_PENALTY_DESCRIPTOR): concurrent reads of different files make
            // the head jump between them. Two latency threads so that an open never waits for a whole large read,
            // one bulk thread. An assumption (no HDD measured).
            plan.latency = 2;
            plan.bulk    = 1;
            plan.reason  = "HDD (seek penalty): few readers";
            break;
        }
        // The arena (32 MiB) holds 8 reads of 4 MiB at once (the terminal's piece size): 4 bulk threads keep half of
        // it free for the latency lane's whole small files.
        if (power.onBattery || power.saver)
        {
            plan.latency = std::max(2u, plan.latency / 2);  // assumed: half on battery
            plan.bulk    = std::max(1u, plan.bulk / 2);
            plan.reason += "; on battery: halved";
        }
        plan.largeBytes = 1u << 20;  // assumed: a read of 1 MiB or more is bulk
        if (overrides.latency) plan.latency = overrides.latency;
        if (overrides.bulk) plan.bulk = overrides.bulk;
        if (overrides.largeBytes) plan.largeBytes = overrides.largeBytes;
        if (overrides.latency || overrides.bulk || overrides.largeBytes) plan.reason += "; forced";
        return plan;
    }
}
