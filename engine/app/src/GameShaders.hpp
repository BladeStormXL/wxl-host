// The game's shader files for the engine's translated programs (render/legacy/Dx9ShaderLibrary.hpp):
// where the .bls are read from, and the command that fills the library before the game ever starts (BuildShaders,
// declared in RenderHost.hpp).

#pragma once

#include "wxl/host/render/legacy/Dx9Bls.hpp"

#include <filesystem>

namespace wxl::host::assets
{
    class ClientFiles;
}

namespace wxl::host::app
{
    /// The .bls of the client's own archive chain (ClientFiles::List, then Open, Read, Close as the client's reads).
    /// @p files must outlive every call.
    render::legacy::Dx9BlsSource BlsSourceOf(assets::ClientFiles& files);

    /// <game>\Cache\VulkanShaders, from the engine's log path when it lies in <game>\Logs (as the terminal starts it);
    /// empty otherwise.
    std::filesystem::path ShaderFolderOf(const wchar_t* logPath);
}
