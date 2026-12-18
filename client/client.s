; client.s — Atari client for the A8R1 hello engine (A8Pico-CPM, ca65)
;
; 8 KB cartridge image (client.bin). The firmware shows it at $A000-$BFFF.
; Init ($A000) = RTS, start ($A001): copies the RAM code to $2000, switches off
; the OS ROM (like GGVM, because the cartridge window changes during commands)
; and runs entirely from RAM.
;
; Protocol (VM model, from firmware 1.6.39):
;   $D5E0-$D5EE  arguments (15 bytes)
;   $D5EF        write command byte (!= 0) -> firmware calls the engine
;   $D500        status: 1 = busy, otherwise return value of the engine
;   $D580-$D5FF  reply page (bank = $D5EC & 7)
;   Fallback mode (if the firmware runs the package without $D5xx mirror):
;   status in $A000, data from $A000.
;
; Keys: any key = next command (alternately $10 HELLO and $11 DESC).

        .setcpu "6502"
        .import __CODE_LOAD__, __CODE_RUN__

; ---- hardware
COLPF1  = $D017
COLPF2  = $D018
COLBK   = $D01A
CONSOL  = $D01F
KBCODE  = $D209
SKCTL   = $D20F
SKSTAT  = $D20F
IRQEN   = $D20E
PORTB   = $D301
DMACTL  = $D400
DLISTL  = $D402
DLISTH  = $D403
CHBASE  = $D409
NMIEN   = $D40E
NMIRES  = $D40F

D5ARGS  = $D5E0
D5CMD   = $D5EF
D5STAT  = $D500
D5PAGE  = $D580
D5DATA  = $D502          ; reply data (126 bytes) with status 2
CARTWIN = $A000

; ---- RAM layout
FONT    = $7800         ; copy of the OS character set
SCREEN  = $7400         ; 40x24 = 960 bytes
DLIST   = $7000

; ---- zero page
ptr     = $80           ; 2 bytes: screen pointer
src     = $82           ; 2 bytes: data source
frame   = $84           ; frame counter (NMI)
cmd     = $85
st_d5   = $86
st_a0   = $87
mode    = $88           ; 0 = VM ($D5xx), 1 = fallback ($A000), 2 = unknown
tmp     = $89
row     = $8A
col     = $8B
ncalls  = $8C

BUF     = $0600         ; 128 bytes reply copy

; =====================================================================
        .segment "BOOT"         ; runs at $A000 straight from the cartridge window
init:   rts                     ; $A000: init vector
start:  sei                     ; $A001: start vector
        cld
        ldx #0
@cp:    .repeat 8, I
        lda __CODE_LOAD__ + I*256,x
        sta __CODE_RUN__ + I*256,x
        .endrepeat
        inx
        bne @cp
        jmp main

; =====================================================================
        .segment "CODE"         ; runs at $2000
main:   sei
        cld
        ldx #$FF
        txs
        lda #0
        sta NMIEN
        sta DMACTL
        ; copy character set from the OS ROM ($E000) before switching it off
        ldx #0
@font:  .repeat 4, I
        lda $E000 + I*256,x
        sta FONT + I*256,x
        .endrepeat
        inx
        bne @font
        ; OS ROM off (bit0=0), BASIC off (bit1=1)
        lda PORTB
        and #$FE
        ora #$02
        sta PORTB
        ; own vectors
        lda #<nmi
        sta $FFFA
        lda #>nmi
        sta $FFFB
        lda #<irq
        sta $FFFE
        lda #>irq
        sta $FFFF
        ; keyboard scan on, no POKEY IRQs
        lda #0
        sta IRQEN
        lda #3
        sta SKCTL
        ; display list + screen
        jsr build_dl
        jsr cls
        lda #<DLIST
        sta DLISTL
        lda #>DLIST
        sta DLISTH
        lda #>FONT
        sta CHBASE
        lda #$0E
        sta COLPF1
        lda #$84
        sta COLPF2
        lda #$00
        sta COLBK
        lda #$22                ; normal playfield, DL DMA
        sta DMACTL
        lda #0
        sta frame
        sta ncalls
        lda #$40                ; VBI NMI on
        sta NMIEN
        cli

        ldx #0
        ldy #0
        lda #<txt_title
        ldx #>txt_title
        ldy #0
        jsr print_line

        ; Init: the first status-2 reply only switches the firmware into
        ; reply mode; only after that does $A000 show the 8 KB page
        lda #$22
        sta cmd
        jsr send_cmd
        lda #0
        sta ncalls
        lda #$20
        sta cmd
loop:   jsr send_cmd
        jsr show_status
        lda cmd
        cmp #$21
        beq @desc
        jsr show_v3
        jmp @next
