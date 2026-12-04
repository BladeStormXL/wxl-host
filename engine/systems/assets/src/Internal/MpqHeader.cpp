// The archive header check (MpqHeader.hpp).

#include "Internal/MpqHeader.hpp"

#include <cstring>
#include <format>
#include <string_view>

namespace wxl::host::assets::internal {

    namespace {

        constexpr uint32_t kSignature = 0x1A51504D; // "MPQ\x1A" read as a little-endian 32-bit value
        constexpr uint64_t kTableEntryBytes = 16;

        // Format versions 1 and 2 (numbered 0 and 1 in the header), the ones of the 3.3.5a data, store
        // both tables whole: a table cannot be larger than its file.
        constexpr uint16_t kLastWholeTableVersion = 1;

        struct Header {
            uint32_t signature;
            uint32_t headerSize;
            uint32_t archiveSize;
            uint16_t formatVersion;
            uint16_t sectorSizeShift;
            uint32_t hashTablePosition;
            uint32_t blockTablePosition;
            uint32_t hashTableEntries;
            uint32_t blockTableEntries;
        };
        static_assert(sizeof(Header) == kMpqHeaderBytes);

        // Later versions may compress their tables, so the file's size says nothing of the entry count:
        // they are held against @p maxCompressedEntries (MountLimits::maxCompressedTableEntries).
        core::Result<void> CheckTable(std::string_view which, uint64_t entries, const Header& header, uint64_t fileSize,
                                      uint64_t maxCompressedEntries) {
            if (header.formatVersion <= kLastWholeTableVersion) {
                if (entries * kTableEntryBytes > fileSize) {
                    return core::Error{std::format("its header announces a {} table of {} entries, more than its {} bytes can hold",
                                                   which, entries, fileSize)};
                }
            } else if (entries > maxCompressedEntries) {
                return core::Error{std::format("its header announces a {} table of {} entries, above the limit of {}", which,
                                               entries, maxCompressedEntries)};
            }
            return {};
        }

    } // namespace

    core::Result<void> CheckMpqHeader(std::span<const std::byte> start, uint64_t fileSize, uint32_t maxCompressedTableEntries) {
        Header header;
        if (start.size() < sizeof header) {
            return core::Error{std::format("{} bytes, shorter than an archive header", fileSize)};
        }
        std::memcpy(&header, start.data(), sizeof header);
        if (header.signature != kSignature) {
            return core::Error{"no archive header at the start of the file"};
        }
        if (core::Result<void> hash = CheckTable("hash", header.hashTableEntries, header, fileSize, maxCompressedTableEntries);
            !hash) {
            return hash;
        }
        return CheckTable("block", header.blockTableEntries, header, fileSize, maxCompressedTableEntries);
    }

} // namespace wxl::host::assets::internal
