# A8Pico-CPM — A8R1 engines + Atari clients -> A8CPM.MPE, A8HELLO.MPE (diagnostics)
#
#   make            builds build/A8CPM.MPE and build/A8HELLO.MPE
#   make check FW=path/A8PicoCart-MPE.uf2   checks with the firmware's own validator
#   make sim   FW=...                       end-to-end simulation (6502 + ARM)
#   make sim-cpm                            simulation of the CP/M package with typed input
#   make probe FW=...                       compatibility check of a new firmware version
#   make test                               Z80 core unit tests on the host
#   make -j2 zex                            ZEXDOC + ZEXALL on the host
#
# Toolchain: LLVM clang + ld.lld (ARM), cc65 (ca65/ld65), Python 3 (requirements.txt)
# macOS: brew install llvm lld cc65  ->  make LLVM=$(brew --prefix llvm)/bin/

LLVM   ?=
CC      = $(LLVM)clang
# Homebrew ships ld.lld in its own formula (lld), not in $(LLVM): fall back to PATH
LD      = $(or $(wildcard $(LLVM)ld.lld),ld.lld)
CA65   ?= ca65
LD65   ?= ld65
PY     ?= python3
FW     ?= firmware/A8PicoCart-MPE.uf2

B       = build
CFLAGS  = --target=thumbv6m-none-eabi -mcpu=cortex-m0plus -mthumb -Os \
          -ffreestanding -fno-builtin -nostdlib -fno-pic \
          -ffunction-sections -fdata-sections \
          -fno-unwind-tables -fno-asynchronous-unwind-tables \
          -Wall -Wextra -Iengine

all: $(B)/A8CPM.MPE $(B)/A8HELLO.MPE

$(B):
	mkdir -p $(B)

$(B)/hello.o: engine/hello.c engine/a8mpe_abi.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/hello.elf: $(B)/hello.o engine/engine.ld
	$(LD) -T engine/engine.ld --emit-relocs -Map $(B)/hello.map -o $@ $(B)/hello.o

$(B)/engine.a8r: $(B)/hello.elf tools/a8pack.py
	$(PY) tools/a8pack.py engine $< $@

$(B)/client.bin: client/client.s client/client.cfg | $(B)
	$(CA65) -o $(B)/client.o -l $(B)/client.lst client/client.s
	$(LD65) -C client/client.cfg -o $@ -m $(B)/client.map -Ln $(B)/client.lbl $(B)/client.o

# the CP/M engine: Z80 core (-O2, it is the hot loop) + BIOS/terminal
$(B)/cpm.o: engine/cpm.c engine/z80.h engine/font.h engine/cartfile.h engine/a8mpe_abi.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/cartfile.o: engine/cartfile.c engine/cartfile.h engine/a8mpe_abi.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/z80.o: engine/z80.c engine/z80.h | $(B)
	$(CC) $(CFLAGS) -O2 -c $< -o $@

