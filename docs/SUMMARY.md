# A8Pico-CPM: custom RP2040 engines (A8R1) for the A8PicoCart — status and technical summary

As of: 2026-12-19 · Firmware: **A8PicoCart MPE 1.6.56** (tested on hardware), analysis also covers 1.6.39
Goal: CP/M (Z80 emulation on the RP2040) as a package that runs on the **unmodified** MHS firmware.
Milestone reached: **the hello engine runs on the real cartridge** and exchanges data with the Atari client.

---

## 1. Status

| Check | Result |
|---|---|
| Hardware test Atari 800XL + A8PicoCart, firmware 1.6.56 | ✔ package loads, engine starts, commands `$20/$21` return text and descriptor dump; init command `$22` (V4) makes the 8 KB page visible from the first screen |
| Original firmware validator under Unicorn | 1.6.39 (`0x1000ABD4`) and 1.6.56 (`0x1000FE14`): GGVM ✔, Tritari ✔, A8HELLO ✔, corrupted byte ✘ |
| Simulation 6502 client ↔ bus model ↔ ARM engine | ✔ adjusted to the hardware measurements |
| 1.6.39 ↔ 1.6.56 | format, loader, handler call and bus loop unchanged; descriptor 0xB4 instead of 0xAC bytes, bus interface 0x20 instead of 0x1C (both only appended) |

## 2. Project layout

```
A8Pico-CPM/
├── Makefile                 make | make check | make sim | make probe | make clean   (FW=… for the firmware UF2)
├── requirements.txt         pyelftools, unicorn, py65, capstone
├── engine/
│   ├── hello.c              hello engine V4 (entry + command handler)
│   ├── engine.ld            linker script (image @0, globals @0x01000000)
│   ├── cpm.c                CP/M engine: time slices, BIOS, disks, 80x24 terminal
│   ├── font.h               4x8 character set
│   ├── cartfile.c, .h       files on the cartridge storage (services table)
│   ├── blobs.s              includes CCP/BDOS and drive A: from build/cpm22
│   ├── z80.c, z80.h         Z80 core, no RP2040 dependencies
│   └── a8mpe_abi.h          interface (rev. 5, fields marked confirmed/likely/open)
├── tests/                   host tests for the Z80 core (make test, make zex)
├── client/
│   ├── cpm.s                client for cpm.c: display from $A000, keyboard, $30 once per frame
│   ├── client.s             Atari client (ca65), 8 KB cartridge, runs from RAM at $2000, OS off
│   └── client.cfg           ld65 layout
├── tools/
│   ├── asm80.py             small 8080 assembler for cpm/export.asm (EXPORT.COM)
│   ├── mkdisk.py            CP/M system file and drive A: from the z80pack downloads + disk/
│   ├── a8pack.py            ELF → A8R1 → A8P1, `info` with all loader checks
│   ├── fwcheck.py           firmware's own validator (located automatically) + engine test run
│   ├── sim_client.py        end-to-end simulation 6502 + ARM with the measured protocol
│   ├── simfs.py             simulated storage below the real service functions
│   ├── fwprobe.py           compatibility check for new firmware versions
│   └── re/                  analysis tools (UF2, disassembly, xrefs, A8P1 unpacker, 6502 disassembler)
├── docs/SUMMARY.md          this document
├── firmware/                put the MHS UF2 here (not in the repo). FIRMWARE.UPD from the installer IS a UF2.
└── .vscode/                 tasks (build/check/sim), settings, extension recommendations
```

## 3. Toolchain (macOS)

```sh
brew install llvm lld cc65 python
python3 -m pip install -r requirements.txt
cp …/FIRMWARE.UPD firmware/A8PicoCart-MPE.uf2
make LLVM=$(brew --prefix llvm)/bin/     # → build/A8HELLO.MPE
make check    # firmware validator + engine run
make sim      # simulated Atari screen
make probe    # check a new firmware against the reconstructed interface
```

Apple clang ships without `ld.lld`, so use LLVM from Homebrew. The toolchain has been tested on Linux (clang/lld 18, cc65 2.19).

## 4. Formats (verified)

All checksums are plain **CRC32 (zlib)**.

