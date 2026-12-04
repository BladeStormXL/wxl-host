// The security of the shared objects: a DACL that grants access to the current user's SID only
// (wxl_docs: host/architecture/shared-section.md), and the section mapping for both sides.

#pragma once

#include "wxl/host/transport/Section.hpp"

#include <windows.h>
#include <sddl.h>

#include <cstdint>
#include <cwchar>

namespace wxl::host::transport
{
    /// SECURITY_ATTRIBUTES whose DACL is "D:P(A;;GA;;;<user SID>)": protected, one allow entry, the user.
    class UserOnlySecurity
    {
    public:
        UserOnlySecurity()
        {
            HANDLE token = nullptr;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return;
            alignas(8) uint8_t buffer[256];
            DWORD size = 0;
            const bool ok = GetTokenInformation(token, TokenUser, buffer, sizeof buffer, &size) != FALSE;
            CloseHandle(token);
            if (!ok) return;
            wchar_t* sid = nullptr;
            if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer)->User.Sid, &sid)) return;
            wchar_t sddl[256];
            std::swprintf(sddl, 256, L"D:P(A;;GA;;;%s)", sid);
            LocalFree(sid);
            if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &m_descriptor, nullptr)) return;
            m_attributes = { sizeof(SECURITY_ATTRIBUTES), m_descriptor, FALSE };
        }
        UserOnlySecurity(const UserOnlySecurity&)            = delete;
        UserOnlySecurity& operator=(const UserOnlySecurity&) = delete;
        ~UserOnlySecurity()
        {
            if (m_descriptor) LocalFree(m_descriptor);
        }

        bool Valid() const { return m_descriptor != nullptr; }
        SECURITY_ATTRIBUTES* Attributes() { return m_descriptor ? &m_attributes : nullptr; }

    private:
        PSECURITY_DESCRIPTOR m_descriptor = nullptr;
        SECURITY_ATTRIBUTES  m_attributes{};
    };

    /// A mapped view of the section. The terminal creates it (Create), the engine opens it (Open).
    class MappedSection
    {
    public:
        MappedSection() = default;
        MappedSection(const MappedSection&)            = delete;
        MappedSection& operator=(const MappedSection&) = delete;
        ~MappedSection() { Close(); }

        /// Pagefile-backed, SEC_RESERVE: nothing counts against the commit limit until Commit.
        /// Fails when the name exists already (never attach to a section someone else made).
        bool Create(const wchar_t* name, SECURITY_ATTRIBUTES* security)
        {
            m_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, security, PAGE_READWRITE | SEC_RESERVE, 0, kSectionBytes, name);
            if (!m_mapping) return false;
            if (GetLastError() == ERROR_ALREADY_EXISTS)
            {
                Close();
                SetLastError(ERROR_ALREADY_EXISTS);
                return false;
            }
            return Map();
        }

        bool Open(const wchar_t* name)
        {
            m_mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
            return m_mapping && Map();
        }

        /// Commits the first `bytes` of the view (idempotent; both sides call it for the planned layout).
        bool Commit(uint32_t bytes) { return VirtualAlloc(m_view, bytes, MEM_COMMIT, PAGE_READWRITE) != nullptr; }

        void* Base() const { return m_view; }
        SectionHeader& Header() const { return *static_cast<SectionHeader*>(m_view); }

        void Close()
        {
            if (m_view) UnmapViewOfFile(m_view);
            if (m_mapping) CloseHandle(m_mapping);
            m_view    = nullptr;
            m_mapping = nullptr;
        }

    private:
        bool Map()
        {
            m_view = MapViewOfFile(m_mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, kSectionBytes);
            return m_view != nullptr;
        }

        HANDLE m_mapping = nullptr;
        void*  m_view    = nullptr;
    };
}
