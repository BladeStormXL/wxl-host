// A minimal MPQ writer for the tests: format version 1, encrypted hash and block tables, a "(listfile)",
// and deletion markers. A file is stored uncompressed, or the two ways the game's archives store
// theirs: in sectors compressed one by one behind a table of where each sector starts, or as one unit
// compressed whole (zlib, the copy bundled with StormLib). Written from the public description of the format (wowdev
// wiki, page MPQ: header, hash table, block table, file data, encryption), so that the tests make their
// own archives and need no game data. It also writes what an edited archive could hold: a block that
// announces more bytes than it has, a sector table changed by the test, and name list lines of the
// test's choosing.

#pragma once

#include <zlib.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::assets::test {

    class TinyMpq {
        public:
        /// The bytes of a sector in the archives this class writes.
        static constexpr uint32_t kSectorBytes = 4096;

        void Add(std::string_view path, std::string_view content) {
            m_files.push_back({std::string(path), std::string(content), false});
        }

        /// A deletion marker: the archive says @p path no longer exists.
        void Delete(std::string_view path) {
            m_files.push_back({std::string(path), {}, true});
        }

        /// Leaves @p path out of the "(listfile)": the archive holds it under no known name.
        void AddUnlisted(std::string_view path, std::string_view content) {
            m_files.push_back({std::string(path), std::string(content), false, true});
        }

        /// A file whose block announces @p claimedSize bytes, compressed into the few of @p content.
        void AddClaiming(std::string_view path, std::string_view content, uint32_t claimedSize) {
            m_files.push_back({std::string(path), std::string(content), false, false, claimedSize});
        }

        /// What a test may change in a file stored in sectors: the table of where each sector starts
        /// (one entry per sector and one for the end, counted from the start of the file's data), and
        /// the sectors' bytes that follow it.
        struct StoredSectors {
            std::vector<uint32_t>& starts;
            std::vector<uint8_t>& bytes;
        };
        using SectorMutation = std::function<void(StoredSectors)>;

        /// A file cut in sectors of kSectorBytes, each compressed when that makes it smaller, the way
        /// the game's archives store their files. @p mutate changes what is written.
        void AddInSectors(std::string_view path, std::string_view content, SectorMutation mutate = {}) {
            File file{std::string(path), std::string(content), false};
            file.storage = Storage::Sectors;
            file.mutate = std::move(mutate);
            m_files.push_back(std::move(file));
        }

        /// A file stored as one unit, compressed whole.
        void AddOneUnit(std::string_view path, std::string_view content) {
            File file{std::string(path), std::string(content), false};
            file.storage = Storage::OneUnit;
            m_files.push_back(std::move(file));
        }

        /// One more line of the "(listfile)", before the names of the files.
        void AddListLine(std::string_view line) {
            m_listHead += line;
            m_listHead += "\r\n";
        }

        /// Makes the "(listfile)" announce @p claimedSize bytes.
        void ClaimListSize(uint32_t claimedSize) {
            m_listClaim = claimedSize;
        }

        /// The archive's tables before they are encrypted and written: a test may change any word.
        struct PlainTables {
            std::array<uint32_t, 8>& header; ///< signature, header size, archive size, version and
                                             ///< sector shift, hash table position, block table
                                             ///< position, hash entries, block entries
            std::vector<uint32_t>& hashes;   ///< four words per entry
            std::vector<uint32_t>& blocks;   ///< four words per entry: position, stored size, size, flags
        };
        using Mutation = void (*)(PlainTables tables, void* user);

        void Write(const std::filesystem::path& path, Mutation mutate = nullptr, void* user = nullptr) const {
            std::vector<File> files = m_files;
            std::string list = m_listHead;
            for (const File& file : files) {
                if (!file.unlisted) {
                    list += file.path + "\r\n";
                }
            }
            File listFile{"(listfile)", list, false, false, m_listClaim};
            files.push_back(listFile);

            uint32_t hashCount = 16;
            while (hashCount < files.size() * 2) {
                hashCount *= 2;
            }
            std::vector<uint8_t> body;
            std::vector<std::array<uint32_t, 4>> blocks;
            for (const File& file : files) {
                const uint32_t offset = 32 + static_cast<uint32_t>(body.size());
                const std::vector<uint8_t> stored = Stored(file);
                body.insert(body.end(), stored.begin(), stored.end());
                const uint32_t size = static_cast<uint32_t>(file.content.size());
                blocks.push_back({offset, static_cast<uint32_t>(stored.size()), file.claimedSize != 0 ? file.claimedSize : size,
                                  Flags(file)});
            }
            std::vector<std::array<uint32_t, 4>> hashes(hashCount, {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu});
            for (uint32_t i = 0; i < files.size(); ++i) {
                uint32_t slot = Hash(files[i].path, 0) & (hashCount - 1);
                while (hashes[slot][3] != 0xFFFFFFFFu) {
                    slot = (slot + 1) & (hashCount - 1);
                }
                // hash A, hash B, locale 0 and platform 0, block index
                hashes[slot] = {Hash(files[i].path, 1), Hash(files[i].path, 2), 0u, i};
            }
            const uint32_t hashPos = 32 + static_cast<uint32_t>(body.size());
            const uint32_t blockPos = hashPos + hashCount * 16;
            const uint32_t archiveSize = blockPos + static_cast<uint32_t>(blocks.size()) * 16;

            std::vector<uint32_t> hashWords;
            for (const auto& entry : hashes) {
                hashWords.insert(hashWords.end(), entry.begin(), entry.end());
            }
            std::vector<uint32_t> blockWords;
            for (const auto& entry : blocks) {
                blockWords.insert(blockWords.end(), entry.begin(), entry.end());
            }
            std::array<uint32_t, 8> header = {0x1A51504Du, 32u, archiveSize, (kSectorShift << 16) | 0u, hashPos, blockPos,
                                              hashCount, static_cast<uint32_t>(blocks.size())};
            if (mutate != nullptr) {
                mutate({header, hashWords, blockWords}, user);
            }
            Encrypt(hashWords, Hash("(hash table)", 3));
            Encrypt(blockWords, Hash("(block table)", 3));

            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(header.data()), sizeof(header));
            out.write(reinterpret_cast<const char*>(body.data()), static_cast<std::streamsize>(body.size()));
            out.write(reinterpret_cast<const char*>(hashWords.data()), static_cast<std::streamsize>(hashWords.size() * 4));
            out.write(reinterpret_cast<const char*>(blockWords.data()), static_cast<std::streamsize>(blockWords.size() * 4));
        }

        private:
        static constexpr uint32_t kExists = 0x80000000u;
        static constexpr uint32_t kDeleteMarker = 0x02000000u;
        static constexpr uint32_t kOneUnit = 0x01000000u;
        static constexpr uint32_t kCompressed = 0x00000200u;
        static constexpr uint32_t kSectorShift = 3; // a sector is 512 bytes shifted by this: kSectorBytes
        static constexpr uint8_t kZlib = 0x02;      // the first byte of a compressed sector: how it was compressed

        enum class Storage {
            Plain,   ///< the content as it is
            Sectors, ///< a sector table, then each sector compressed when smaller
            OneUnit, ///< the content compressed whole when smaller
        };

        struct File {
            std::string path;
            std::string content;
            bool deleted = false;
            bool unlisted = false;
            uint32_t claimedSize = 0; ///< not 0: the size the block announces, with the compressed flag
            Storage storage = Storage::Plain;
            SectorMutation mutate;
        };

        static uint32_t Flags(const File& file) {
            const bool compressed = file.claimedSize != 0 || file.storage != Storage::Plain;
            return kExists | (file.deleted ? kDeleteMarker : 0u) | (compressed ? kCompressed : 0u) |
                   (file.storage == Storage::OneUnit ? kOneUnit : 0u);
        }

        /// @p plain behind the byte that says zlib compressed it, or @p plain itself when that is not
        /// smaller: a reader tells the two apart by the stored size alone.
        static std::vector<uint8_t> Compressed(std::string_view plain) {
            uLongf written = compressBound(static_cast<uLong>(plain.size()));
            std::vector<uint8_t> out(1 + written);
            out[0] = kZlib;
            const int status = compress2(out.data() + 1, &written, reinterpret_cast<const Bytef*>(plain.data()),
                                         static_cast<uLong>(plain.size()), 6);
            if (status != Z_OK || 1 + written >= plain.size()) {
                return std::vector<uint8_t>(plain.begin(), plain.end());
            }
            out.resize(1 + written);
            return out;
        }

        static std::vector<uint8_t> InSectors(const File& file) {
            const std::string_view content = file.content;
            const uint32_t sectorCount = static_cast<uint32_t>((content.size() + kSectorBytes - 1) / kSectorBytes);
            std::vector<uint32_t> starts;
            std::vector<uint8_t> bytes;
            const uint32_t tableBytes = (sectorCount + 1) * 4;
            for (uint32_t sector = 0; sector < sectorCount; ++sector) {
                starts.push_back(tableBytes + static_cast<uint32_t>(bytes.size()));
                const std::vector<uint8_t> stored = Compressed(content.substr(size_t{sector} * kSectorBytes, kSectorBytes));
                bytes.insert(bytes.end(), stored.begin(), stored.end());
            }
            starts.push_back(tableBytes + static_cast<uint32_t>(bytes.size()));
            if (file.mutate) {
                file.mutate({starts, bytes});
            }
            std::vector<uint8_t> out(starts.size() * 4);
            std::memcpy(out.data(), starts.data(), out.size());
            out.insert(out.end(), bytes.begin(), bytes.end());
            return out;
        }

        /// The bytes of @p file as the archive holds them.
        static std::vector<uint8_t> Stored(const File& file) {
            switch (file.storage) {
                case Storage::Sectors:
                    return InSectors(file);
                case Storage::OneUnit:
                    return Compressed(file.content);
                default:
                    return std::vector<uint8_t>(file.content.begin(), file.content.end());
            }
        }

        static const std::array<uint32_t, 0x500>& CryptTable() {
            static const std::array<uint32_t, 0x500> table = [] {
                std::array<uint32_t, 0x500> t{};
                uint32_t seed = 0x00100001u;
                for (uint32_t i = 0; i < 256; ++i) {
                    for (uint32_t j = 0, index = i; j < 5; ++j, index += 256) {
                        seed = (seed * 125 + 3) % 0x2AAAAB;
                        const uint32_t high = (seed & 0xFFFF) << 16;
                        seed = (seed * 125 + 3) % 0x2AAAAB;
                        t[index] = high | (seed & 0xFFFF);
                    }
                }
                return t;
            }();
            return table;
        }

        static uint32_t Hash(std::string_view name, uint32_t kind) {
            uint32_t seed1 = 0x7FED7FEDu;
            uint32_t seed2 = 0xEEEEEEEEu;
            for (char raw : name) {
                uint32_t c = static_cast<uint8_t>(raw);
                if (c >= 'a' && c <= 'z') {
                    c -= 'a' - 'A';
                } else if (c == '/') {
                    c = '\\';
                }
                seed1 = CryptTable()[(kind << 8) + c] ^ (seed1 + seed2);
                seed2 = c + seed1 + seed2 + (seed2 << 5) + 3;
            }
            return seed1;
        }

        static void Encrypt(std::vector<uint32_t>& words, uint32_t key) {
            uint32_t seed = 0xEEEEEEEEu;
            for (uint32_t& word : words) {
                seed += CryptTable()[0x400 + (key & 0xFF)];
                const uint32_t plain = word;
                word = plain ^ (key + seed);
                key = ((~key << 0x15) + 0x11111111u) | (key >> 0x0B);
                seed = plain + seed + (seed << 5) + 3;
            }
        }

        std::vector<File> m_files;
        std::string m_listHead;
        uint32_t m_listClaim = 0;
    };

} // namespace wxl::host::assets::test
