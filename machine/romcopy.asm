; SPDX-License-Identifier: GPL-2.0-or-later
; Copy ROM from Real Drive: the C64 side. Reads the drive's ROM twice with
; the command M-R, through the KERNAL, and leaves it from $2000 on. What it
; means, the files and the texts are the Pi's work (romcopy.c, kernel.cpp).
; tools/mk_romcopy.py makes romcopy.h from this file.
        .org $0801
        .byte $0b,$08,$0a,$00,$9e,$32,$30,$36,$31,$00,$00,$00  ; 10 SYS2061
        jmp start
magic   .byte $4b,$52,$43,$31
dev     .byte 8
request .byte 0         ; 1 data ready, 2 Y or N is in key, 3 done, $11 no drive, $12 broken off, $13 STOP
answer  .byte 0         ; 1 show text and ask Y/N, 2 show text and wait for a key
first   .byte $c0       ; first page of the ROM: $80 or $c0
differ  .byte 0,0       ; differences between both reads: $8000-$bfff, $c000-$ffff (255: or more)
key     .byte 0
text    .fill 400

adlo    .byte 0
adhi    .byte 0
index   .byte 0
second  .byte 0         ; 1: compare instead of store
code    .byte 0

start   ldx #$ff
        txs
        lda #<title
        ldy #>title
        jsr print
        ldx dev         ; 8 to 11
        lda #0
        jsr $bdcd       ; number in X/A
        lda #<title2
        ldy #>title2
        jsr print
; A 16 KB ROM shows up at $8000 too.
        lda #$80
        ldx #$00
        jsr block1
        lda #$c0
        ldx #$80
        jsr block1
        ldx #127
same    lda $2000,x
        cmp $2080,x
        bne big
        dex
        bpl same
        lda #$c0
        bne size
big     lda #$80
size    sta first
        lda #0
        sta second
pass    lda #<pass1
        ldy #>pass1
        ldx second
        beq pmsg
        lda #<pass2
        ldy #>pass2
pmsg    jsr print
        lda first
        sta adhi
        lda #0
        sta adlo
        sta $fd
        lda #$20
        sta $fe
more    jsr block
        lda $fd
        eor #$80
        sta $fd
        bne step
        inc $fe
step    lda adlo
        eor #$80
        sta adlo
        bne more
        inc adhi
        beq passend
        lda adhi
        and #3
        bne more
        lda #$2e
        jsr $ffd2
        jmp more
passend inc second
        lda second
        cmp #2
        bne pass
        lda #1
; tell the Pi, then do what it answers
tell    sta request
twait   ldx answer
        beq twait
        lda #0
        sta request
        sta answer
        stx code
        lda #<text
        ldy #>text
        jsr print
        lda #0
        sta $c6
kwait   jsr $ffe4
        beq kwait
        sta key
        ldx code
        cpx #1
        bne any
        cmp #$59
        beq yesno
        cmp #$4e
        bne kwait
yesno   lda #2
        bne tell
any     lda #3
        sta request
halt    jmp halt

; one block to $2000+X from page A
block1  sta adhi
        stx $fd
        lda #0
        sta adlo
        lda #$20
        sta $fe
; 128 bytes from adhi/adlo to ($fd)
block   jsr $ffe1       ; STOP key
        bne go
        jmp stopped
go      lda #0
        sta $90
        lda dev
        jsr $ffb1       ; LISTEN
        lda #$6f
        jsr $ff93       ; SECOND
        lda $90
        bne nodev
        lda #$4d        ; M-R
        jsr $ffa8
        lda #$2d
        jsr $ffa8
        lda #$52
        jsr $ffa8
        lda adlo
        jsr $ffa8
        lda adhi
        jsr $ffa8
        lda #128
        jsr $ffa8
        jsr $ffae       ; UNLSN
        lda $90
        bne nodev
        lda dev
        jsr $ffb4       ; TALK
        lda #$6f
        jsr $ff96       ; TKSA
        lda #0
        sta index
byte    jsr $ffa5       ; ACPTR
        ldy index
        ldx second
        bne check
        sta ($fd),y
        beq stored
        bne stored
check   cmp ($fd),y
        beq stored
        ldx #0
        lda adhi
        cmp #$c0
        bcc low
        inx
low     inc differ,x
        bne stored
        dec differ,x
stored  lda $90
        and #$83
        bne broken
        inc index
        lda index
        cmp #128
        beq last
        lda $90         ; the end too early
        bne broken
        beq byte
last    jmp $ffab       ; UNTLK

nodev   lda #$11
        bne fail
stopped lda #$13
        bne fail
broken  lda #$12
fail    pha
        jsr $ffab
        jsr $ffae
        pla
        ldx #$ff
        txs
        jmp tell

print   sta $fb
        sty $fc
        ldy #0
pr1     lda ($fb),y
        beq prend
        sty index
        jsr $ffd2
        ldy index
        iny
        bne pr1
        inc $fc
        bne pr1
prend   rts

title   .text $93,"COPY ROM FROM REAL DRIVE",$0d,$0d,"DRIVE ",0
title2  .text ". NOTHING IS WRITTEN TO THE DRIVE",$0d,"OR ITS DISK. RUN/STOP ENDS THIS.",$0d,0
pass1   .text $0d,"READING ",0
pass2   .text $0d,"AGAIN   ",0
