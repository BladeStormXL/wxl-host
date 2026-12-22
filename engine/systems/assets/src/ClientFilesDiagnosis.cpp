// What a name the client did not find is (ClientFiles::Diagnose): the lookup replayed source by source as
// Wow.exe's own Storm made it, then the other forms of the name the chain or the disk holds. Feeds the journal of
// missing names (FilesGateway, Logs\wxl-host.missing.tsv) and wxl-host-files-check.

#include "Internal/ClientFilesState.hpp"

#include "wxl/host/assets/Path.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace wxl::host::assets {

    using internal::IndexEntry;
    using internal::LooseFolder;
    using internal::MpqArchive;
    using internal::client::ChainEntry;
    using internal::client::Found;
    using internal::client::OpenFile;
    using internal::client::Source;
    using internal::client::Probe;
    using internal::ClientNameOnDisk;

    namespace {

        bool EndsWith(std::string_view text, std::string_view tail) {
            return text.size() >= tail.size() && text.substr(text.size() - tail.size()) == tail;
        }

        bool AllDigits(std::string_view text) {
            return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
        }

        /// @p path (normalised) with empty and "." components dropped, ".." applied, and trailing dots and spaces
        /// of each component removed: what Windows makes of the name when it probes a patch folder.
        std::string Trimmed(std::string_view path) {
            std::vector<std::string_view> parts;
            for (size_t at = 0; at <= path.size();) {
                const size_t end = std::min(path.find('\\', at), path.size());
                const std::string_view whole = path.substr(at, end - at);
                std::string_view part = whole;
                while (!part.empty() && (part.back() == ' ' || part.back() == '.')) {
                    part.remove_suffix(1); // "." and "" end empty here, and are dropped
                }
                if (whole == "..") {
                    if (!parts.empty()) {
                        parts.pop_back();
                    }
                } else if (!part.empty()) {
                    parts.push_back(part);
                }
                at = end + 1;
            }
            std::string out;
            for (size_t i = 0; i < parts.size(); ++i) {
                out.append(i ? "\\" : "").append(parts[i]);
            }
            return out;
        }

        /// The file a companion name belongs to (normalised), or empty: "<t>_s.blp" -> "<t>.blp", "<m>0001-00.anim"
        /// -> "<m>.m2", "<m>00.skin" -> "<m>.m2", "<map>_32_48_tex0.adt" -> "<map>_32_48.adt", "<w>_012.wmo" ->
        /// "<w>.wmo"... The pairs are those the client 3.3.5 and the extensions build (CMapArea::LoadTerrainTexture
        /// 0x007D6980 "_s.blp", CM2Shared_BuildAnimFileName 0x00835A20 "%04d-%02d.anim") and the retail split files.
        std::string CompanionOf(std::string_view n) {
            for (std::string_view suffix : {"_s.blp", "_h.blp", "_n.blp", "_e.blp", "_spec.blp"}) {
                if (EndsWith(n, suffix)) {
                    return std::string(n.substr(0, n.size() - suffix.size())) + ".blp";
                }
            }
            if (EndsWith(n, ".anim") && n.size() > 5 + 7 && n[n.size() - 5 - 3] == '-' &&
                AllDigits(n.substr(n.size() - 5 - 7, 4)) && AllDigits(n.substr(n.size() - 5 - 2, 2))) {
                return std::string(n.substr(0, n.size() - 5 - 7)) + ".m2";
            }
            if (EndsWith(n, ".skin") && n.size() > 5 + 2 && AllDigits(n.substr(n.size() - 7, 2))) {
                std::string_view stem = n.substr(0, n.size() - 7);
                if (EndsWith(stem, "_lod")) {
                    stem.remove_suffix(4);
                }
                return std::string(stem) + ".m2";
            }
            for (std::string_view suffix : {".skel", ".phys", ".bone"}) {
                if (EndsWith(n, suffix)) {
                    std::string_view stem = n.substr(0, n.size() - suffix.size());
                    // "<m>_0001-00.bone" (retail): the model is before the sequence.
                    if (const size_t cut = stem.rfind('_'); suffix == ".bone" && cut != std::string_view::npos) {
                        stem = stem.substr(0, cut);
                    }
                    return std::string(stem) + ".m2";
                }
            }
            for (std::string_view suffix : {"_tex0.adt", "_tex1.adt", "_obj0.adt", "_obj1.adt", "_lod.adt"}) {
                if (EndsWith(n, suffix)) {
                    return std::string(n.substr(0, n.size() - suffix.size())) + ".adt";
                }
            }
            for (std::string_view suffix : {"_lgt.wdt", "_occ.wdt", "_fogs.wdt", "_mpv.wdt", "_tex.wdt", "_lod.wdt", ".wdl", "_lod.wdl"}) {
                if (EndsWith(n, suffix)) {
                    return std::string(n.substr(0, n.size() - suffix.size())) + ".wdt";
                }
            }
            if (EndsWith(n, ".wmo") && n.size() > 8 && n[n.size() - 8] == '_' && AllDigits(n.substr(n.size() - 7, 3))) {
                return std::string(n.substr(0, n.size() - 8)) + ".wmo";
            }
            if (EndsWith(n, ".wmo") && n.size() > 9 && n.substr(n.size() - 9, 4) == "_lod" && AllDigits(n.substr(n.size() - 5, 1))) {
                return std::string(n.substr(0, n.size() - 9)) + ".wmo";
            }
            return {};
        }

    } // namespace

    MissingDiagnosis ClientFiles::Diagnose(std::string_view name, uint32_t flags, bool variants) {
        State* state = m_state.get();
        MissingDiagnosis out;
        out.foundNow = state->FindFile(name, flags).kind != Found::Kind::None;

        // Storm, source by source (no merged index).
        std::vector<std::pair<std::shared_ptr<Source>, std::string>> sources;
        state->WithChain([&] {
            for (uint32_t i : state->order) {
                sources.emplace_back(state->entries[i].source, state->entries[i].requested);
            }
            return 0;
        });
        // The name as given, '/' read as '\': Storm's hash folds it (s_hashChars of System_MPQEncrypt::Hash 0x004266E0),
        // StormLib's does not; ConvertRelativePathName does the same before a folder's probe. Case is folded by both
        // hashes and by the file system. Nothing else is changed (no leading separator dropped, no ".." applied).
        std::string backslashed(name);
        std::replace(backslashed.begin(), backslashed.end(), '/', '\\');
        for (const auto& [source, requested] : sources) {
            if (source->folder) {
                if (Probe(source->disk + L"\\" + ClientNameOnDisk(backslashed)) == 1) {
                    out.stormFound = true;
                    out.stormSource = requested;
                    break;
                }
                continue;
            }
            const MpqArchive::Probe probe = source->archive->Find(source->prefix + backslashed);
            if (probe.found || probe.deleted) {
                out.stormFound = probe.found;
                out.stormDeleted = probe.deleted;
                out.stormSource = requested;
                break;
            }
        }

        if (!variants) {
            return out;
        }

        // Other forms of the name.
        const std::string n = NormalizePath(name);
        const auto has = [&](std::string_view path) { return !path.empty() && path != n && state->FindInChain(path).kind == Found::Kind::Chain; };
        const auto set = [&](std::string_view rule, std::string_view path, std::string_view kind) {
            out.variant = std::format("{}: {}", rule, path);
            out.variantKind = kind;
        };
        const size_t slash = n.find_last_of('\\');
        const std::string_view fileName = slash == std::string::npos ? std::string_view(n) : std::string_view(n).substr(slash + 1);
        const size_t dot = fileName.find_last_of('.');
        const std::string_view extension = dot == std::string_view::npos ? std::string_view() : fileName.substr(dot);
        const std::string stem = n.substr(0, n.size() - extension.size());

        if (const std::string t = Trimmed(n); has(t)) {
            set("trimmed", t, "form");
            return out;
        }
        for (std::string_view prefix : {"data\\", "data\\frfr\\", "frfr\\", "..\\data\\", ".\\"}) {
            if (n.starts_with(prefix) && has(std::string_view(n).substr(prefix.size()))) {
                set("prefix", std::string_view(n).substr(prefix.size()), "form");
                return out;
            }
        }
        if (const size_t at = n.find("\\data\\"); at != std::string::npos && has(std::string_view(n).substr(at + 6))) {
            set("prefix", std::string_view(n).substr(at + 6), "form");
            return out;
        }
        static constexpr std::pair<std::string_view, std::string_view> kSwaps[] = {
            {".mdx", ".m2"}, {".mdl", ".m2"}, {".m2", ".mdx"}, {".blp", ".tga"}, {".tga", ".blp"}, {".wav", ".ogg"},
            {".ogg", ".wav"}, {".mp3", ".ogg"}, {".wav", ".mp3"}, {".ogg", ".mp3"}, {".dbc", ".db2"}, {".db2", ".dbc"},
        };
        for (const auto& [from, to] : kSwaps) {
            if (extension == from && has(stem + std::string(to))) {
                set("extension", stem + std::string(to), "form");
                return out;
            }
        }
        if (const std::string owner = CompanionOf(n); !owner.empty() && state->FindInChain(owner).kind == Found::Kind::Chain) {
            set("companion of", owner, "companion");
            return out;
        }
        {
            std::lock_guard lock(state->namesLock);
            const uint64_t at = state->WithChain([&] { return state->rebuilds; });
            if (state->namesAt != at) {
                state->byFileName.clear();
                state->WithChain([&] {
                    state->index->ForEach([&](std::string_view path, const IndexEntry& entry) {
                        if (entry.IsDeleted()) {
                            return;
                        }
                        const size_t cut = path.find_last_of('\\');
                        state->byFileName.try_emplace(std::string(cut == std::string_view::npos ? path : path.substr(cut + 1)), std::string(path));
                    });
                    return 0;
                });
                state->namesAt = at;
            }
            if (const auto it = state->byFileName.find(std::string(fileName)); it != state->byFileName.end() && it->second != n) {
                set("same file name at", it->second, "elsewhere");
                return out;
            }
        }
        const std::string base = state->options.basePath.string() + (state->options.basePath.string().ends_with('\\') ? "" : "\\");
        for (const std::string& folder : {std::string(), state->options.dataPath, state->options.dataPath2}) {
            const std::wstring& root = state->options.basePath.native();
            const std::wstring wideBase = root + (root.ends_with(L'\\') ? L"" : L"\\");
            if (folder.empty() && !base.empty() && Probe(wideBase + ClientNameOnDisk(backslashed)) == 1) {
                set("disk", base + backslashed, "form");
                return out;
            }
            if (!folder.empty() && Probe(wideBase + ClientNameOnDisk(folder + backslashed)) == 1) {
                set("disk", base + folder + backslashed, "form");
                return out;
            }
        }
        return out;
    }

} // namespace wxl::host::assets
