"""What a lost device's vendor binary says: the faulting shader named by its DX9 program.

On NVIDIA, VK_EXT_device_fault's vendor binary (Cache\\wxl-host\\device-fault-<date>.bin, written by the
engine at a lost device) is a VkDeviceFaultVendorBinaryHeaderVersionOneEXT of 56 bytes followed by an Nsight Aftermath
GPU crash dump. The Aftermath library of Nsight Graphics (GFSDK_Aftermath_Lib.x64.dll, found under
C:\\Program Files\\NVIDIA Corporation\\Nsight Graphics *\\SDKs\\NsightAftermathSDK) decodes it: the page fault (address,
access, engine), the device state, the active and faulted warps with their shader and offset, the markers.

The shaders it names carry Aftermath's hash of their SPIR-V (GFSDK_Aftermath_GetShaderHashForShaderInfo). This tool
computes the same hash (GFSDK_Aftermath_GetShaderHashSpirv) for every module of the DX9 shader pack
(<game>\\Cache\\VulkanShaders\\dx9-v*.pack, Dx9ShaderPack.cpp: header of 40 bytes, entries of 64 bytes then their
words) and every .spv given, and says which one faulted: its DX9 hash and size (the pack's key), and with the session's
program list (device-fault-<date>-programs.tsv, written beside the binary) the client's name.

Example of a finding: a vertex program dx9 0xef31ef6fbc24767c (2416 bytes), an MMU fault at its offset 0x20, a read of
address 0 (its first device-address read is the register file at Dx9Push::vertexRegisters + 496: that address was read
as [0, 4 KiB); why it was 0 on the GPU is not proven).

    python -I device_fault.py <device-fault-*.bin> --pack "C:\\Games\\World of Warcraft 3.3.5a\\Cache\\VulkanShaders\\dx9-v4.pack"
        [--programs <device-fault-*-programs.tsv>] [--spv "C:\\Games\\World of Warcraft 3.3.5a\\Extensions\\**\\*.spv"]
        [--json out.json] [--dump-dir dir] [--aftermath path\\GFSDK_Aftermath_Lib.x64.dll]
"""

import argparse
import ctypes
import glob
import json
import os
import struct
import sys

AFTERMATH_VERSION = 0x21B  # GFSDK_Aftermath_Version_API of the SDK 2026.3 (GFSDK_Aftermath_Defines.h)
HEADER_BYTES = 56  # VkDeviceFaultVendorBinaryHeaderVersionOneEXT (vulkan_core.h)
ALL_INFO = 0x3FFF  # GFSDK_Aftermath_GpuCrashDumpDecoderFlags_ALL_INFO
UTF8_OUTPUT = 0x2  # GFSDK_Aftermath_GpuCrashDumpFormatterFlags_UTF8_OUTPUT
SHADER_TYPES = {0: "unknown", 1: "vertex", 2: "hull", 3: "domain", 4: "geometry", 5: "pixel", 6: "compute"}


class ShaderInfo(ctypes.Structure):
    # GFSDK_Aftermath_GpuCrashDump_ShaderInfo (GFSDK_Aftermath_GpuCrashDumpDecoding.h)
    _fields_ = [("shaderHash", ctypes.c_uint64), ("shaderDebugInfoUid", ctypes.c_uint64), ("isInternal", ctypes.c_uint32),
                ("shaderType", ctypes.c_uint32)]


class SpirvCode(ctypes.Structure):
    # GFSDK_Aftermath_SpirvCode
    _fields_ = [("pData", ctypes.c_void_p), ("size", ctypes.c_uint32)]


def find_aftermath():
    roots = glob.glob(r"C:\Program Files\NVIDIA Corporation\Nsight Graphics *\SDKs\NsightAftermathSDK\*\lib\x64\GFSDK_Aftermath_Lib.x64.dll")
    return sorted(roots)[-1] if roots else None


def header(data):
    size, version, vendor, device, driver = struct.unpack_from("<IIIII", data, 0)
    return {"header bytes": size, "version": version, "vendor": hex(vendor), "device": hex(device), "driver": hex(driver)}