**A8P1 (package, `.MPE`):** header 0x80 (magic, version 1, file size, `crc32(file[0x80:])`, header size, entry count, entry size 0x80); fields +0x1C…+0x2C see below (**VM packages: `1, 0, 0xFFFFFFFF, 0, 2`** like GGVM/Tritari); +0x30 header CRC (field = 0); +0x40 ID; +0x58 menu title. Directory entries of 0x80 bytes: name[64], flags, size, offset, size, CRC32. Contents: `client.bin` (8 KB) + `engine.a8r`, optionally `resources.bin`.

| Field | Meaning (from the 1.6.56 header parser `0x1000F798`) |
|---|---|
| +0x1C, +0x20, +0x24 | directory index of engine, client and resources (`0xFFFFFFFF` = no resources). All different and below the entry count (1–16) |
| +0x28 | flags, copied to `desc+0x08`: bit 0 = Doom model, bit 4 = bus interface `desc+0xA8` (only as `0x11` with profile 1). Bits 1–3 are open |
| +0x2C | profile 0–2, copied to `desc+0x0C` |
| +0x34 | 0 or the 4-character name of a package needed in `/SYS` (likely) |

Resources do not depend on the profile: `1, 0, 2, 0, 2` (VM package with `resources.bin`) passes the header checks, but has not been tried on hardware. The engine reads them with `desc+0x18`, their size is in `desc+0x14`. The CP/M developer kit of the MPE developer uses `1, 0, 2, 0, 1`.

**A8R1 (engine):** header 0x200 | code image | section init data (each rounded up to 4 bytes) | relocations (8 bytes each).
- +0x18 entry, +0x1C command handler **or** +0x20 init (exactly one of them ≠ 0), +0x30 flags = 0 (VM model), +0x34 header CRC, +0x0C CRC32 over `file[0x200:]`
- VM model: only region type 1, offset 0x2000…0x4000, i.e. **at most 8 KB of globals**. Large buffers (e.g. 64 KB Z80 RAM) go into `desc->work_base` (80 KB).
- Relocation: `where = kind<<24 | offset`, `target = kind<<24 | addend` (kind 0 = code, n = section n−1), strictly ascending; the word in the file = addend.
- Runtime: code in flash at **0x10080200** (XIP), globals at region 1 + 0x2000 (1.6.56: `0x20005BC0`).

## 5. Protocol Atari ↔ engine (measured on hardware, 1.6.56)

```
Atari client (RAM, OS off)                 Firmware                              Engine (RP2040)
──────────────────────────                 ────────                              ───────────────
                                           load, validate, flash package  ──►    a8_entry(desc) → 1
STA $D5E0..$D5EE   arguments (15 B)
STA $D5EF          command ($20…)   ──►    $D500 := 1 (busy)              ──►    a8_command(cmd, args, page8k, page, 0)
LDA $D500 until ≠ 1                 ◄──    status 02: page → $D501..,     ◄──    return 0x02
                                           $D501 := bank, 8K → $A000
LDA $D502..$D57F   126-byte reply
LDX $D501 / STA $D500,X   show the new bank at $A000
LDA $A000..$BFFF   8 KB reply
```

| Element | Meaning |
|---|---|
| `$D5E0–$D5EE` | 15 argument bytes → `args` (r1) |
| `$D5EF` | command → `cmd` (r0). **`$12–$15` are intercepted by the firmware**, so use own commands from `$20` |
| `$D500` | `1` = busy, then the engine's return value |
| `$D501` | bank of the latest status-02 reply: 1, 0, 1, … (double buffering) |
| write to `$D500+n` (n < `$80`) | cartridge window = bank n (any value; 1 = bank 1, all others = bank 0). **The window never switches by itself** |
| write to `$D580–$D5DF` | cartridge window off |
| `$D502–$D57F` | `page[2..0x7F]` (r3), 126 bytes |
| `$D580–$D5FF` | a different 1 KB buffer (`desc+0x60`), sub-bank via `$D5EC & 7` (use still open) |
| `$A000–$BFFF` | 8 KB page (r2) of the selected bank. Bank 0 is selected at the start and holds `client.bin`; the first reply goes to bank 1. The hello client never selects a bank, so it sends `$22` (init) at startup and then sees every second page |

Rules for engines:
- **`page` (r3) lives on the firmware's stack: write at most 256 bytes!** (The V2 diagnostic wrote 1 KB, which overwrote the stack and swallowed the first command.)
- Status `0x02` = "reply ready" (copy + bank switch). Other values only set `$D500`. `0x01` is reserved, `0x88` = unknown command.
- The client must run from RAM and switch off the OS ROM, because the cartridge window changes during a command.

