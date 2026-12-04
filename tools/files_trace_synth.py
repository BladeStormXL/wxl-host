"""A synthetic file trace of a world load, in the format of protocol/include/wxl/host/protocol/FileTrace.hpp, for
bench/FilesReplay until a trace captured in the game is at hand (the engine writes Logs\\wxl-host.files.trace).

The mix follows the heaviest world load measured (a long frame of wxl-core.log, map 2706): the main
thread opened 9632 files (missing 13 %, host line: 1895 of 10428), 5007 were read whole by the client's
reading thread (961 MiB), the main thread itself read 3002 times 3.1 MiB (served by the file bridge's window). The
calls are written as the file bridge makes them (FilesBridge.cpp): an open asks the slot's 1960 first bytes,
a file of 1960 bytes or less comes whole and is closed by the engine, a read of 64 KiB or more goes straight in pieces
of 4 MiB, a shorter one through a 256 KiB window. Estimated: the shares (60 % read by the reading thread, 40 % read from
the window only), the order (the reading thread follows the main thread's opens), the files (real files of the
folders given, sizes from the directory listing).

    python -I files_trace_synth.py --game "C:\\Games\\World of Warcraft 3.3.5a" --folders Patch-Deploy-item-4.MPQ,...
        --opens 9632 --skip 0 --out trace.bin
"""

import argparse
import os
import random
import re
import struct

MAGIC, VERSION = 0x5446534D, 1
HEADER = struct.Struct("<IIqqII32x")
RECORD = struct.Struct("<HBBIqqqqIIQIIQIIIHH")
assert HEADER.size == 64 and RECORD.size == 88

OPEN_PREFETCH = 1984 - 24  # kSlotPayload - sizeof(FileOpenReply)
WINDOW, DIRECT, CHUNK = 256 << 10, 64 << 10, 4 << 20
FREQ = 10_000_000


def record(kind, caller, t, a=0, b=0, c=0, result=0, error=0, size=0, data=0, name=b""):
    return RECORD.pack(RECORD.size + len(name), kind, 0, caller, t, t, t, t, a, b, c, result, error, size, data, 0, 0,
                       len(name), 0) + name


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", required=True)
    ap.add_argument("--folders", required=True, help="patch folders of Data, comma separated")
    ap.add_argument("--opens", type=int, default=9632)
    ap.add_argument("--missing", type=float, default=0.13)
    ap.add_argument("--async-share", type=float, default=0.60)
    ap.add_argument("--skip", type=int, default=0, help="files to skip in the shuffled list (a fresh, cold set per run)")
    ap.add_argument("--seed", type=int, default=626)
    ap.add_argument("--archives-from-log", required=True,
                    help=r"Logs\wxl-host.log of a game session: the archives the client asked, in its order")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    files = []
    for folder in args.folders.split(","):
        root = os.path.join(args.game, "Data", folder)
        stack = [root]
        while stack:
            for entry in os.scandir(stack.pop()):
                if entry.is_dir(follow_symlinks=False):
                    stack.append(entry.path)
                elif entry.is_file(follow_symlinks=False):
                    files.append((os.path.relpath(entry.path, root), entry.stat().st_size))
    files.sort()
    rng = random.Random(args.seed)
    rng.shuffle(files)
    found = int(args.opens * (1 - args.missing))
    chosen = files[args.skip:args.skip + found]
    if len(chosen) < found:
        raise SystemExit(f"only {len(chosen)} files left after --skip {args.skip}")

    main_t, reader_t = 1000, 2000
    out = bytearray(HEADER.pack(MAGIC, VERSION, FREQ, 0, 0, 0))
    base = args.game.rstrip("\\") + "\\"
    rest = "Data\\" + "" + "frFR"
    out += record(1, main_t, 0, a=5, b=0, c=4, size=len(base), name=(base + rest).encode("mbcs"))
    t, token = 1, 1
    pattern = re.compile(r"assets: archive '(.+?)' priority (-?\d+) asked by the client -> token (\d+)")
    seen = 0
    with open(args.archives_from_log, encoding="utf-8", errors="replace") as log:
        for line in log:
            m = pattern.search(line)
            if m:
                out += record(2, main_t, t, a=0, b=0, c=int(m.group(2)) & 0xFFFFFFFF, result=int(m.group(3)),
                              name=m.group(1).encode("mbcs"))
                t += 1
                seen += 1
    if seen == 0:
        raise SystemExit("no archive asked by the client in " + args.archives_from_log)
    reads = 0
    missing = args.opens - found
    order = [("found", f) for f in chosen] + [("missing", None)] * missing
    rng.shuffle(order)
    for what, f in order:
        t += 1
        if what == "missing":
            name = (rng.choice(chosen)[0] + ".missing").encode("mbcs")
            out += record(4, main_t, t, b=0, c=OPEN_PREFETCH, error=2, name=name)
            continue
        path, size = f
        name = path.encode("mbcs")
        data = min(OPEN_PREFETCH, size)
        if size <= OPEN_PREFETCH:
            out += record(4, main_t, t, b=0, c=OPEN_PREFETCH, result=0, size=size, data=data, name=name)
            continue
        tok = token
        token += 1
        out += record(4, main_t, t, b=0, c=OPEN_PREFETCH, result=tok, size=size, data=data, name=name)
        if rng.random() < args.async_share:
            # The reading thread reads the rest whole (FilesBridge ReadAt: direct pieces, or windows).
            pos = data
            while pos < size:
                left = size - pos
                n = min(left, CHUNK) if left >= DIRECT else min(WINDOW, left)
                out += record(5, reader_t, t, a=tok, b=n, c=pos, result=n)
                reads += 1
                pos += n
            out += record(6, reader_t, t, a=tok)
        else:
            out += record(6, main_t, t, a=tok)
    with open(args.out, "wb") as f:
        f.write(out)
    print(f"{args.out}: {args.opens} opens ({missing} missing, {found} found), {reads} reads, {len(files)} files in the pool")


if __name__ == "__main__":
    main()