def pack_modules(path):
    """(dx9 hash, size, variant, stage, words) of every entry of the pack (Dx9ShaderPack.cpp, format 1)."""
    data = open(path, "rb").read()
    magic, fmt, translator, entries = struct.unpack_from("<8sIII", data, 0)
    if magic != b"MSDX9PAK":
        raise SystemExit(f"{path}: not a DX9 shader pack")
    at = 40
    for _ in range(entries):
        (dx9, size, variant, stage, _inputs, _targets, _samplers, _cube, _volume, _rows, _flags, words,
         error_bytes, _content) = struct.unpack_from("<QIIIIIIIIIIIIQ", data, at)
        body = data[at + 64: at + 64 + words * 4]
        at += 64 + words * 4 + ((error_bytes + 3) & ~3)
        if words:
            yield dx9, size, variant, "ps" if stage else "vs", body


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("binary")
    ap.add_argument("--pack", action="append", default=[])
    ap.add_argument("--programs")
    ap.add_argument("--spv", action="append", default=[])
    ap.add_argument("--json")
    ap.add_argument("--dump-dir")
    ap.add_argument("--aftermath")
    args = ap.parse_args()

    dll_path = args.aftermath or find_aftermath()
    if not dll_path or not os.path.isfile(dll_path):
        raise SystemExit("GFSDK_Aftermath_Lib.x64.dll not found (Nsight Graphics): --aftermath <path>")
    dll = ctypes.WinDLL(dll_path)
    version = ctypes.c_uint32(AFTERMATH_VERSION)

    data = open(args.binary, "rb").read()
    print("vendor binary header:", header(data))
    dump = data[HEADER_BYTES:]
    buf = ctypes.create_string_buffer(dump, len(dump))
    decoder = ctypes.c_void_p()
    result = dll.GFSDK_Aftermath_GpuCrashDump_CreateDecoder(version, buf, ctypes.c_uint32(len(dump)), ctypes.byref(decoder))
    if result != 1:
        raise SystemExit(f"not an Aftermath dump past its {HEADER_BYTES}-byte header (CreateDecoder {result & 0xFFFFFFFF:#x})")

    size = ctypes.c_uint32()
    dll.GFSDK_Aftermath_GpuCrashDump_GenerateJSON(decoder, ctypes.c_uint32(ALL_INFO), ctypes.c_uint32(UTF8_OUTPUT), None, None, None, None,
                                                  ctypes.byref(size))
    text = ctypes.create_string_buffer(size.value)
    dll.GFSDK_Aftermath_GpuCrashDump_GetJSON(decoder, size, text)
    decoded = json.loads(text.value.decode("utf-8"))
    if args.json:
        open(args.json, "w", encoding="utf-8").write(json.dumps(decoded, indent=2))
    for block in decoded:
        for key in ("Page fault info", "Device info", "Shader infos", "Faulted Warps", "Active Warps", "Aftermath markers"):
            if key in block:
                print(f"{key}: {json.dumps(block[key])}")

    count = ctypes.c_uint32()
    dll.GFSDK_Aftermath_GpuCrashDump_GetActiveShadersInfoCount(decoder, ctypes.byref(count))
    infos = (ShaderInfo * count.value)()
    if count.value:
        dll.GFSDK_Aftermath_GpuCrashDump_GetActiveShadersInfo(decoder, count, infos)
    wanted = {}
    for info in infos:
        binary_hash = ctypes.c_uint64()
        dll.GFSDK_Aftermath_GetShaderHashForShaderInfo(decoder, ctypes.byref(info), ctypes.byref(binary_hash))
        wanted[binary_hash.value] = info
        print(f"active shader: {SHADER_TYPES.get(info.shaderType, info.shaderType)}, Aftermath hash {binary_hash.value:#018x}"
              f"{' (the driver own)' if info.isInternal else ''}")

    def spirv_hash(words):
        code = ctypes.create_string_buffer(words, len(words))
        spirv = SpirvCode(ctypes.cast(code, ctypes.c_void_p), len(words))
        out = ctypes.c_uint64()
        return out.value if dll.GFSDK_Aftermath_GetShaderHashSpirv(version, ctypes.byref(spirv), ctypes.byref(out)) == 1 else None

    names = {}
    if args.programs:
        with open(args.programs, encoding="utf-8", errors="replace") as f:
            next(f, None)
            for line in f:
                cols = line.rstrip("\n").split("\t")
                if len(cols) >= 6:
                    names.setdefault(int(cols[2], 16), []).append(f"{cols[5]} (object {cols[0]}, {cols[1]})")

    found = 0
    for pack in args.pack:
        for dx9, size, variant, stage, words in pack_modules(pack):
            h = spirv_hash(words)
            if h in wanted:
                found += 1
                who = "; ".join(names.get(dx9, [])) or "not in the session's list (no --programs)"
                print(f"FOUND in {pack}: {stage} program dx9 {dx9:#018x}, {size} bytes, variant {variant}: {who}")
                if args.dump_dir:
                    os.makedirs(args.dump_dir, exist_ok=True)
                    out = os.path.join(args.dump_dir, f"{stage}-{dx9:016x}-{variant}.spv")
                    open(out, "wb").write(words)
                    print(f"  its SPIR-V: {out} (spirv-cross --vulkan-semantics shows it)")
    for pattern in args.spv:
        for path in glob.glob(pattern, recursive=True):
            if spirv_hash(open(path, "rb").read()) in wanted:
                found += 1
                print(f"FOUND: {path}")
    if wanted and not found:
        print("no module given has the faulting shader's hash (the fixed pipeline's modules live in the engine: wxl-host-gx-replay --dump-shaders)")
    dll.GFSDK_Aftermath_GpuCrashDump_DestroyDecoder(decoder)
    return 0


if __name__ == "__main__":
    sys.exit(main())
