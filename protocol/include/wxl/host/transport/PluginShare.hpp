// SPDX-License-Identifier: GPL-3.0-or-later
// A named section and a named event pair shared by an x64 plugin and its x86 extension, so that the two sides share a
// ring without each writing its own system calls. Both sides include this header, so the names agree.
//
// Names: "Local\wxl-host-plugin-<kind>-<terminal pid>-<plugin>-<channel>", where kind is m (the section), x64 (the
// event the x64 side waits on) or x86 (the event the x86 side waits on). The terminal pid is the game client's process
// id, so two clients never collide. A plugin name may hold '-', a channel name may not, and the kind comes first, so
// two different (kind, plugin, channel) triples never give the same name.

#pragma once

#include "wxl/host/protocol/PluginOpcodes.hpp"
#include "wxl/host/transport/Security.hpp"

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace wxl::host::transport
{
    /// The three objects of a channel.
    enum class ShareObject : uint8_t
    {
        Section,      ///< the shared memory
        EventForX64,  ///< auto-reset, set by the x86 side, waited on by the x64 side
        EventForX86,  ///< auto-reset, set by the x64 side, waited on by the x86 side
    };

    /// True for a plugin name: 1 to protocol::plugins::kMaxPluginNameBytes characters of A-Z a-z 0-9 . _ -
    inline bool ValidPluginShareName(std::string_view name)
    {
        if (name.empty() || name.size() > protocol::plugins::kMaxPluginNameBytes) return false;
        for (const char c : name)
        {
            const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
            if (!ok) return false;
        }
        return true;
    }

    /// True for a channel name: 1 to protocol::plugins::kMaxPluginNameBytes characters of A-Z a-z 0-9 . _
    inline bool ValidChannelShareName(std::string_view name)
    {
        return ValidPluginShareName(name) && name.find('-') == std::string_view::npos;
    }

    /// The system name of one object of a channel. The plugin and channel names must be valid (ASCII).
    inline std::wstring ShareObjectName(ShareObject kind, uint32_t terminalPid, std::string_view plugin, std::string_view channel)
    {
        const wchar_t* tag = kind == ShareObject::Section ? L"m" : kind == ShareObject::EventForX64 ? L"x64" : L"x86";
        std::wstring   name = L"Local\\wxl-host-plugin-";
        name += tag;
        name += L'-';
        name += std::to_wstring(terminalPid);
        name += L'-';
        name.append(plugin.begin(), plugin.end());
        name += L'-';
        name.append(channel.begin(), channel.end());
        return name;
    }

    /// One side's view of a channel: the mapped section and the two events. Creates what is absent and attaches to
    /// what the peer made (the section is zero-filled when created). The objects are reachable by the current user only.
    class SharedChannel
    {
    public:
        SharedChannel() = default;
        SharedChannel(const SharedChannel&)            = delete;
        SharedChannel& operator=(const SharedChannel&) = delete;
        ~SharedChannel() { Close(); }

        /// Creates or opens the channel's section (at least `bytes` bytes) and events. False with the reason in
        /// `error` for an invalid name, a zero size, an existing section smaller than `bytes`, or a system refusal.
        bool Open(uint32_t terminalPid, std::string_view plugin, std::string_view channel, uint64_t bytes, std::string& error)
        {
            Close();
            if (!ValidPluginShareName(plugin))
            {
                error = "invalid plugin name for a shared channel";
                return false;
            }
            if (!ValidChannelShareName(channel))
            {
                error = "invalid shared channel name";
                return false;
            }
            if (bytes == 0)
            {
                error = "the shared section size is zero";
                return false;
            }
            UserOnlySecurity security;
            if (!security.Valid())
            {
                error = "cannot build the user-only security descriptor (error " + std::to_string(GetLastError()) + ")";
                return false;
            }
            const std::wstring section = ShareObjectName(ShareObject::Section, terminalPid, plugin, channel);
            m_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, security.Attributes(), PAGE_READWRITE,
                                           static_cast<DWORD>(bytes >> 32), static_cast<DWORD>(bytes & 0xFFFFFFFFu), section.c_str());
            if (!m_mapping)
            {
                error = "cannot create the shared section (error " + std::to_string(GetLastError()) + ")";
                return false;
            }
            m_created = GetLastError() != ERROR_ALREADY_EXISTS;
            m_view    = MapViewOfFile(m_mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
            if (!m_view)
            {
                error = "cannot map the shared section (error " + std::to_string(GetLastError()) + ")";
                Close();
                return false;
            }
            MEMORY_BASIC_INFORMATION info{};
            if (VirtualQuery(m_view, &info, sizeof(info)) == 0)
            {
                error = "cannot query the shared section (error " + std::to_string(GetLastError()) + ")";
                Close();
                return false;
            }
            m_bytes = info.RegionSize;
            if (m_bytes < bytes)
            {
                error = "the shared section exists with a smaller size than requested";
                Close();
                return false;
            }
            const std::wstring toX64 = ShareObjectName(ShareObject::EventForX64, terminalPid, plugin, channel);
            const std::wstring toX86 = ShareObjectName(ShareObject::EventForX86, terminalPid, plugin, channel);
            m_eventForX64            = CreateEventW(security.Attributes(), FALSE, FALSE, toX64.c_str());
            m_eventForX86            = CreateEventW(security.Attributes(), FALSE, FALSE, toX86.c_str());
            if (!m_eventForX64 || !m_eventForX86)
            {
                error = "cannot create the shared events (error " + std::to_string(GetLastError()) + ")";
                Close();
                return false;
            }
            return true;
        }

        /// Unmaps the section and closes the events (the system objects live while the peer holds them).
        void Close()
        {
            if (m_view) UnmapViewOfFile(m_view);
            if (m_mapping) CloseHandle(m_mapping);
            if (m_eventForX64) CloseHandle(m_eventForX64);
            if (m_eventForX86) CloseHandle(m_eventForX86);
            m_view        = nullptr;
            m_mapping     = nullptr;
            m_eventForX64 = nullptr;
            m_eventForX86 = nullptr;
            m_bytes       = 0;
            m_created     = false;
        }

        bool     Valid() const { return m_view != nullptr; }
        bool     Created() const { return m_created; }  ///< this side created the section
        void*    Base() const { return m_view; }
        uint64_t Bytes() const { return m_bytes; }
        HANDLE   EventForX64() const { return m_eventForX64; }
        HANDLE   EventForX86() const { return m_eventForX86; }

    private:
        HANDLE   m_mapping     = nullptr;
        void*    m_view        = nullptr;
        HANDLE   m_eventForX64 = nullptr;
        HANDLE   m_eventForX86 = nullptr;
        uint64_t m_bytes       = 0;
        bool     m_created     = false;
    };
}
