; cpm.s — Atari client for the CP/M engine (engine/cpm.c), ca65
;
; Runs from RAM at $2000 with the OS switched off. Once per frame it sends
; $30 RUN with the current key. The engine renders the screen as 40x24 ANTIC
; mode 2 codes into the 8 KB page, which ANTIC displays straight from $A000.
;
; There are two pages. The engine fills them in turn and $D501 tells which one is
; new, but the window only changes when the client writes to $D500+bank. This
; happens in the vertical blank, so a page is never visible while it changes.
;
; SELECT switches between this direct display (black border) and a RAM copy made
; by the CPU (blue border), in case ANTIC cannot read the window cleanly.
; Red border: the engine does not answer or returned an error.

        .setcpu "6502"
        .import __CODE_LOAD__, __CODE_RUN__

COLPF1  = $D017
COLPF2  = $D018
COLBK   = $D01A
CONSOL  = $D01F
KBCODE  = $D209
IRQEN   = $D20E
SKCTL   = $D20F
SKSTAT  = $D20F
PORTB   = $D301
DMACTL  = $D400
DLISTL  = $D402
DLISTH  = $D403
CHBASE  = $D409
NMIEN   = $D40E
NMIRES  = $D40F

D5ARGS  = $D5E0
D5CMD   = $D5EF
D5STAT  = $D500                 ; read: status, write to $D500+n: window = bank n
D5BANK  = $D501                 ; bank of the latest reply
CARTWIN = $A000

CMD_RUN   = $30
CMD_RESET = $31

DLIST   = $7000
SCREEN  = $7400                 ; copy mode: 40x24
FONT    = $7800

REPEAT_DELAY = 24               ; frames
REPEAT_RATE  = 3

frame   = $80                   ; counted by the NMI
status  = $81
key     = $82                   ; ASCII of the last key
keyseq  = $83                   ; +1 per key
lastkb  = $84                   ; KBCODE of the key held down
held    = $85                   ; 0 = no key down, else frames until repeat
caps    = $86                   ; $00 / $FF
copy    = $87                   ; 0 = direct display, 1 = RAM copy
lastsel = $88

; =====================================================================
        .segment "BOOT"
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
        .segment "CODE"
main:   sei
        cld
        ldx #$FF
        txs
        lda #0
        sta NMIEN
        sta DMACTL
        sta IRQEN
        ldx #0
@font:  .repeat 4, I            ; character set from the OS ROM
        lda $E000 + I*256,x
        sta FONT + I*256,x
        .endrepeat
        inx
        bne @font
        lda PORTB               ; OS ROM off, BASIC off
        and #$FE
        ora #$02
        sta PORTB
        lda #<nmi
        sta $FFFA
        lda #>nmi
        sta $FFFB
        lda #<irq
        sta $FFFE
        lda #>irq
        sta $FFFF
        lda #3
        sta SKCTL

        ldx #dl_end - dl_tpl - 1
@dl:    lda dl_tpl,x
        sta DLIST,x
        dex
        bpl @dl
        lda #<DLIST
        sta DLISTL
        lda #>DLIST
        sta DLISTH
        lda #>FONT
        sta CHBASE
        lda #$0E
        sta COLPF1
        lda #$00
        sta COLPF2
        sta COLBK

        ldx #$0F                ; $80-$8F
@zp:    sta $80,x
        dex
        bpl @zp
        ldx #14
@arg:   sta D5ARGS,x
        dex
        bpl @arg
        lda #$40
        sta NMIEN

        ; get the first screen before the display is switched on
        lda #CMD_RESET
        jsr send
        jsr wait_vbi
        jsr show_page
        lda #$22
        sta DMACTL

loop:   jsr wait_vbi
        jsr show_page
        jsr scan_select
        jsr scan_key
        lda #CMD_RUN
        jsr send
        jmp loop

; ---------------------------------------------------------------------
wait_vbi:
        lda frame
@w:     cmp frame
        beq @w
        rts

; send command A with the current key and wait for the reply
send:   ldx key
        stx D5ARGS
        ldx keyseq
        stx D5ARGS+1
        sta D5CMD
        ldy #60                 ; about 1 s
@frame: ldx frame
@poll:  lda D5STAT
        cmp #1                  ; busy?
        beq @busy
        nop                     ; must be stable (bus still switching to busy)
        nop
        nop
        nop
        cmp D5STAT
        beq @done
@busy:  cpx frame
        beq @poll
        dey
        bne @frame
        lda #$FF                ; timeout
