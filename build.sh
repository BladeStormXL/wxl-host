#!/usr/bin/env bash
# Builds and tests wxl-host from Linux: the x64 tree (the engine) first, then the x86 tree (the terminal, the
# WarcraftXL extension) that starts the x64 tree's engine in its tests; ./build.sh --help.
set -euo pipefail

usage() {
    cat <<'TEXT'
./build.sh [--sdk <prefix>] [--config Release|Debug] [--clean] [--no-vulkan] [--test] [--wow <Wow.exe>]

  --sdk     installed WarcraftXL SDK (the prefix holding lib/cmake/WarcraftXL) the x86 tree builds against;
            default: the first of $CMAKE_PREFIX_PATH, /usr/local and /usr that holds one
  --no-vulkan  builds both trees without Vulkan (-DWXL_HOST_VULKAN=OFF: no renderer, no switch, no volk or VMA, no DXC);
            the host and the Direct3D 9 mode only. A tree configured the other way is configured again
  --test    runs ctest of both trees; the tests are Windows programs, run under wine
  --wow     a stock 3.3.5a Wow.exe: the tests that read the game's files use its folder (read only); without it
            they are skipped

Toolchains: cmake/toolchain/mingw-x86_64.cmake for x64 and the SDK's toolchain/mingw-i686.cmake for x86
(clang for mingw-w64, llvm-mingw). DXC (the shaders; not needed with --no-vulkan) comes from $WXL_HOST_DXC_EXECUTABLE
when set, else the PATH or ~/.local/opt/dxc/bin.
TEXT
}

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build_x64="$root/build/x64"
build_x86="$root/build/x86"
config="Release"
sdk=""
wow=""
vulkan=ON
clean=0
test=0
reconfigure=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --sdk)     sdk="$(cd "$2" && pwd)"; reconfigure=1; shift 2 ;;
        --config)  config="$2"; reconfigure=1; shift 2 ;;
        --clean)   clean=1; shift ;;
        --no-vulkan) vulkan=OFF; shift ;;
        --test)    test=1; shift ;;
        --wow)     wow="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ -z "$sdk" ]]; then
    IFS=':' read -ra prefixes <<< "${CMAKE_PREFIX_PATH:-}"
    for prefix in "${prefixes[@]}" /usr/local /usr; do
        if [[ -n "$prefix" && -f "$prefix/lib/cmake/WarcraftXL/WarcraftXLConfig.cmake" ]]; then
            sdk="$prefix"
            break
        fi
    done
    [[ -n "$sdk" ]] || { echo "No WarcraftXL SDK found: pass --sdk <prefix> or set CMAKE_PREFIX_PATH." >&2; exit 1; }
fi
toolchain_x86="$sdk/lib/cmake/WarcraftXL/toolchain/mingw-i686.cmake"
[[ -f "$toolchain_x86" ]] || { echo "The SDK at $sdk has no toolchain/mingw-i686.cmake." >&2; exit 1; }

if [[ $clean -eq 1 ]]; then
    rm -rf "${build_x64:?}" "${build_x86:?}"
fi

# One tree: configured when new or when an option changed (Vulkan included), then built.
build_tree() {
    local dir="$1"; shift
    if [[ $clean -eq 1 || $reconfigure -eq 1 || ! -f "$dir/CMakeCache.txt" ||
          ! "$(grep -s '^WXL_HOST_VULKAN:' "$dir/CMakeCache.txt")" == "WXL_HOST_VULKAN:BOOL=$vulkan" ]]; then
        cmake -S "$root" -B "$dir" -G Ninja -DCMAKE_BUILD_TYPE="$config" -DWXL_HOST_VULKAN="$vulkan" \
            ${WXL_HOST_DXC_EXECUTABLE:+-DWXL_HOST_DXC_EXECUTABLE="$WXL_HOST_DXC_EXECUTABLE"} "$@"
    fi
    cmake --build "$dir" --parallel
}

build_tree "$build_x64" -DCMAKE_TOOLCHAIN_FILE="$root/cmake/toolchain/mingw-x86_64.cmake"
build_tree "$build_x86" -DCMAKE_TOOLCHAIN_FILE="$toolchain_x86" -DCMAKE_PREFIX_PATH="$sdk" \
    -DWXL_HOST_X64_BUILD_DIR="$build_x64"

if [[ $test -eq 1 ]]; then
    if [[ -n "$wow" ]]; then
        [[ -f "$wow" ]] || { echo "No Wow.exe at $wow (--wow)." >&2; exit 1; }
        # The tests are Windows programs: they get the Windows names of the files.
        game="$(dirname "$wow")"
        export WXL_HOST_TEST_WOW_EXE="$(winepath -w "$wow")"
        export WXL_HOST_TEST_GAME="$(winepath -w "$game")"
        export WXL_HOST_TEST_DATA="$(winepath -w "$game/Data")"
    fi
    # One wine server for every test, instead of one started and stopped per test; it leaves 30 s after the last.
    if command -v wineserver >/dev/null; then
        (wineserver -p30 >/dev/null 2>&1 &)
    fi
    # Both trees are tested even when the first fails; a test that hangs is stopped after 300 s.
    status=0
    ctest --test-dir "$build_x64" --output-on-failure --timeout 300 || status=1
    ctest --test-dir "$build_x86" --output-on-failure --timeout 300 || status=1
    exit $status
fi