Descriptor as measured (1.6.56): version 1, size 0xB4, profile 2, `work_base 0x2000A220` (80 KB), regions `0x2000A220/0x14000`, `0x20003BC0/0x6000`, `0x2003C86C/0x2004`, `0x2003E898/0xF00`, `0x2002C6B0/0xF000`, `atari_in 0x2003C480`, `d5xx 0x2003BF80`, `buf60 0x2003C080`, `cart_buf 0x20028220`, VM interface `0x20003B8C`. All fields are in `a8mpe_abi.h`.

From the 1.6.56 disassembly: the 8 KB pages (r2) are at `work_base + (bank + 14) * 0x2000`, i.e. `0x20026220` (bank 0) and `0x20028220` (bank 1). They lie **outside** the 80 KB work RAM, which ends at `0x2001E220`, so 64 KB of Z80 RAM plus 16 KB for the engine fit. The firmware sets the system clock to 250 MHz.

Firmware addresses 1.6.56: validator `0x1000FE14`, descriptor builder `0x1001306C`, runtime loops `0x10015B02`/`0x1003FFD2`, bus loop `0x1003FCD8`, firmware command filter `0x10011E6C`.
SWD breakpoints (1.6.56): `0x10015CB0`/`0x10040278` (engine entry) and `0x10015C1E`/`0x100400EA` (handler call).

### File services (`desc+0xA4`, from the 1.6.56 disassembly)

Own files can be read and written with absolute paths (`/SYS` and some system files are protected). Signatures and error codes are in `a8mpe_abi.h`, the wrapper is `engine/cartfile.c`.

- `+0x10` list_dir(path, start, entries, max ≤ 16): entries of 0x68 bytes (name, size, folder flag), returns their number. Gives the long name, not the 8.3 alias. A name of more than 94 characters ends the listing with -3
- `+0x18` stat(path, entry)
- `+0x14` read(path, offset, buffer, length ≤ 4096), `+0x2C` mkdir, `+0x30` remove, `+0x34` rename
- `+0x1C` create, `+0x20` write, `+0x24` commit, `+0x28` abort: a file is always written as a whole. The old one is replaced only after commit has read the new one back and compared the CRC32
- Other files can be read while a write is open (the firmware allows this explicitly); listing a folder then returns -5
- Available to VM packages from `a8_entry` (read) or the first command (write) on. A mapping via `open_map()` blocks them

## 6. Testing on the cartridge

1. Copy `build/A8HELLO.MPE` to the root of the cartridge storage and open it from HamsterOS or the menu.
2. Expected after start (command `$20`):
   - `D500=02`, lines 6–7: "HELLO FROM THE RP2040! THIS LINE CAME VIA $D502-$D57F…"
   - lines 10–13: "AND THIS ONE COMES FROM THE 8K PAGE…" and "ENGINE RUNNING - READY FOR CP/M :-)"
3. Any key: `$21` shows the descriptor as hex; next key back to `$20`, the call number increases.