@desc:  jsr show_hex
@next:  jsr wait_key
        lda cmd                 ; $20 <-> $21
        eor #$01
        sta cmd
        jmp loop

; ---------------------------------------------------------------------
; send command and wait for the reply
send_cmd:
        inc ncalls
        lda #0
        ldx #14
@clr:   sta D5ARGS,x
        dex
        bpl @clr
        lda cmd
        sta D5CMD
        ; wait up to ~2 s for $D500 != 1 (VM mode)
        ldx #120
@w:     lda D5STAT
        cmp #1
        bne @maybe
@tick:  lda frame
@f:     cmp frame
        beq @f
        dex
        bne @w
        jmp @eval
@maybe: ; short double read against open bus
        lda D5STAT
        cmp #1
        beq @tick
@eval:  lda D5STAT
        sta st_d5
        lda CARTWIN
        sta st_a0
        ; mode detection: known status values 2, $88, $89
        lda st_d5
        jsr is_status
        bcc @vm
        lda st_a0
        jsr is_status
        bcc @fb
        lda #2
        sta mode
        bne @copyd5
@vm:    lda #0
        sta mode
@copyd5:
        lda #<D5DATA
        sta src
        lda #>D5DATA
        sta src+1
        jmp @copy
@fb:    lda #1
        sta mode
        lda #<CARTWIN
        sta src
        lda #>CARTWIN
        sta src+1
@copy:  ldy #127
@c:     lda (src),y
        sta BUF,y
        dey
        bpl @c
        rts

; C=0 if A is a known status value ($00, $02, $88, $89)
is_status:
        cmp #$00
        beq @y
        cmp #$02
        beq @y
        cmp #$88
        beq @y
        cmp #$89
        beq @y
        sec
        rts
@y:     clc
        rts

; ---------------------------------------------------------------------
show_status:
        ; line 2: "CMD xx  $D500=xx  $A000=xx  #xx"
        lda #2
        jsr line_ptr
        ldy #0
        lda #<txt_cmd
        ldx #>txt_cmd
        jsr put_str_y
        lda cmd
        jsr put_hex_y
        lda #<txt_d5
        ldx #>txt_d5
        jsr put_str_y
        lda st_d5
        jsr put_hex_y
        lda #<txt_a0
        ldx #>txt_a0
        jsr put_str_y
        lda st_a0
        jsr put_hex_y
        lda #<txt_n
        ldx #>txt_n
        jsr put_str_y
        lda ncalls
        jsr put_hex_y
        ; line 3: mode
        lda #3
        jsr line_ptr
        ldy #0
        ldx mode
        lda mode_lo,x
        pha
        lda mode_hi,x
        tax
        pla
        jsr put_str_y
        rts

; 128 bytes of ASCII as 4 lines of 32 characters (lines 5-8), rest of the lines empty
show_text:
        jsr clear_body
        lda #0
        sta tmp                 ; buffer offset
        lda #5
        sta row
@ln:    lda row
        jsr line_ptr
        ldy #0
@ch:    ldx tmp
        lda BUF,x
        jsr ascii2int
        sta (ptr),y
        inc tmp
        iny
        cpy #32
        bne @ch
        inc row
        lda row
        cmp #9
        bne @ln
        rts

; V3: line 4 = $D500-$D50B hex, lines 6-8 = $D502.. (120 characters),
; lines 10-13 = $A000.. (160 characters)
show_v3:
        jsr clear_body
        jsr d5_line
        jmp v3_text

; line 4: $D500-$D50B as hex
d5_line:
        lda #4
        jsr line_ptr
        ldy #0
        lda #<txt_d5h
        ldx #>txt_d5h
        jsr put_str_y
        ldx #0
@h:     stx col
        lda D5STAT,x
        jsr put_hex_y
        iny
        ldx col
        inx
        cpx #12
        bne @h
        rts

v3_text:
        lda #0
        sta tmp
        lda #6
        sta row
@l1:    lda row
        jsr line_ptr
        ldy #0
@c1:    ldx tmp
        lda BUF,x
        jsr ascii2int
        sta (ptr),y
        inc tmp
        iny
        cpy #40
        bne @c1
        inc row
        lda row
        cmp #9
        bne @l1
        lda #0
        sta tmp
        lda #10
        sta row
@l2:    lda row
        jsr line_ptr
        ldy #0
@c2:    ldx tmp
        lda CARTWIN,x
        jsr ascii2int
        sta (ptr),y
        inc tmp
        iny
        cpy #40
        bne @c2
        inc row
        lda row
        cmp #14
        bne @l2
        rts

; 128 bytes as hex, 8 bytes per line (lines 5-20)
show_hex:
        jsr clear_body
        jsr d5_line
        lda #0
        sta tmp
        lda #5
        sta row
