// The game's shader files for the engine's translated programs (GameShaders.hpp).

#include "GameShaders.hpp"

#include "RenderHost.hpp"

#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/assets/FileSystem.hpp"
#include "wxl/host/render/legacy/Dx9ShaderLibrary.hpp"

#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <memory>
#include <string>

namespace wxl::host::app
{
    namespace
    {
        const wchar_t* Arg(int argc, wchar_t** argv, const wchar_t* name)
        {
            for (int i = 1; i + 1 < argc; ++i)
                if (std::wcscmp(argv[i], name) == 0) return argv[i + 1];
            return nullptr;
        }

        std::string Narrow(const wchar_t* text)
        {
            std::string out;
            for (; text && *text; ++text) out += *text < 128 ? static_cast<char>(*text) : '?';
            return out;
        }

        void PrintRender(void*, render::LogLevel, std::string_view line)
        {
            std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
        }

        void PrintAssets(void*, assets::core::LogLevel, std::string_view line)
        {
            std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
        }
    }

    render::legacy::Dx9BlsSource BlsSourceOf(assets::ClientFiles& files)
    {
        render::legacy::Dx9BlsSource source;
        source.list = [&files](std::string_view folder) { return files.List(folder); };
        source.read = [&files](std::string_view path, std::vector<uint8_t>& bytes) {
            auto opened = files.Open(0, path, 0);
            if (!opened) return false;
            const assets::OpenedFile file = opened.value();
            bytes.resize(static_cast<size_t>(file.size));
            auto read = files.Read(file.token, 0, std::as_writable_bytes(std::span(bytes)));
            files.Close(file.token);
            return read && read.value() == bytes.size();
        };
        return source;
    }

    std::filesystem::path ShaderFolderOf(const wchar_t* logPath)
    {
        if (!logPath) return {};
        const std::filesystem::path logs = std::filesystem::path(logPath).parent_path();
        if (_wcsicmp(logs.filename().c_str(), L"Logs") != 0) return {};
        return logs.parent_path() / L"Cache" / L"VulkanShaders";
    }

    /// --build-shaders <game folder> [--cache <folder>] [--locale <xxXX>]: mounts <game>\Data as the client does
    /// (assets::FileSystem, ArchiveChain.hpp), translates every program of the game's .bls into the library of
    /// <game>\Cache\VulkanShaders (or --cache), writes the pack and prints the library's lines. The install may run it
    /// after it copies the engine.
    int BuildShaders(int argc, wchar_t** argv)
    {
        const wchar_t* game = Arg(argc, argv, L"--build-shaders");
        if (!game)
        {
            std::printf("usage: wxl-host64.exe --build-shaders <game folder> [--cache <folder>] [--locale <xxXX>]\n");
            return 2;
        }
        const wchar_t*              cache  = Arg(argc, argv, L"--cache");
        const wchar_t*              locale = Arg(argc, argv, L"--locale");
        const std::filesystem::path folder = cache ? std::filesystem::path(cache) : std::filesystem::path(game) / L"Cache" / L"VulkanShaders";

        assets::MountOptions mount;
        mount.dataFolder = std::filesystem::path(game) / L"Data";
        mount.locale     = locale ? Narrow(locale) : std::string("frFR");
        auto mounted     = assets::FileSystem::Mount(mount, 0, assets::core::Logger(PrintAssets, nullptr));
        if (!mounted)
        {
            std::printf("build-shaders: %ls cannot be mounted: %s\n", mount.dataFolder.c_str(), mounted.error().what.c_str());
            return 1;
        }
        const std::unique_ptr<assets::FileSystem> files = std::move(mounted.value());

        render::legacy::Dx9BlsSource source;
        source.list = [&files](std::string_view folder) {
            std::vector<std::string> paths;
            files->Enumerate(std::string(folder) + "*", [&](std::string_view path, const assets::FileInfo&) { paths.emplace_back(path); });
            return paths;
        };
        source.read = [&files](std::string_view path, std::vector<uint8_t>& bytes) {
            auto data = files->Read(path);
            if (!data) return false;
            const auto* at = reinterpret_cast<const uint8_t*>(data.value().data());
            bytes.assign(at, at + data.value().size());
            return true;
        };

        render::legacy::Dx9ShaderLibraryDesc desc;
        desc.folder = folder;
        desc.log    = render::Logger(PrintRender, nullptr);
        const auto library = render::legacy::Dx9ShaderLibrary::Open(std::move(desc));
        library->BuildBase(std::move(source));
        library->WaitBase();
        return 0;
    }
}
