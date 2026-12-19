# A8Pico-CPM

**CP/M for the Atari 8-bit (800XL/XE) via the A8PicoCart** — the Z80 is emulated on the
cartridge's RP2040, the Atari acts as terminal (screen and keyboard).

Packages built with this project run on the **unmodified** A8PicoCart MPE firmware
(Mean Hamster Power Engine): a custom RP2040 engine (`A8R1`) plus a small 6502 client,
bundled into an `.MPE` package that the firmware loads like its own VMs.

> **Status (Dec 2026):** CP/M 2.2 runs on real hardware (Atari 800XL + A8PicoCart, firmware
> 1.6.56) with an 80x24 terminal and a writable drive stored on the cartridge.

> **Unofficial.** This project is not affiliated with or endorsed by Mean Hamster Software or
> the A8PicoCart authors. The interface was reconstructed for interoperability only; this
> repository contains no MHS code and no firmware images.

## Quick start

Requirements: LLVM `clang` + `ld.lld` (ARM), [cc65](https://cc65.github.io/) (`ca65`/`ld65`),
Python 3 with the packages from `requirements.txt` (in a virtual environment).

```sh
# macOS
brew install llvm lld cc65 python
python3 -m venv .venv
source .venv/bin/activate        # once per shell
python3 -m pip install -r requirements.txt

make LLVM=$(brew --prefix llvm)/bin/     # → build/A8HELLO.MPE, build/A8CPM.MPE
```

Copy `build/A8HELLO.MPE` to the root of the cartridge's storage and open it from HamsterOS or the
cartridge menu. You should see:

```
A8PICO-CPM: A8R1 HELLO TEST V4
CMD 20  D500=02  A000=..  #01
MODE: VM (BANK $D501, DATA $D502)
...
HELLO FROM THE RP2040! THIS LINE CAME VIA $D502-$D57F. CALL #00000001
AND THIS ONE COMES FROM THE 8K PAGE IN THE CARTRIDGE WINDOW $A000-$BFFF ...
ENGINE RUNNING - READY FOR CP/M :-)
```

Press a key to switch between command `$20` (text) and `$21` (hex dump of the launch descriptor).

### CP/M package

`build/A8CPM.MPE` boots CP/M 2.2 (64K) on the RP2040. It has an 80x24 terminal and three drives:

- **A:** read-only disk in the cartridge with the Digital Research tools, `SPEED.COM` (measures the
  emulation speed) and all files from `disk/`. Writing to it gives "Bad Sector".
- **B:** 256 KB for your own files, stored on the cartridge in `/CPM/B/B00.DAT` to `B63.DAT` (4 KB
  each, created when needed). Changes are saved whenever the CP/M prompt appears or a program waits
  for a key, so switch off at the prompt. To back up the disk, copy the folder `/CPM/B`. If the
  firmware does not offer file services, B: is a 16 KB RAM disk instead.
- **C:** read-only view of the normal files in the cartridge folder `/CPM/C`, for exchanging files
  with other computers. Put files there and copy them with `PIP B:=C:NAME.EXT` (binary files:
  `[O]` at the end). `EXPORT B:NAME.EXT` copies files from CP/M into this folder; wildcards are
  allowed and existing files are replaced. Only files with 8.3 names are visible, at most 128 files
  and 8 MB per folder. `CD` shows the subfolders, `CD NAME` lets C: show one of them (`CD ..` one
  up, `CD /` back to `/CPM/C`); `EXPORT` writes to the selected folder. The folder is read again after every return to the CP/M prompt.

| Atari keys | CP/M program gets |
|---|---|
| Ctrl + cursor key | `^E` up, `^X` down, `^S` left, `^D` right (WordStar) |
| Option + `1`…`9`, `0` | F1–F10 as `Esc P` to `Esc Y` (F1–F4 as on the VT52) |
| Option + `,` `.` `-` `/` | `{` `}` `~` `` ` `` |
| Shift + Backspace | Delete (`7Fh`) |

The terminal understands the ADM-3A control codes and the escape sequences of the VT52 and the Heath/Zenith H19
(list in `engine/cpm.c`). Install programs for "Heath/Zenith H19" (H89) if possible, otherwise for
"VT52" or "ADM-3A". A red border means that the engine does
not answer.

The build downloads CP/M 2.2 (Digital Research) from the z80pack project. It is not part of this
repository and not covered by its license.

### Testing without hardware

Put the firmware UF2 into `firmware/` (the installer's `FIRMWARE.UPD` *is* a UF2 — just copy and
rename it to `firmware/A8PicoCart-MPE.uf2`). It is not part of this repository.

```sh
make check   # runs the firmware's own A8R1 validator (Unicorn) + an engine test run
make sim     # end-to-end simulation: 6502 client (py65) ↔ bus model ↔ ARM engine (Unicorn)
make sim-cpm # the same for the CP/M package, with commands typed on the simulated keyboard
make probe   # compatibility check of a new firmware version against the known interface

make test      # Z80 core unit tests (no firmware needed)
make -j2 zex   # ZEXDOC + ZEXALL on the host (downloads both, about 20 s)
```

## How it works (short version)

| Atari side | Meaning |
|---|---|
| `$D5E0–$D5EE` | 15 argument bytes |
| `$D5EF` | write command (own commands from `$20`; `$12–$15` are taken by the firmware) |
| `$D500` | `1` = busy, then the engine's status (`$02` = reply ready) |
| `$D501` | bank 0/1 of the new 8 KB page (alternates, double buffering) |
| `$D500+n` (write) | show bank n in the cartridge window; it does not switch by itself |
| `$D502–$D57F` | 126 bytes reply page |
| `$A000–$BFFF` | 8 KB reply page (cartridge window) |

The engine is a relocatable Thumb binary that the firmware writes to flash (`0x10080200`, XIP)
and calls once at start (`a8_entry`) and for every Atari command (`a8_command`).
Details: formats, all loader checks, measured protocol, descriptor layout, firmware addresses
and the CP/M roadmap are in **[docs/SUMMARY.md](docs/SUMMARY.md)**; the C view is
[`engine/a8mpe_abi.h`](engine/a8mpe_abi.h).

## Repository layout

```
engine/     cpm.c, cartfile.c, z80.c, hello.c, engine.ld, a8mpe_abi.h   RP2040 side (C, clang/lld)
tests/      z80_unit.c, z80_com.c                host tests for the Z80 core
client/     cpm.s, client.s (hello), client.cfg  Atari side (ca65), 8 KB cartridge images
tools/      a8pack.py, asm80.py, mkdisk.py, fwcheck.py, sim_client.py, fwprobe.py, re/ (analysis tools)
disk/       files that are added to drive A:
cpm/        export.asm, cd.asm                   CP/M programs (8080 assembler)
docs/       SUMMARY.md
.vscode/    build/check/sim tasks
```

## Roadmap

1. ✔ Package format, loader rules and protocol reconstructed; hello engine runs on hardware
2. ✔ Z80 core in the engine (64 KB Z80 RAM in the 80 KB work RAM), time slices driven by the client
3. ✔ CP/M BIOS: console via the 8 KB page (80×24 as a ready-made ANTIC bitmap), keyboard via arguments
4. ✔ Writable drive B: and the file exchange folder (drive C:) via the firmware's file services
5. Optionally: an open-source host implementation for the stock (open) A8PicoCart firmware

## License

MIT — see [LICENSE](LICENSE). Firmware images and MHS packages (GGVM, Doom, …) must not be
committed to this repository.
