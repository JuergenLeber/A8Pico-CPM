/*
 * engine.ld — linker script for A8R1 engines (VM model, profile 2)
 *
 * Code image (.text/.rodata) is linked at address 0. The firmware places it
 * in flash at 0x10080200 (0x10080000 + 0x200 header) and patches all absolute
 * addresses through the A8R1 relocation table (kind 0).
 *
 * Globals (.data/.bss) form section 0, linked at its symbolic base
 * 0x01000000 (= 0x01000000 + index*0x20000, the "vtoken"). At runtime it is
 * at region[1].base + 0x2000 (kind 1). VM engines may only use region type 1,
 * offset 0x2000..0x4000, so at most 8 KB of globals. Large buffers belong in
 * the work RAM (desc->work_base, 80 KB).
 */
ENTRY(a8_entry)

MEMORY
{
    IMG (rx) : ORIGIN = 0x00000000, LENGTH = 256K
    S0  (rw) : ORIGIN = 0x01000000, LENGTH = 8K
}

SECTIONS
{
    .text : ALIGN(4)
    {
        *(.text.a8_entry)
        *(.text.a8_command)
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
    } > IMG

    .data : ALIGN(4)
    {
        *(.data*)
        . = ALIGN(4);
    } > S0

    .bss (NOLOAD) : ALIGN(4)
    {
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
    } > S0

    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
