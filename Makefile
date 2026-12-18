# A8Pico-CPM — A8R1 hello engine + Atari client -> A8HELLO.MPE
#
#   make            builds build/A8HELLO.MPE
#   make check FW=path/A8PicoCart-MPE.uf2   checks with the firmware's own validator
#   make sim   FW=...                       end-to-end simulation (6502 + ARM)
#   make probe FW=...                       compatibility check of a new firmware version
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

all: $(B)/A8HELLO.MPE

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

$(B)/A8HELLO.MPE: $(B)/client.bin $(B)/engine.a8r
	$(PY) tools/a8pack.py package $@ --client $(B)/client.bin --engine $(B)/engine.a8r \
	    --id A8HELLO --title "A8Pico-CPM Hello (A8R1 test)"

check: $(B)/A8HELLO.MPE
	$(PY) tools/fwcheck.py $(FW) $(B)/A8HELLO.MPE --run

sim: $(B)/A8HELLO.MPE
	$(PY) tools/sim_client.py $(FW) $(B)/A8HELLO.MPE --mode vm --keys 1

probe: $(B)/A8HELLO.MPE
	$(PY) tools/fwprobe.py $(FW) $(B)/A8HELLO.MPE

clean:
	rm -rf $(B)

.PHONY: all check sim probe clean
