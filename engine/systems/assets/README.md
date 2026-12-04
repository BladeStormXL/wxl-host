# engine/systems/assets (layer 3)

The game files, read by the engine for the x86 client (card 601: `Wow.exe` opens no archive any more).
Later here too: retail DB2, BLP decoding, caches, asynchronous reads on the I/O threads.

- Namespace `wxl::host::assets`, target `wxl-host-assets`. Depends on StormLib (`deps/StormLib.cmake`, private) and
  unordered_dense.
- Taken from OpenToundra's `Source/FileSystem` (same owner, `client-integration` worktree at `f523b39`).
  The OpenToundra Core tools it used are gathered in `include/wxl/host/assets/Core.hpp`, and its job scheduler is
  replaced by plain threads until the engine's own scheduler exists (card 600).

## What it does

`FileSystem::Mount(options, threads, log)` takes the client's `Data` folder and locale, plans the archive
chain in the order the 3.3.5a client uses (`ArchiveChain.hpp`; custom patch names `patch-<any>.MPQ`, as
wxl-engine-fixes `PatchArchives` makes the client see them), opens every source on several threads, and
merges their names into one immutable index. Afterwards, from any thread:

| Call | What |
|---|---|
| `Exists(path)` | whether the chain shows the path (a deletion marker hides it) |
| `Info(path)` | size, source, sector size, without reading |
| `Read(path)` / `ReadInto` | the whole file |
| `ReadRangeInto(path, offset, buffer)` | a range, costing only the sectors it touches |
| `ReadFromSource(source, path)` | one source only (the client's opens on an explicit archive) |
| `Enumerate(pattern, visit)` | every visible path matching a pattern |

Mount line on the test client (2026-11-14, 8 threads): `filesystem: mounted D:\World of
Warcraft\WarcraftXL\Data locale frFR: 41 sources [...], 337929 files (6433 deleted), index 36.2 MiB, 115 ms
(sources 93 on 8 threads, index 21)`.

## The client's file service

`ClientFiles` (`ClientFiles.hpp`, card 601) is the engine's side of Wow.exe's file layer: the client chooses its
archives and asks; the engine opens them, resolves every name as the client's SFile layer would, and reads. Its
parts share `src/Internal/ClientFilesState.hpp`:

| File | What |
|---|---|
| `src/ClientFiles.cpp` | the service: start, open files, reads, touches, closes |
| `src/ClientFilesChain.cpp` | the archive chain the client asks for, the archives opened ahead, the merged index |
| `src/ClientFilesLookup.cpp` | the client's lookup of a name (`System_SFile2::FindFile` 0x00424780, `OldFindFile` 0x00421CC0) |
| `src/ClientFilesDiagnosis.cpp` | what a name the client did not find is (the journal of missing names, card 631) |
| `src/Internal/DiskReads.cpp` | reads of loose files on disk (kept handles, unbuffered reads) |

The journal itself, the trace and the periodic lines of the file calls are in `engine/gateway` (`FilesGateway.cpp`,
`FilesMissingJournal.hpp`, `FilesTrace.hpp`, `FilesStats.cpp`).

## Tests

`wxl-host-assets-tests` (doctest): the chain order from listings, paths and patterns, small archives written by
the tests themselves (`tests/assets/TinyMpq.hpp`), hostile and randomly mutated archives (`WXL_HOST_FUZZ=<n>`
for more), range reads. With `WXL_HOST_TEST_DATA` set to one or more `Data` folders (`;` between them), the real
data is mounted and read, read only.