| Symptom | Meaning |
|---|---|
| Hearts instead of text | zero bytes — the data doesn't arrive at that address |
| `$A000` lines show client code (`` `xX"…``) or only every second update is visible | the client does not select the bank from `$D501` |
| Status 89 | handler got no page → wrong profile; check A8P1 field +0x2C |
| Command has no effect | number is intercepted by the firmware (`$12–$15`) |

## 7. Open questions

- Exact differences between the profiles 0/1/2 (A8P1 +0x2C, in RAM at `0x2003C664`) and A8P1 flag bits 1–3
- The 1 KB buffer at `$D580` (`desc+0x60`): who fills it, and can the engine write it directly? (candidate for an extra 8 × 128 bytes)
- 5th handler argument
- Remaining functions of the services table (`0x38`–`0x74`)
- VM interface `desc+0x78`: `open_map(path, &blocks)` opens a file and returns 512-byte blocks straight from flash. `+0x1C/+0x20/+0x24` write the shared work file `/SYS/MPEWORK.BIN` (begin, write, finish)
- Whether globals are zeroed at start (the engine initialises them itself)
- On every new firmware, run `make probe FW=…` first; the addresses in this document are for 1.6.56

## 8. Road to CP/M

1. **Z80 core:** done, `engine/z80.c` (own instruction-level core, about 5 KB of Thumb code). Passes ZEXDOC, ZEXALL (`make -j2 zex`) and the unit tests (`make test`). Estimate without flash cache misses: equivalent to a Z80 at about 20 MHz while it runs. 64 KB Z80 RAM go into `desc->work_base`.
   **Z80 console:** runs on hardware (800XL, 1.6.56): **18.7 MHz Z80 equivalent while running, 11.4 MHz overall**. `A8CPM.MPE` = `engine/cpm.c` + `client/cpm.s`:
   - `$31` RESET = cold start; `$30` RUN = one slice of up to 12 ms, `$D5E0` = ASCII key or `$81`–`$8A` for F1–F10 (Option + 1…0; the engine sends `Esc P`…`Esc Y`), `$D5E1` = key sequence number
   - status `$02` = new screen, `$00` = unchanged, no page switch
   - screen: 80x24 characters of 4x8 pixels as an ANTIC F bitmap, 40 bytes per line. Lines 0–101 at `$A000`, lines 102–191 at `$B000` (ANTIC cannot cross a 4 KB boundary). The engine redraws the whole bitmap for every new screen. Confirmed on hardware
   - BIOS at `FA00h`: JP table as in CP/M 2.2, each target is `OUT (function),A` / `RET`. CONIN without a key ends the slice and is repeated in the next one
   - Display straight from `$A000`, keyboard and echo confirmed on hardware. The client switches banks in the vertical blank
   **CP/M 2.2:** runs on hardware (800XL, 1.6.56): DIR, STAT, TYPE, PIP, SPEED.
   - original CCP `E400h` and BDOS `EC06h`; a warm start reloads both from flash
   - A: and B: 1 KB blocks, 64 sectors per track, 64 (A:) or 128 (B:) directory entries, no skew
   - A: = image in the engine (flash, read-only; a write returns a BIOS error). The 1.6.56 validator accepts engines of 384 KB, but not 512 KB
   - B: = 256 KB in 64 files `/CPM/B/B00.DAT`–`B63.DAT` of 4 KB (chunk n = bytes n × 4096 of the disk; a missing file = empty), 4 chunks cached at `work_base + 0x10000`. Saved at every warm start, after 25 slices of waiting for a key, and when the cache is full; the directory (chunk 0) last. Confirmed on hardware. Fallback without services: 16 KB RAM disk
   - C: = read-only view of `/CPM/C`. The directory is made up from the folder when the BDOS logs the drive in (SELDSK with E bit 0 = 0, i.e. after every warm start). 2048 blocks of 4 KB (EXM 1), the first 3 hold 384 directory entries; every file occupies consecutive blocks, which go through the same cache as B:. The last record is filled with 1Ah
   - `EXPORT.COM` (`cpm/export.asm`) writes to `/CPM/C` via port 41h: C = 1 begin, 2 next 128 bytes, 3 end. Trailing 1Ah bytes of the last record are left out. B: is saved first, because nothing else can be written while the file is open; a warm start cancels an unfinished export. `CD.COM` (C = 4, DE = command line) selects the folder of C: below `/CPM/C`; a cold start goes back to it. C: is confirmed on hardware (WordStar 3.30 runs from it); CD and EXPORT are simulated with the real service code of 1.6.56, hardware test pending
2. **Time slices:** the client periodically (e.g. per VBI) sends a `$30 RUN` command; the Z80 runs n cycles per call and returns:
   - `$D502…`: status bytes (output pending, cursor, drive activity)
   - `$A000` (8 KB): the screen (80×24 = 1920 bytes of text, or a ready-made ANTIC F bitmap of 7680 bytes that the client only has to display) or an output buffer

   Later: check whether `desc+0x74` (TIMER_IRQ_3) can keep the Z80 running without the Atari's clock.
3. **BIOS:** CONIN gets key codes via the arguments `$D5E0…`; CONOUT writes into a terminal buffer (ADM-3A, VT52, Heath/Zenith H19) in the engine; the engine renders, the Atari only displays.
4. **Drives:** done, see CP/M 2.2 above.
5. **Client:** 80 columns via ANTIC F (320×192) straight from the cartridge window or from a RAM copy; CP/M keyboard mapping.

## 9. Legal

The header file and tools only describe the interface (interoperability, cf. §69e UrhG / Art. 6 of Directive 2009/24/EC) and contain no MHS code. Do not commit firmware UF2s or MHS packages to the repository. Check the MHS EULA before publishing. This is not legal advice.
