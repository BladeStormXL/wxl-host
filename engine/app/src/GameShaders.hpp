// The game's shader files for the engine's translated programs (render/legacy/Dx9ShaderLibrary.hpp):
// where the .bls are read from, and the command that fills the library before the game ever starts.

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

    /// --build-shaders <game folder> [--cache <folder>] [--locale <xxXX>]: mounts <game>\Data as the client does
    /// (assets::FileSystem, ArchiveChain.hpp), translates every program of the game's .bls into the library of
    /// <game>\Cache\VulkanShaders (or --cache), writes the pack and prints the library's lines. The install may run it
    /// after it copies the engine, so that even the first session reads every program from the pack.
    int BuildShaders(int argc, wchar_t** argv);
}
