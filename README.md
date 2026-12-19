# A8Pico-CPM

**CP/M 2.2 for the Atari 8-bit (800XL/XE) on the A8PicoCart.** The cartridge's RP2040 emulates the
Z80, the Atari is the terminal (screen and keyboard).

- 64K CP/M 2.2 with the original CCP and BDOS, on an emulated Z80 of about 11 MHz
- 80x24 characters on the normal Atari screen, no extra hardware
- 256 KB writable drive, stored on the cartridge
- File exchange with other computers through a normal folder on the cartridge
- Runs on the **unmodified** A8PicoCart MPE firmware (Mean Hamster Power Engine)

```
A8PICO-CPM  64K CP/M 2.2
A: read-only disk  B: 256K on the cartridge
C: read-only, shows the files in the folder /CPM/C

A>
```

> **Status (Dec 2026):** runs on real hardware (Atari 800XL, A8PicoCart with firmware 1.6.56),
> including WordStar 3.30. Other Atari models and firmware versions are untested.

> **Unofficial.** This project is not affiliated with or endorsed by Mean Hamster Software or
> the A8PicoCart authors. The interface was reconstructed for interoperability only; this
> repository contains no MHS code and no firmware images.

## Quick start

There is no ready-made package to download, so build it first. Requirements: LLVM `clang` + `ld.lld`
(ARM), [cc65](https://cc65.github.io/) (`ca65`/`ld65`) and Python 3 with the packages from
`requirements.txt` (in a virtual environment).

```sh
# macOS
brew install llvm lld cc65 python
python3 -m venv .venv
source .venv/bin/activate        # once per shell
python3 -m pip install -r requirements.txt

make LLVM=$(brew --prefix llvm)/bin/     # → build/A8CPM.MPE
```

The build downloads CP/M 2.2 (Digital Research) from the z80pack project. It is not part of this
repository and not covered by its license.

1. Back up the cartridge storage: CP/M writes its drive B: there.
2. Copy `build/A8CPM.MPE` to the root of the cartridge storage.
3. Open it from HamsterOS or the cartridge menu.
4. Try `DIR`, `STAT` or `TYPE README.TXT`. `SPEED` measures the emulation speed.

**Switch off only at the `A>` prompt**, when everything has been saved.

## Using CP/M

### Drives

| Drive | Contents |
|---|---|
| **A:** | Read-only disk in the package: the Digital Research tools (`PIP`, `STAT`, `ED`, `ASM`, `DDT`, …), `SPEED`, `EXPORT`, `CD` and all files from `disk/` |
| **B:** | 256 KB for your own files |
| **C:** | Read-only view of the normal files in the cartridge folder `/CPM/C` |

Writing to A: or C: gives "Bad Sector". Programs that save files or create temporary ones should work
on B:.

**B:** is stored in `/CPM/B/B00.DAT` to `B63.DAT` (4 KB each, created when needed). Changes are saved
whenever the CP/M prompt appears or a program waits for a key. To back up the disk, copy the folder
`/CPM/B`. If the firmware does not offer file services, B: is a 16 KB RAM disk and C: is not available.

### Exchanging files

Put files into `/CPM/C` on the cartridge (create the folder if it is missing). Only names in 8.3 format
are visible, at most 128 files and 8 MB per folder.

| Command | Effect |
|---|---|
| `DIR C:` | lists the files; programs can be started directly, e.g. `C:WS` |
| `PIP B:=C:NAME.EXT` | copies a file to B: (`PIP B:=C:*.*` copies all) |
| `EXPORT B:NAME.EXT` | copies a file from CP/M into the folder that C: shows. Wildcards are allowed, **existing files are replaced** |
| `CD` | shows the folder of C: and its subfolders |
| `CD NAME`, `CD ..`, `CD /` | into a subfolder, one up, back to `/CPM/C` |

`CD` and `EXPORT` are on drive A:, so type `A:CD` when another drive is selected.

### Keyboard

| Atari keys | CP/M program gets |
|---|---|
| Ctrl + cursor key | `^E` up, `^X` down, `^S` left, `^D` right (WordStar) |
| Option + `1`…`9`, `0` | F1–F10 as `Esc P` to `Esc Y` (F1–F4 as on the VT52) |
| Option + `,` `.` `-` `/` | `{` `}` `~` `` ` `` |
| Shift + Backspace | Delete (`7Fh`) |

### Terminal

Install programs for **Heath/Zenith H19** (also called H89) if possible, otherwise for VT52 or ADM-3A.
All codes are listed in [`engine/cpm.c`](engine/cpm.c).

### Problems

| Symptom | Reason |
|---|---|
| Red border | The engine does not answer |
| `DIR C:` shows `NO FILE` | The files are not directly in the selected folder (see `CD`) or have no 8.3 names |
| `Bdos Err On C: Select` | The folder cannot be read or the firmware has no file services |
| `Drive B: could not be saved!` | Writing to the cartridge storage failed, e.g. because it is full |
| Nothing works | Try the diagnostic package below |

## Diagnostic package

`build/A8HELLO.MPE` only tests the connection between the Atari and the engine. Install it like
`A8CPM.MPE`. You should see:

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

## Testing without hardware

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

A package consists of a custom RP2040 engine (`A8R1`) and a small 6502 client, bundled into an `.MPE`
file that the firmware loads like its own VMs. Once per frame the client asks the engine to run the Z80
for up to 12 ms and passes on the pressed key. The engine contains the Z80 core, the BIOS, the drives
and the terminal. It draws the text as a 320x192 bitmap, which the Atari displays straight from the
cartridge window.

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
Formats, loader checks, measured protocol, descriptor layout, firmware addresses and the CP/M internals
are in **[docs/SUMMARY.md](docs/SUMMARY.md)**; the C view is [`engine/a8mpe_abi.h`](engine/a8mpe_abi.h).

## Repository layout

```
engine/     cpm.c (BIOS, terminal, drives), z80.c, cartfile.c, hello.c   RP2040 side (C)
client/     cpm.s, client.s (hello)              Atari side (ca65), 8 KB cartridge images
cpm/        export.asm, cd.asm                   CP/M programs (8080 assembler)
disk/       files that are added to drive A:
tests/      z80_unit.c, z80_com.c                host tests for the Z80 core
tools/      packer, assembler, disk builder, validator, simulator, re/ (analysis tools)
docs/       SUMMARY.md                           technical documentation
.vscode/    build/check/sim tasks
```

## Ideas

- A larger drive B:
- Testing more CP/M programs
- An open-source host implementation for the stock (open) A8PicoCart firmware

## License

MIT — see [LICENSE](LICENSE). Firmware images and MHS packages (GGVM, Doom, …) must not be
committed to this repository.