@ln:    lda row
        jsr line_ptr
        ldy #0
        lda tmp                 ; offset
        jsr put_hex_y
        lda #$1A                ; ':'
        sta (ptr),y
        iny
@b:     iny
        ldx tmp
        lda BUF,x
        jsr put_hex_y
        inc tmp
        lda tmp
        and #7
        bne @b
        inc row
        lda row
        cmp #21
        bne @ln
        rts

clear_body:
        lda #5
        sta row
@l:     lda row
        jsr line_ptr
        lda #0
        ldy #39
@c:     sta (ptr),y
        dey
        bpl @c
        inc row
        lda row
        cmp #24
        bne @l
        rts

; ---------------------------------------------------------------------
; wait for a key (press + release)
wait_key:
        lda #22
        jsr line_ptr
        ldy #0
        lda #<txt_key
        ldx #>txt_key
        jsr put_str_y
@dn:    lda SKSTAT
        and #$04
        bne @dn
@up:    lda SKSTAT
        and #$04
        beq @up
        rts

; ---------------------------------------------------------------------
; helpers
; A = line -> ptr = SCREEN + 40*A
line_ptr:
        tax
        lda #<SCREEN
        sta ptr
        lda #>SCREEN
        sta ptr+1
@l:     cpx #0
        beq @d
        clc
        lda ptr
        adc #40
        sta ptr
        bcc @n
        inc ptr+1
@n:     dex
        jmp @l
@d:     rts

; A/X = string (ASCII, 0-terminated) -> at (ptr),y, Y advances
put_str_y:
        sta src
        stx src+1
        sty col
        ldy #0
@l:     lda (src),y
        beq @e
        jsr ascii2int
        sty tmp+0               ; temporarily: string index
        ldy col
        sta (ptr),y
        inc col
        ldy tmp+0
        iny
        bne @l
@e:     ldy col
        rts

; A as two hex digits at (ptr),y, Y += 2
put_hex_y:
        pha
        lsr
        lsr
        lsr
        lsr
        tax
        lda hexdig,x
        sta (ptr),y
        iny
        pla
        and #$0F
        tax
        lda hexdig,x
        sta (ptr),y
        iny
        rts

; print a line: A/X = string, Y = line
print_line:
        pha
        txa
        pha
        tya
        jsr line_ptr
        pla
        tax
        pla
        ldy #0
        jmp put_str_y

; ASCII -> ANTIC internal code
ascii2int:
        and #$7F
        cmp #$20
        bcs @a
        ora #$40                ; $00-$1F -> $40-$5F
        rts
@a:     cmp #$60
        bcs @b
        sec
        sbc #$20                ; $20-$5F -> $00-$3F
@b:     rts

cls:    lda #<SCREEN
        sta ptr
        lda #>SCREEN
        sta ptr+1
        ldx #4
        ldy #0
        tya
@l:     sta (ptr),y
        iny
        bne @l
        inc ptr+1
        dex
        bne @l
        rts

build_dl:
        ldx #0
@l:     lda dl_tpl,x
        sta DLIST,x
        inx
        cpx #dl_tpl_end - dl_tpl
        bne @l
        rts

; ---------------------------------------------------------------------
nmi:    pha
        sta NMIRES
        inc frame
        pla
irq:    rti

; ---------------------------------------------------------------------
hexdig: .byte $10,$11,$12,$13,$14,$15,$16,$17,$18,$19   ; '0'-'9' internal
        .byte $21,$22,$23,$24,$25,$26                   ; 'A'-'F' internal

dl_tpl: .byte $70,$70,$70
        .byte $42, <SCREEN, >SCREEN
        .repeat 23
        .byte $02
        .endrepeat
        .byte $41, <DLIST, >DLIST
dl_tpl_end:

mode_lo: .byte <txt_m0, <txt_m1, <txt_m2
mode_hi: .byte >txt_m0, >txt_m1, >txt_m2

txt_title: .asciiz "A8PICO-CPM: A8R1 HELLO TEST V4"
txt_cmd:   .asciiz "CMD "
txt_d5:    .asciiz "  D500="
txt_a0:    .asciiz "  A000="
txt_n:     .asciiz "  #"
txt_m0:    .asciiz "MODE: VM (BANK $D501, DATA $D502)  "
txt_m1:    .asciiz "MODE: FALLBACK (REPLY IN $A000)   "
txt_m2:    .asciiz "MODE: UNKNOWN - NO REPLY          "
txt_d5h:   .asciiz "D5 "
txt_key:   .asciiz "PRESS A KEY = NEXT COMMAND (20/21)"

; =====================================================================
        .segment "VECTORS"      ; $BFFA
        .word start             ; $BFFA start
        .byte $00               ; $BFFC cartridge present
        .byte $04               ; $BFFD flags: start cartridge, no disk boot
        .word init              ; $BFFE init
