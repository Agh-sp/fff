# Acknex Memory Diagnostics

Windows-only C++17 utility for authorized diagnostics of your own Acknex/3D GameStudio process. It enumerates readable committed memory and writes either concatenated raw bytes (`.bin`) or a simple record-based container (`.dmp`, **not** Microsoft's minidump format). It can limit selection to memory regions typed `MEM_IMAGE` overlapping enumerated EXE/DLL modules.

> Use only on software/processes you own or are explicitly authorized to test. This tool does not bypass protections, alter page protections, write to the target, or evade anti-cheat. A denied read is reported as an access failure; this alone does not prove anti-cheat intervention.

## Build

Build on Windows (the Linux sandbox cannot compile Windows API code):

```powershell
cmake -S . -B build -A Win32
cmake --build build --config Release
```

Use `-A Win32` for 32-bit Acknex targets (and a 32-bit toolchain); use `-A x64` for 64-bit. With MinGW, use a matching architecture toolchain and CMake generator. The process and dumper should have matching bitness for reliable module enumeration.

## Examples

```text
acknex-memdumper.exe --name Game.exe --out game.bin --scope all --max-mb 512
acknex-memdumper.exe --title "Game window" --out modules.dmp --scope modules --format dmp --probe --scan
```

Options: `--name EXE` or `--title SUBSTRING` (required); `--out FILE`; `--scope all|modules`; `--format raw|dmp`; `--max-mb N` (default 1024); `--probe` runs read-only OpenProcess/VirtualQueryEx/ReadProcessMemory checks first; `--scan` searches the resulting file for generic built-in heuristic fragments. Logs go to `acknex-memdumper.log` and stdout. Each selected region is logged with its address, size, protection, memory category (image/mapped/private), and overlapping enumerated module name when identifiable; failed reads include the failing address and Windows error code.

`raw` is a byte stream and does not retain addresses or skipped-page boundaries. `dmp` begins with an `ACKDMP1` header and then address/size/protection/type records followed by their bytes. Treat both outputs as sensitive: they may contain credentials or other private data. There is a hard per-run byte cap to reduce accidental large output.

## Signatures

`PatternScanner` is a reusable scanner for caller-provided byte patterns (`-1` wildcard). Its built-in examples are deliberately generic instruction fragments and produce false positives; they are not validated cheat signatures and cannot reliably identify speedhacks, wallhacks, aimbots, or memory editors. Replace them with signatures validated against your own builds and scan authorized offline data. A memory dump alone cannot establish that a cheat is present.

## Limitations

- Windows APIs, administrator rights, process bitness, protected pages and anti-cheat policy may affect access.
- The anti-cheat probe tests ordinary read/query access only. `VirtualProtectEx` is intentionally not called because changing target protections is intrusive and could destabilize the game.
- `.dmp` here is a custom container, not a Windows crash dump; raw output is not a faithful address-space image.
- Memory contents can change during reads. This is a diagnostic snapshot, not an atomic snapshot.
