; K-Core Clock: a GEOS auto-exec program that sets the date and time of GEOS
; from the Ultimate command interface (DOS target, command $26). GEOS starts it
; from the boot disk; a double click in the deskTop starts it too. Without the
; interface, or when the time is not known, it changes nothing.
; Build: tools/mk_geosclock.py (ca65 syntax). GPL-2.0-or-later.

EnterDeskTop = $c22c
year    = $8516                 ; then month, day, hour, minutes, seconds
control = $df1c                 ; write: control, read: status
command = $df1d                 ; write: command, read: $C9
answer  = $df1e
todhr   = $dc0b
frames  = $02                   ; r0: free for programs
count   = $03

        .org $0400
        php
        sei
        lda $01
        pha
        lda #$35                ; the I/O area
        sta $01
        jsr settime
        pla
        sta $01
        plp
        jmp EnterDeskTop        ; at the start of GEOS: the next auto-exec file

settime:
        lda command
        cmp #$c9
        bne no
        lda #150                ; 3 seconds, however fast the CPU is
        sta frames
idle:   lda control             ; a command of another program under way?
        and #$35
        beq ask
        lda #4                  ; abort it
        sta control
        jsr tick
        bcc idle
no:     rts

ask:    lda #1
        sta command
        lda #$26
        sta command
        lda #1
        sta control             ; go
wait:   jsr tick
        bcs giveup
        lda control
        and #$20                ; an answer is there
        beq wait

        ldx #0
read:   bit control
        bpl done
        lda answer
        cpx #TEXT
        bcs read                ; longer than expected: read and forget
        sta text,x
        inx
        bne read
done:   stx count
giveup: php
        lda #2                  ; answer taken; this ends the command
        sta control
        plp
        bcs no
        lda count
        cmp #TEXT
        bne no

; "2026/12/24 16:32:26": every digit and every sign must be right
        ldx #TEXT-1
check:  lda text,x
        ldy form,x
        bne sign
        sec
        sbc #'0'
        cmp #10
        bcs no
        sta text,x
        bcc next
sign:   cmp form,x
        bne no
next:   dex
        bpl check

        ldx #5                  ; six numbers: BCD and binary
number: ldy place,x
        lda text,y
        asl
        asl
        asl
        asl
        ora text+1,y
        sta bcd,x
        lda text,y
        asl
        asl
        adc text,y              ; carry is clear: * 5
        asl
        adc text+1,y
        cmp least,x
        bcc no2
        cmp most,x
        bcs no2
        sta binary,x
        dex
        bpl number

        lda $dc0f               ; the clock, not the alarm
        and #$7f
        sta $dc0f
        lda bcd+3               ; 24 hours to 12 hours with PM in bit 7
        ldy #0
        cmp #$12
        bcc am
        ldy #$80
        sed
        sbc #$12
        cld
am:     cmp #0
        bne hour
        lda #$12
hour:   sty count
        ora count
        sta todhr
        cmp todhr               ; a 6526 turns PM over when 12 is written
        beq right
        eor #$80
        sta todhr
right:  lda bcd+4
        sta $dc0a
        lda bcd+5
        sta $dc09
        lda #0
        sta $dc08               ; starts the clock
        lda $dc08               ; ends the latch of the reading above
        ldx #5
store:  lda binary,x
        sta year,x
        dex
        bpl store
no2:    rts

; Waits for the next frame. Carry set: time is up.
tick:   lda $d011
        bpl tick
low:    lda $d011
        bmi low
        dec frames
        clc
        bne ok
        sec
ok:     rts

TEXT = 19
form:   .byte 0,0,0,0,"/",0,0,"/",0,0," ",0,0,":",0,0,":",0,0
place:  .byte 2,5,8,11,14,17
least:  .byte 0,1,1,0,0,0
most:   .byte 100,13,32,24,60,60
text:   .res TEXT
bcd:    .res 6
binary: .res 6
