// SPDX-License-Identifier: GPL-3.0-or-later
// A dummy x86 extension, built outside the wxl-host tree against the installed package WarcraftXLHost and the SDK: it reaches the
// host only through the SDK's host service, groups its settings with the package's helper and reads constants of the protocol and
// the capture format.

#include "ConsumerSettings.settings.hpp"
#include "wxl/host/capture/Format.hpp"
#include "wxl/host/protocol/Protocol.gen.hpp"
#include "wxl/host/settings/MultiSettings.hpp"

#include <wxl/Host.hpp>
#include <wxl/wxl.hpp>

using namespace wxl;

class ConsumerExtension : public Extension
{
    Service<Host>                                          m_hostService;
    wxl::host::settings::MultiSettings<ConsumerSettings>   m_settings;

    void OnStart() override
    {
        const Host* host = m_hostService.Get();
        if (!host) return;
        m_settings.Start();
        Log::Info("package consumer: host protocol {}.{}, capture format {}, enabled {}", wxl::host::protocol::kVersionMajor,
                  wxl::host::protocol::kVersionMinor, wxl::host::capture::kVersion, m_settings.Get<ConsumerSettings>().Enabled);
    }
};

Export<ConsumerExtension> extension;
