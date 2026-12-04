// SPDX-License-Identifier: GPL-3.0-or-later
// The native programs' files (render/native/NativeShaders.hpp): read from the client's data chain through the host's files
// service (Shaders\Native\<extension>\<name>.spv, a loose file of a patch folder read again when it changes), then from
// <game>\Extensions\<extension>\shaders.

#pragma once

#include "wxl/HostPluginApi.h"
#include "wxl/host/render/native/NativeShaders.hpp"

namespace wxl::host::vkplugin
{
    /// Sets the chain access of @p desc to the host's files service. @p files must outlive the registry.
    void ChainAccess(render::native::RegistryDesc& desc, const WXL_HostFilesApi& files);
}