@done:  sta status
        ldx copy
        cmp #0
        beq @col
        cmp #2
        beq @col
        ldx #2
@col:   lda border,x
        sta COLBK
        rts

border: .byte $00, $84, $34

; ---------------------------------------------------------------------
; after a reply with a new screen: switch the window to it; copy mode: copy it
show_page:
        lda status
        cmp #2
        bne @x
        ldx D5BANK
        sta D5STAT,x
        lda copy
        bne copy_now
@x:     rts
; 1024 bytes of the visible page -> SCREEN
copy_now:
        ldx #0
@c:     .repeat 4, I
        lda CARTWIN + I*256,x
        sta SCREEN + I*256,x
        .endrepeat
        inx
        bne @c
        rts

; SELECT toggles the display mode
scan_select:
        lda CONSOL
        and #$02
        cmp lastsel
        beq @x
        sta lastsel
        cmp #0
        bne @x                  ; released
        lda copy
        eor #1
        sta copy
        beq @direct
        jsr copy_now
        lda #>SCREEN
        bne @set
@direct:
        lda #>CARTWIN
@set:   sta DLIST + (dl_lms - dl_tpl) + 1
@x:     rts

; ---------------------------------------------------------------------
; poll the keyboard once per frame: new key or auto repeat -> key, keyseq+1
scan_key:
        lda SKSTAT
        and #$04                ; 0 = key down
        beq @down
        lda #0
        sta held
@x:     rts
@down:  lda KBCODE
        ldx held
        beq @new
        cmp lastkb
        bne @new
        dec held
        bne @x
        ldx #REPEAT_RATE
        bne @emit
@new:   ldx #REPEAT_DELAY
@emit:  stx held
        sta lastkb
        and #$3F
        tax
        lda lastkb
        bmi @ctrl
        and #$40
        bne @shift
        lda keys,x
        cmp #$FF                ; CAPS: toggle
        beq @caps
        cmp #'a'
        bcc @put
        cmp #'z'+1
        bcs @put
        bit caps
        bpl @put
        and #$DF
        bcc @put                ; always
@shift: lda keys_shift,x
@put:   cmp #0
        beq @x
        sta key
        inc keyseq
        rts
@ctrl:  lda keys,x              ; CTRL + letter -> $01-$1A
        cmp #'a'
        bcc @x
        cmp #'z'+1
        bcs @x
        and #$1F
        bne @put
@caps:  lda caps
        eor #$FF
        sta caps
        lda #$FE                ; no repeat for CAPS
        sta held
        rts

; ---------------------------------------------------------------------
nmi:    pha
        sta NMIRES
        inc frame
        pla
irq:    rti

; ---------------------------------------------------------------------
; KBCODE -> ASCII, 0 = no character, $FF = CAPS
keys:   .byte "lj;", 0, 0, "k+*"                        ; $00
        .byte "o", 0, "pu", 13, "i-="                   ; $08
        .byte "v", 0, "c", 0, 0, "bxz"                  ; $10
        .byte "4", 0, "36", 27, "521"                   ; $18
        .byte ", .n", 0, "m/", 0                        ; $20
        .byte "r", 0, "ey", 9, "twq"                    ; $28
        .byte "9", 0, "07", 8, "8<>"                    ; $30
        .byte "fhd", 0, $FF, "gsa"                      ; $38
keys_shift:
        .byte "LJ:", 0, 0, "K", $5C, "^"
        .byte "O", 0, "PU", 13, "I_|"
        .byte "V", 0, "C", 0, 0, "BXZ"
        .byte "$", 0, "#&", 27, "%", $22, "!"
        .byte "[ ]N", 0, "M?", 0
        .byte "R", 0, "EY", 9, "TWQ"
        .byte "(", 0, ")'", 127, "@", 0, 0
        .byte "FHD", 0, 0, "GSA"
        .assert keys_shift - keys = 64, error, "key table size"
keys_end:
        .assert keys_end - keys_shift = 64, error, "shift table size"

dl_tpl: .byte $70,$70,$70, $42
dl_lms: .word CARTWIN
        .repeat 23
        .byte $02
        .endrepeat
        .byte $41
        .word DLIST
dl_end:

; =====================================================================
        .segment "VECTORS"
        .word start             ; $BFFA start
        .byte $00               ; $BFFC cartridge present
        .byte $04               ; $BFFD flags: start cartridge, no disk boot
        .word init              ; $BFFE init