# CP/M 2.2 (Digital Research) is downloaded, not part of this repo
CPMURL  = https://raw.githubusercontent.com/udo-munk/z80pack/master/cpmsim
CPMDIR  = $(B)/cpm22
CPMSUM_cpm.bin     = f347038cca279081054a7cbb218af2a7618da4ddaa43c7e578838143314b0c5b
CPMSUM_cpm22-1.dsk = 86ac7cb1bdd6bac05fe6299b50f94cb26a047022ce00135fbecf7bbc5d3303d2
DISKFILES = $(wildcard disk/*) $(B)/EXPORT.COM $(B)/CD.COM

$(B)/EXPORT.COM: cpm/export.asm
$(B)/CD.COM: cpm/cd.asm
$(B)/EXPORT.COM $(B)/CD.COM: tools/asm80.py | $(B)
	$(PY) tools/asm80.py $(filter %.asm,$^) $@

$(CPMDIR)/cpm.bin: CPMPATH = srccpm2/cpm.bin
$(CPMDIR)/cpm22-1.dsk: CPMPATH = disks/library/cpm22-1.dsk
$(CPMDIR)/cpm.bin $(CPMDIR)/cpm22-1.dsk:
	mkdir -p $(CPMDIR)
	curl -fsSL -o $@.tmp $(CPMURL)/$(CPMPATH)
	echo "$(CPMSUM_$(@F))  $@.tmp" | shasum -a 256 -c -
	mv $@.tmp $@

$(CPMDIR)/cpm22.sys: $(CPMDIR)/cpm.bin $(CPMDIR)/cpm22-1.dsk tools/mkdisk.py $(DISKFILES)
	$(PY) tools/mkdisk.py $(CPMDIR)/cpm.bin $(CPMDIR)/cpm22-1.dsk $@ $(CPMDIR)/diska.img --add $(DISKFILES)

$(B)/blobs.o: engine/blobs.s $(CPMDIR)/cpm22.sys
	$(CC) --target=thumbv6m-none-eabi -mcpu=cortex-m0plus -c -Wa,-I$(CPMDIR) $< -o $@

CPMOBJ = $(B)/cpm.o $(B)/cartfile.o $(B)/z80.o $(B)/blobs.o
$(B)/cpm.elf: $(CPMOBJ) engine/engine.ld
	$(LD) -T engine/engine.ld --emit-relocs -Map $(B)/cpm.map -o $@ $(CPMOBJ)

$(B)/cpm.a8r: $(B)/cpm.elf tools/a8pack.py
	$(PY) tools/a8pack.py engine $< $@

$(B)/cpm.bin: client/cpm.s client/client.cfg | $(B)
	$(CA65) -o $(B)/cpmc.o -l $(B)/cpmc.lst client/cpm.s
	$(LD65) -C client/client.cfg -o $@ -m $(B)/cpmc.map $(B)/cpmc.o

$(B)/A8CPM.MPE: $(B)/cpm.bin $(B)/cpm.a8r
	$(PY) tools/a8pack.py package $@ --client $(B)/cpm.bin --engine $(B)/cpm.a8r \
	    --id A8CPM --title "A8Pico-CPM (CP/M 2.2)"

$(B)/A8HELLO.MPE: $(B)/client.bin $(B)/engine.a8r
	$(PY) tools/a8pack.py package $@ --client $(B)/client.bin --engine $(B)/engine.a8r \
	    --id A8HELLO --title "A8Pico-CPM Hello (A8R1 test)"

check: $(B)/A8HELLO.MPE $(B)/A8CPM.MPE
	$(PY) tools/fwcheck.py $(FW) $(B)/A8HELLO.MPE --run
	$(PY) tools/fwcheck.py $(FW) $(B)/A8CPM.MPE

sim: $(B)/A8HELLO.MPE
	$(PY) tools/sim_client.py $(FW) $(B)/A8HELLO.MPE --mode vm --keys 1

sim-cpm: $(B)/A8CPM.MPE
	$(PY) tools/sim_client.py $(FW) $(B)/A8CPM.MPE --type "dir b:\n\ppip b:=a:readme.txt\n\p\ptype b:readme.txt\n\p" --expect "PIP B:=A:README.TXT   copies a file"

probe: $(B)/A8HELLO.MPE
	$(PY) tools/fwprobe.py $(FW) $(B)/A8HELLO.MPE

# Z80 core on the host. ZEXDOC/ZEXALL (GPL, not part of this repo) are downloaded.
HOSTCC ?= cc
HOSTCFLAGS = -O2 -Wall -Wextra -Iengine
ZEXURL  = https://raw.githubusercontent.com/superzazu/z80/master/roms
ZEXSUM_zexdoc = 10b7c3972ff6765712ed160e5bd8750e4a13642f62b75711e062ef06a7f2f7b5
ZEXSUM_zexall = af7e5d86146d390a68440fb85668648f14a648602da29a1816d2ef11459411ae

$(B)/z80_unit $(B)/z80_com: $(B)/%: tests/%.c engine/z80.c engine/z80.h | $(B)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ $< engine/z80.c

$(B)/%.com: | $(B)
	curl -fsSL -o $@.tmp $(ZEXURL)/$*.cim
	echo "$(ZEXSUM_$*)  $@.tmp" | shasum -a 256 -c -
	mv $@.tmp $@

test: $(B)/z80_unit
	$(B)/z80_unit

# full instruction test, about 20 s per suite: make -j2 zex
zex: zexdoc zexall
zexdoc zexall: %: $(B)/z80_com $(B)/%.com
	$(B)/z80_com $(B)/$*.com > $(B)/$*.log || { cat $(B)/$*.log; exit 1; }
	@tail -1 $(B)/$*.log | sed 's/^/$*: /'

clean:
	rm -rf $(B)

.PHONY: all check sim sim-cpm probe test zex zexdoc zexall clean
.PRECIOUS: $(B)/%.com
