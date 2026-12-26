; SPDX-License-Identifier: GPL-2.0-or-later
; The C64 side of the .sid player. sidfile.c copies it to a page the tune
; leaves free, fills in the values below and loads the tune when "request"
; is set. It uses no zero page and, for tunes with a play routine, no
; interrupts. tools/mk_sidplay.py makes sidplay.h from this file.
        jmp start
song    .byte 0         ; from 0
songs   .byte 1
request .byte 0         ; 1: the Pi has to load the tune
flags   .byte 0         ; 1: call the play routine, 2: timed by CIA 1, not the raster
binit   .byte $37       ; $01 for the two routines
bplay   .byte $37
vd018   .byte $17       ; where the screen is
vdd00   .byte $03
vd011   .byte $1b
timer   .word $4025
held    .byte 0
sid2    .word $d400     ; copied into the loop below
sid3    .word $d400

start   sei
        cld
        ldx #$ff
        txs
        lda #$37
        sta $01
        lda #$2f
        sta $00
        lda #$7f
        sta $dc0d
        sta $dd0d
        lda $dc0d
        lda $dd0d
        lda #0
        sta $d01a
        jsr $ff84       ; IOINIT
        jsr $ff8a       ; RESTOR
cint    jsr $ff81       ; CINT; $e5a0 (only the VIC-II) if the screen clear would hit us
        sei
        lda sid2
        sta s2+1
        lda sid2+1
        sta s2+2
        lda sid3
        sta s3+1
        lda sid3+1
        sta s3+2
        ldx #$18
        lda #0
s1      sta $d400,x
s2      sta $d400,x
s3      sta $d400,x
        dex
        bpl s1
        lda #1
        sta request
wait    lda request
        bne wait
        lda vd018
        sta $d018
        lda $dd00
        and #$c4        ; also lets go of the serial bus, which the KERNAL holds
        ora vdd00
        sta $dd00
        lda vd011
        sta $d011
        lda #1
        sta held        ; the key that got us here
        lda flags
        and #2
        beq raster
        lda timer
        sta $dc04
        lda timer+1
        sta $dc05
        lda #$11
        sta $dc0e
raster  lda $dc0d       ; no old interrupt
        lda flags
        lsr a
        bcs go
        cli             ; the tune plays by interrupt: as after a normal start
go      lda binit
        sta $01
        lda song
        tax
        tay
init    jsr $ffff
        lda flags
        lsr a
        bcs polled

; the tune has its own interrupts: only look at the keys, when they are there
own     lda $01
        and #3
        beq pause
        lda $01
        and #4
        beq pause
        jsr keys
pause   ldy #8
p1      ldx #0
p2      dex
        bne p2
        dey
        bne p1
        beq own

polled  sei
        lda #$37
        sta $01
        lda #$7f
        sta $dc0d
        sta $dd0d
        lda #0
        sta $d01a
        lda #$f8
        sta $d012
        lda vd011
        sta $d011
        lda #$11
        sta $dc0e
        lda $dc0d
loop    lda flags
        and #2
        bne cia
        lda $d019
        and #1
        beq loop
        sta $d019
        bne call
cia     lda $dc0d
        and #1
        beq loop
call    lda bplay
        sta $01
play    jsr $ffff
        sei
        cld
        lda #$37
        sta $01
        jsr keys
        jmp loop

; + next song, - the one before, SPACE from the start
keys    lda #$df
        sta $dc00
        lda $dc01
        and #9
        tax
        lda #$7f
        sta $dc00
        lda $dc01
        and #$10
        beq space
        cpx #9
        beq none
        lda held
        bne done
        txa
        lsr a
        ldx song
        bcc next
        dex
        bpl set
        ldx songs
        dex
        jmp set
next    inx
        cpx songs
        bcc set
        ldx #0
set     stx song
again   jmp start
space   lda held
        beq again
        rts
none    lda #0
        sta held
done    rts
