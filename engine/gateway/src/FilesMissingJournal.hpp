// The journal of the names the client did not find (FilesGateway::MissingJournal):
// Logs\wxl-host.missing.tsv, each name with its count, its callers and what it is. A private part of
// FilesGateway.cpp and FilesCalls.cpp.

#pragma once

#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/foundation/AtomicFile.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/gateway/FilesGateway.hpp"
#include "wxl/host/protocol/Protocol.gen.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::gateway
{
    /// The journal of the names the client did not find: every name the terminal posts (FileMissing) kept once
    /// per name, entry, flags and archive, with its count and callers; the periodic thread says what each is
    /// (ClientFiles::Diagnose) and writes the whole journal again when it changed (a few thousand lines at most).
    class FilesGateway::MissingJournal
    {
    public:
        MissingJournal(std::filesystem::path path, uint32_t terminalPid) : m_path(std::move(path)), m_terminalPid(terminalPid)
        {
            std::error_code       ignored;
            std::filesystem::path previous = m_path;
            previous.replace_extension(L".previous.tsv");
            if (std::filesystem::exists(m_path, ignored)) std::filesystem::rename(m_path, previous, ignored);
            m_start = std::chrono::steady_clock::now();
        }

        void Add(const protocol::FileMissing& m, std::string_view name)
        {
            std::string key(name);
            for (char& c : key)
            {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                if (c == '/') c = '\\';
            }
            key += std::format("|{}|{:X}|{}", m.entry, m.flags, m.archive);
            std::lock_guard lock(m_lock);
            ++m_calls;
            auto [it, fresh] = m_names.try_emplace(std::move(key));
            Name& n          = it->second;
            ++n.count;
            if (fresh)
            {
                n.name    = std::string(name);
                n.entry   = m.entry;
                n.flags   = m.flags;
                n.archive = m.archive;
                n.caller  = m.caller;
                n.caller2 = m.caller2;
                n.first   = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count();
                m_pending.push_back(&n);
            }
            m_changed = true;
        }

        /// Diagnoses the new names, writes the journal and the periodic line (periodic thread, or the engine's end).
        void Flush(assets::ClientFiles* files, bool periodic)
        {
            std::vector<Name*> pending;
            uint64_t           calls = 0;
            {
                std::lock_guard lock(m_lock);
                if (!m_changed) return;
                m_changed = false;
                pending.swap(m_pending);
                calls   = m_calls;
                m_calls = 0;
            }
            uint32_t byClass[kClasses] = {};
            for (Name* n : pending)
            {
                // A Name never moves (std::map) and only this thread writes its diagnosis.
                if (files) n->diagnosis = files->Diagnose(n->name, n->flags);
                n->diagnosed = files != nullptr;
                n->klass     = ClassOf(*n);
                ++byClass[n->klass];
                if (n->klass == 0 && m_reportedHostMisses < 20)
                {
                    ++m_reportedHostMisses;
                    foundation::Log::Info("files missing: the engine did not find '{}' (entry {}, flags 0x{:X}), which Storm finds in {}", n->name,
                                          EntryName(n->entry), n->flags, n->diagnosis.stormSource);
                }
            }
            Write();
            if (periodic || !pending.empty())
                foundation::Log::Info("files missing (periodic, 10 s): {} new names, {} distinct, {} calls; storm finds what the engine did "
                                      "not {}, other spelling {}, companion of a file that exists {}, same file name elsewhere {}, "
                                      "existence probes {}, absent {}; journal {}",
                                      pending.size(), Distinct(), calls, byClass[0], byClass[1], byClass[2], byClass[3], byClass[4],
                                      byClass[5], assets::PathText(m_path));
        }

    private:
        static constexpr int kClasses = 6;
        struct Name
        {
            std::string               name;
            uint32_t                  entry = 0, flags = 0, archive = 0, caller = 0, caller2 = 0;
            uint64_t                  count = 0;
            double                    first = 0;
            bool                      diagnosed = false;
            int                       klass     = 5;
            assets::MissingDiagnosis  diagnosis;
        };

        static const char* EntryName(uint32_t entry)
        {
            static constexpr const char* kNames[] = { "?", "OpenEx", "SFileLoadFileEx", "FileExists", "FileExistsEx", "FileGetIsLocalAmount",
                                                      "FileExistsInArchives" };
            return entry < std::size(kNames) ? kNames[entry] : "?";
        }

        /// 0 the engine misses what Storm finds (a fault of the engine), 1 the same file under another spelling, 2 an
        /// optional companion of a file that exists, 3 the same file name in another folder (mostly a probe whose
        /// fallback exists), 4 an existence probe, 5 absent. Heuristic: an existence probe with no other form is taken
        /// to be a normal probe of the client.
        static int ClassOf(const Name& n)
        {
            if (n.diagnosis.stormFound || n.diagnosis.foundNow) return 0;
            if (n.diagnosis.variantKind == "form") return 1;
            if (n.diagnosis.variantKind == "companion") return 2;
            if (n.diagnosis.variantKind == "elsewhere") return 3;
            if (n.entry >= 3) return 4;
            return 5;
        }

        static const char* ClassName(int klass)
        {
            static constexpr const char* kNames[] = { "a-engine", "a-form", "b-companion", "b-elsewhere", "b-exists", "c-absent" };
            return kNames[klass];
        }

        size_t Distinct()
        {
            std::lock_guard lock(m_lock);
            return m_names.size();
        }

        struct Module
        {
            uint32_t    base = 0, size = 0;
            std::string name;
        };

        /// The terminal's modules, to name a caller (listed again when an address falls outside them).
        void ListModules()
        {
            m_modules.clear();
            HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, m_terminalPid);
            if (!process) return;
            HMODULE modules[1024];
            DWORD   needed = 0;
            if (EnumProcessModulesEx(process, modules, sizeof(modules), &needed, LIST_MODULES_32BIT))
                for (DWORD i = 0; i < std::min<DWORD>(needed / sizeof(HMODULE), 1024); ++i)
                {
                    MODULEINFO info{};
                    char       name[MAX_PATH]{};
                    if (!GetModuleInformation(process, modules[i], &info, sizeof(info))) continue;
                    GetModuleBaseNameA(process, modules[i], name, MAX_PATH);
                    m_modules.push_back({ static_cast<uint32_t>(reinterpret_cast<uintptr_t>(info.lpBaseOfDll)), info.SizeOfImage, name });
                }
            CloseHandle(process);
        }

        std::string Caller(uint32_t address)
        {
            if (address == 0) return {};
            for (int pass = 0; pass < 2; ++pass)
            {
                for (const Module& m : m_modules)
                    if (address >= m.base && address - m.base < m.size)
                        return _stricmp(m.name.c_str(), "Wow.exe") == 0 ? std::format("0x{:08X}", address)
                                                                        : std::format("{}+0x{:X}", m.name, address - m.base);
                if (pass == 0 && m_terminalPid) ListModules();
            }
            return std::format("0x{:08X}", address);
        }

        void Write()
        {
            std::vector<std::pair<const Name*, uint64_t>> all;
            {
                std::lock_guard lock(m_lock);
                for (const auto& [key, n] : m_names) all.emplace_back(&n, n.count);
            }
            std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) {
                return a.first->klass != b.first->klass ? a.first->klass < b.first->klass
                       : a.second != b.second           ? a.second > b.second
                                                        : a.first->first < b.first->first;
            });
            std::string out = "class\tcount\tfirst s\tentry\tflags\tarchive\tcaller\tcaller2\tstorm\tstorm source\tvariant\tname\n";
            for (const auto& [n, count] : all)
            {
                out += std::format("{}\t{}\t{:.1f}\t{}\t0x{:X}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", ClassName(n->klass), count, n->first,
                                   EntryName(n->entry), n->flags, n->archive, Caller(n->caller), Caller(n->caller2),
                                   n->diagnosis.stormFound ? "found" : n->diagnosis.stormDeleted ? "deleted" : n->diagnosis.foundNow ? "found now" : "missing",
                                   n->diagnosis.stormSource, n->diagnosis.variant, n->name);
            }
            foundation::WriteFileAtomically(m_path, out);
        }

        std::filesystem::path                 m_path;
        uint32_t                              m_terminalPid = 0;
        std::chrono::steady_clock::time_point m_start;
        std::mutex                            m_lock;
        std::map<std::string, Name>           m_names;
        std::vector<Name*>                    m_pending;
        uint64_t                              m_calls   = 0;
        bool                                  m_changed = false;
        uint32_t                              m_reportedHostMisses = 0;
        std::vector<Module>                   m_modules;
    };
}
