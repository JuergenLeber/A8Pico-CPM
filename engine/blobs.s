@ blobs.s — CP/M system and drive A: (made by tools/mkdisk.py) as read-only data
        .section .rodata.blobs, "a"
        .balign 4
        .global cpm_sys, disk_a, disk_a_end
cpm_sys:
        .incbin "cpm22.sys"
disk_a:
        .incbin "diska.img"
disk_a_end:
        .balign 4
