; The SNES's sound program, run by its sound processor (SPC700) and its DSP: the songs of the
; pack played as the engine plays them (docs/spec/sound-format.md: sequencer, voices, linear
; envelopes, layers and intensity, the music's volume, pitched effects, the song's echo), with
; the DSP's 8 voices doing the mixing. tools/snes_sound.py assembles it (snes-dk's spcasm.py)
; and puts the songs after it; sound_snes.c loads the whole image at start-up and sends
; commands through the four ports.
;
; Ports (the main processor writes 2141-2143 first, then a new value to 2140; this program
; answers with the same value on its port 0 once the command is done):
;   1 play music (port 2: song)       2 play effect (port 2: song, port 3: semitones)
;   3 stop the effect                 4 stop the music
;   5 intensity (port 2: 0-15)        6 fade the music (port 2: target 0-255, port 3: step)
;   7 the same, stopping the music at 0
; Port 1 tells: bit 0 an effect plays, bit 1 music plays.
;
; Time: timer 0 at 8 kHz / 134 = 59.70 Hz, near the GBA's 59.73 frames a second that the
; songs' ticks per frame are made for.

DSPADDR = $f2
DSPDATA = $f3
CONTROL = $f1
T0DIV = $fa
T0OUT = $fd
PORT0 = $f4
PORT1 = $f5
PORT2 = $f6
PORT3 = $f7

; Direct page.
p0 = $00          ; pointer: the song's header
p1 = $02          ; pointer: an event
ip = $04          ; pointer: an instrument
w0 = $06
w1 = $08
w2 = $0a
w3 = $0c
lastseq = $10
frame = $11       ; word
kon = $13
eon = $14
mvol = $15        ; the music's volume 0-255
mtarget = $16
mstep = $17
mstop = $18
intensity = $19
status = $1a
passes = $1b
ticks = $1c
nkey = $1d
nvel = $1e
nowner = $1f
nfr = $20         ; word
vreg = $22
bestv = $23
bestw = $24       ; word
cnt = $26
t0 = $27
t1 = $28
t2 = $29
dv = $2a
pan = $2b
layerstep = $2c   ; word
pl = $30          ; two players of 16 bytes: music at $30, the effect at $40
; a player: +0 playing, +1/+2 song header, +3/+4 tick fraction, +5/+6 tick, +7/+8 next
; event, +9 transpose (semitones, signed)

; Absolute variables.
lay_lo = $0300    ; the layers' volumes, 0-4096
lay_hi = $0310
lay_range = $0320 ; from in bits 0-3, until in bits 4-7
V = $0340         ; the voices: 8 bytes a field
v_active = V
v_phase = V + 8   ; 0 attack, 1 decay, 2 sustain, 3 release
v_owner = V + 16  ; 0 music, 1 effect
v_vel = V + 24
v_levlo = V + 32
v_levhi = V + 40
v_alo = V + 48
v_ahi = V + 56
v_dlo = V + 64
v_dhi = V + 72
v_rlo = V + 80
v_rhi = V + 88
v_sus = V + 96    ; the sustain level's high byte
v_frlo = V + 104
v_frhi = V + 112
v_vol = V + 120
v_pan = V + 128
v_layer = V + 136
v_agelo = V + 144
v_agehi = V + 152

.org $0400
; Filled in by tools/snes_sound.py.
header:
h_dir:      .db 0       ; the sample directory's page
h_esa:      .db 0       ; the echo buffer's page
h_maxedl:   .db 0
h_songs:    .db 0
h_songtab:  .dw 0       ; the songs' headers, a word each

; --- Start ------------------------------------------------------------------------------------
start:
	clrp
	mov x, #$ef
	mov sp, x
	; Direct page and the variables cleared.
	mov a, #0
	mov x, #0
.clrdp:
	mov $00+x, a
	inc x
	cmp x, #$f0
	bne .clrdp
	mov x, #0
.clrabs:
	mov !$0300+x, a
	inc x
	bne .clrabs
	; The DSP: muted and without echo writes while it is set up.
	mov y, #$6c
	mov a, #$60
	call dspw
	mov y, #$5c             ; no key off
	mov a, #0
	call dspw
	mov y, #$3d             ; no noise
	call dspw
	mov y, #$2d             ; no pitch modulation
	call dspw
	mov y, #$4d             ; no echo
	call dspw
	mov y, #$0d             ; no feedback
	call dspw
	mov y, #$2c             ; echo volume 0
	call dspw
	mov y, #$3c
	call dspw
	mov y, #$7d             ; echo delay 0 (4 bytes at the echo buffer)
	call dspw
	mov y, #$0c             ; main volume
	mov a, #$7f
	call dspw
	mov y, #$1c
	call dspw
	mov y, #$5d             ; the sample directory
	mov a, !h_dir
	call dspw
	mov y, #$6d             ; the echo buffer
	mov a, !h_esa
	call dspw
	; The echo filter passes the sound as it is.
	mov y, #$0f
	mov a, #$7f
	call dspw
	mov a, #0
	mov y, #$1f
.fir:
	call dspw
	mov a, y
	clrc
	adc a, #$10
	mov y, a
	mov a, #0
	cmp y, #$8f
	bne .fir
	; The voices: no volume, the DSP's envelope off (gain at full: the program's envelope is in
	; the volumes).
	mov x, #0
.voices:
	mov a, x
	xcn a
	mov y, a
	mov a, #0
	call dspw               ; VOLL
	inc y
	call dspw               ; VOLR
	mov a, y
	clrc
	adc a, #4
	mov y, a
	mov a, #0
	call dspw               ; ADSR1 (bit 7 clear: gain)
	inc y
	call dspw               ; ADSR2
	inc y
	mov a, #$7f
	call dspw               ; GAIN: direct, full
	inc x
	cmp x, #8
	bne .voices
	; Unmuted, echo writes on.
	mov y, #$6c
	mov a, #$00
	call dspw
	; Timer 0 (the input ports as they are: the last count of the loader).
	mov T0DIV, #134
	mov CONTROL, #$01
	mov mvol, #$ff
	mov mtarget, #$ff
	mov intensity, #15
	mov a, PORT0
	mov lastseq, a
	mov PORT0, a
	mov PORT1, #0
	mov PORT2, #$a5         ; ready: commands are taken from here on

main:
	call poll
	mov a, T0OUT
	beq main
	mov ticks, a
.each:
	call tick
	dbnz ticks, .each
	bra main

; DSP register Y = A.
dspw:
	mov DSPADDR, y
	mov DSPDATA, a
	ret

bits:
	.db 1, 2, 4, 8, 16, 32, 64, 128

; --- Commands ---------------------------------------------------------------------------------
poll:
	mov a, PORT0
	cmp a, lastseq
	bne .new
	ret
.new:
	mov lastseq, a
	mov a, PORT1
	cmp a, #1
	bne .c2
	mov a, PORT2
	mov x, #0
	mov y, #0
	call start_song
	bra .ack
.c2:
	cmp a, #2
	bne .c3
	mov a, PORT2
	mov x, #16
	mov y, PORT3
	call start_song
	bra .ack
.c3:
	cmp a, #3
	bne .c4
	mov x, #16
	call stop_player
	bra .ack
.c4:
	cmp a, #4
	bne .c5
	mov x, #0
	call stop_player
	bra .ack
.c5:
	cmp a, #5
	bne .c6
	mov a, PORT2
	mov intensity, a
	bra .ack
.c6:
	cmp a, #6
	bne .c7
	mov mstop, #0
	bra .fade
.c7:
	cmp a, #7
	bne .ack
	mov mstop, #1
.fade:
	mov a, PORT2
	mov mtarget, a
	mov a, PORT3
	mov mstep, a
.ack:
	call report             ; the status as the command left it, before the answer
	mov a, lastseq
	mov PORT0, a
	ret

; The player at X stops; its voices get one frame left (they fade out).
stop_player:
	mov a, #0
	mov pl+0+x, a
	mov a, x
	beq .m
	mov a, #1
.m:
	mov nowner, a
	jmp end_owner

; Song A as player X (0 music, 16 the effect), Y semitones added to its notes.
start_song:
	mov t0, a
	mov t1, y
	mov a, x
	beq .music
	mov a, #1
.music:
	mov nowner, a
	push x
	call end_owner
	pop x
	; The song's header from the table.
	mov a, t0
	asl a
	mov y, a
	mov a, !h_songtab
	mov p0, a
	mov a, !h_songtab+1
	mov p0+1, a
	mov a, [p0]+y
	mov pl+1+x, a
	inc y
	mov a, [p0]+y
	mov pl+2+x, a
	mov a, #0
	mov pl+3+x, a
	mov pl+4+x, a
	mov pl+5+x, a
	mov pl+6+x, a
	mov a, t1
	mov pl+9+x, a
	mov a, pl+1+x
	mov p0, a
	mov a, pl+2+x
	mov p0+1, a
	mov y, #12              ; the first event
	mov a, [p0]+y
	mov pl+7+x, a
	inc y
	mov a, [p0]+y
	mov pl+8+x, a
	mov a, #1
	mov pl+0+x, a
	mov a, x
	beq .musicset
	ret
.musicset:
	; The music: its volume full, its echo, its layers at their targets.
	mov mvol, #$ff
	mov mtarget, #$ff
	mov mstop, #0
	mov y, #18
	mov a, [p0]+y
	mov y, #$7d
	call dspw               ; EDL
	mov y, #19
	mov a, [p0]+y
	mov y, #$0d
	call dspw               ; EFB
	mov y, #$2c
	call dspw               ; EVOL = feedback: the output as the engine's
	mov y, #$3c
	call dspw
	mov y, #20
	mov a, [p0]+y
	mov layerstep, a
	inc y
	mov a, [p0]+y
	mov layerstep+1, a
	mov x, #0
	mov y, #22
.ranges:
	mov a, [p0]+y
	mov !lay_range+x, a
	call layer_target
	mov !lay_lo+x, a
	mov a, t2
	mov !lay_hi+x, a
	inc y
	inc x
	cmp x, #16
	bne .ranges
	ret

; Layer X's target volume for the intensity: A low, t2 high (4096 or 0).
layer_target:
	mov a, !lay_range+x
	and a, #$0f
	cmp a, intensity
	beq .low
	bcs .off                ; from > intensity
.low:
	mov a, !lay_range+x
	xcn a
	and a, #$0f
	cmp a, intensity
	bcc .off                ; until < intensity
	mov t2, #$10
	mov a, #0
	ret
.off:
	mov t2, #0
	mov a, #0
	ret

; The voices of owner nowner get one frame left.
end_owner:
	mov x, #0
.v:
	mov a, !v_active+x
	beq .n
	mov a, !v_owner+x
	cmp a, nowner
	bne .n
	mov a, !v_phase+x
	cmp a, #3
	beq .n
	mov a, #1
	mov !v_frlo+x, a
	mov a, #0
	mov !v_frhi+x, a
.n:
	inc x
	cmp x, #8
	bne .v
	ret

; --- One frame --------------------------------------------------------------------------------
tick:
	incw frame
	mov kon, #0
	mov x, #0
	call player_tick
	mov x, #16
	call player_tick
	call fades
	mov x, #0
.v:
	call voice_tick
	inc x
	cmp x, #8
	bne .v
	; Echo for the music's voices only.
	mov eon, #0
	mov x, #0
.e:
	mov a, !v_owner+x
	bne .en
	mov a, !bits+x
	or a, eon
	mov eon, a
.en:
	inc x
	cmp x, #8
	bne .e
	mov a, eon
	mov y, #$4d
	call dspw
	mov a, kon
	beq .nokon
	mov y, #$4c
	call dspw
.nokon:
	; fall through
; Port 1: an effect plays (its player or a voice of it) in bit 0, music plays in bit 1.
report:
	mov status, #0
	mov a, pl+0+16
	beq .s1
	mov status, #1
.s1:
	mov x, #0
.s2:
	mov a, !v_active+x
	beq .s3
	mov a, !v_owner+x
	beq .s3
	or status, #1
.s3:
	inc x
	cmp x, #8
	bne .s2
	mov a, pl+0
	beq .s4
	or status, #2
.s4:
	mov a, status
	mov PORT1, a
	ret

; The player at X: its position on, the notes that have come started (sound-format.md, the
; sequencer).
player_tick:
	mov a, pl+0+x
	bne .on
	ret
.on:
	mov a, pl+1+x
	mov p0, a
	mov a, pl+2+x
	mov p0+1, a
	mov y, #2
	mov a, [p0]+y
	clrc
	adc a, pl+3+x
	mov pl+3+x, a
	inc y
	mov a, [p0]+y
	adc a, pl+4+x
	mov pl+4+x, a
	inc y
	mov a, [p0]+y
	adc a, pl+5+x
	mov pl+5+x, a
	inc y
	mov a, [p0]+y
	adc a, pl+6+x
	mov pl+6+x, a
	mov passes, #4
.again:
	mov y, #6               ; length
	mov a, [p0]+y
	mov w2, a
	inc y
	mov a, [p0]+y
	mov w2+1, a
.ev:
	mov a, pl+7+x
	mov p1, a
	mov a, pl+8+x
	mov p1+1, a
	mov y, #14              ; the events' end
	mov a, [p0]+y
	mov w0, a
	inc y
	mov a, [p0]+y
	mov w0+1, a
	movw ya, p1
	cmpw ya, w0
	bcs .evdone
	mov y, #0
	mov a, [p1]+y
	mov w1, a
	inc y
	mov a, [p1]+y
	mov w1+1, a
	movw ya, w1
	cmpw ya, w2
	bcs .evdone             ; at or after the song's length
	mov a, pl+5+x
	mov w3, a
	mov a, pl+6+x
	mov w3+1, a
	movw ya, w1
	cmpw ya, w3
	beq .play
	bcs .evdone             ; not yet
.play:
	push x
	call event_note
	pop x
	mov a, pl+7+x
	clrc
	adc a, #8
	mov pl+7+x, a
	mov a, pl+8+x
	adc a, #0
	mov pl+8+x, a
	mov a, pl+1+x           ; (event_note used the pointers)
	mov p0, a
	mov a, pl+2+x
	mov p0+1, a
	bra .again
.evdone:
	mov a, pl+5+x
	mov w3, a
	mov a, pl+6+x
	mov w3+1, a
	movw ya, w3
	cmpw ya, w2
	bcs .end
	ret
.end:
	mov y, #8               ; the loop's tick
	mov a, [p0]+y
	mov w1, a
	inc y
	mov a, [p0]+y
	mov w1+1, a
	and a, w1
	cmp a, #$ff
	bne .loop
	mov a, #0               ; played once: it stops, its notes play out
	mov pl+0+x, a
	ret
.loop:
	movw ya, w2
	subw ya, w1
	movw w0, ya             ; length - loop
	movw ya, w3
	subw ya, w0
	mov pl+5+x, a
	mov a, y
	mov pl+6+x, a
	mov y, #10              ; the first event at or after the loop
	mov a, [p0]+y
	mov pl+7+x, a
	inc y
	mov a, [p0]+y
	mov pl+8+x, a
	dbnz passes, .again2
	ret
.again2:
	jmp .again

; The event at p1 of the player at X (song header at p0) as a note.
event_note:
	mov a, x
	beq .m
	mov a, #1
.m:
	mov nowner, a
	mov y, #4               ; instrument * 16 + the instruments' table
	mov a, [p1]+y
	mov y, #16
	mul ya
	movw w0, ya
	mov y, #16
	mov a, [p0]+y
	mov w1, a
	inc y
	mov a, [p0]+y
	mov w1+1, a
	movw ya, w0
	addw ya, w1
	movw ip, ya
	; The key with the player's semitones, kept to 0-127.
	mov y, #5
	mov a, [p1]+y
	clrc
	adc a, pl+9+x
	mov nkey, a
	mov a, pl+9+x
	bmi .down
	mov a, nkey
	bpl .keyok
	mov nkey, #127
	bra .keyok
.down:
	mov a, nkey
	bpl .keyok
	mov nkey, #0
.keyok:
	mov y, #6
	mov a, [p1]+y
	cmp a, #128
	bcc .vel
	mov a, #127
.vel:
	mov nvel, a
	mov y, #2
	mov a, [p1]+y
	mov nfr, a
	inc y
	mov a, [p1]+y
	mov nfr+1, a
	jmp note_on

; A note: instrument at ip, nkey, nvel, nfr frames, owner nowner (sound-format.md, starting a
; note).
note_on:
	mov a, nowner
	bne .pick
	mov y, #10              ; a music note of a layer that is not heard takes no voice
	mov a, [ip]+y
	mov x, a
	mov a, !lay_lo+x
	or a, !lay_hi+x
	bne .pick
	ret
.pick:
	mov x, #0               ; a free voice
.free:
	mov a, !v_active+x
	beq .got
	inc x
	cmp x, #8
	bne .free
	mov bestv, #$ff         ; the one fading out with the lowest level
	mov bestw, #$ff
	mov bestw+1, #$ff
	mov x, #0
.rel:
	mov a, !v_phase+x
	cmp a, #3
	bne .reln
	mov a, !v_levhi+x
	cmp a, bestw+1
	bcc .relt
	bne .reln
	mov a, !v_levlo+x
	cmp a, bestw
	bcs .reln
.relt:
	mov a, !v_levlo+x
	mov bestw, a
	mov a, !v_levhi+x
	mov bestw+1, a
	mov bestv, x
.reln:
	inc x
	cmp x, #8
	bne .rel
	mov x, bestv
	cmp x, #$ff
	bne .got
	mov bestw, #$ff         ; the music's oldest note
	mov bestw+1, #$ff
	mov x, #0
.old:
	mov a, !v_owner+x
	bne .oldn
	mov a, !v_agehi+x
	cmp a, bestw+1
	bcc .oldt
	bne .oldn
	mov a, !v_agelo+x
	cmp a, bestw
	bcs .oldn
.oldt:
	mov a, !v_agelo+x
	mov bestw, a
	mov a, !v_agehi+x
	mov bestw+1, a
	mov bestv, x
.oldn:
	inc x
	cmp x, #8
	bne .old
	mov x, bestv
	cmp x, #$ff
	bne .got
	ret                     ; none: the note is dropped
.got:
	mov a, #1
	mov !v_active+x, a
	mov a, #0
	mov !v_phase+x, a
	mov !v_levlo+x, a
	mov !v_levhi+x, a
	mov a, nowner
	mov !v_owner+x, a
	mov a, nvel
	mov !v_vel+x, a
	mov y, #1
	mov a, [ip]+y
	mov !v_vol+x, a
	inc y
	mov a, [ip]+y
	mov !v_pan+x, a
	inc y
	mov a, [ip]+y
	mov !v_sus+x, a
	inc y
	mov a, [ip]+y
	mov !v_alo+x, a
	inc y
	mov a, [ip]+y
	mov !v_ahi+x, a
	inc y
	mov a, [ip]+y
	mov !v_dlo+x, a
	inc y
	mov a, [ip]+y
	mov !v_dhi+x, a
	inc y
	mov a, [ip]+y
	mov !v_rlo+x, a
	inc y
	mov a, [ip]+y
	mov !v_rhi+x, a
	inc y
	mov a, [ip]+y
	mov !v_layer+x, a
	mov a, nfr
	mov !v_frlo+x, a
	mov a, nfr+1
	mov !v_frhi+x, a
	mov a, frame
	mov !v_agelo+x, a
	mov a, frame+1
	mov !v_agehi+x, a
	; The DSP: silent until its envelope runs, the sample, the pitch, keyed on.
	mov a, x
	xcn a
	mov vreg, a
	mov y, a
	mov a, #0
	call dspw
	inc y
	call dspw
	mov a, vreg
	or a, #4
	mov DSPADDR, a
	mov y, #0
	mov a, [ip]+y
	mov DSPDATA, a
	push x
	call pitch
	pop x
	mov a, vreg
	or a, #2
	mov DSPADDR, a
	mov a, w0
	mov DSPDATA, a
	inc DSPADDR
	mov a, w0+1
	mov DSPDATA, a
	mov a, !bits+x
	or a, kon
	mov kon, a
	ret

; The DSP's pitch for nkey with the instrument's pitch at key 60 (ip + 12) in w0:
; p60 * 2^((key - 60) / 12), at most $3fff.
pitch:
	mov a, nkey
	mov y, #0
	mov x, #12
	div ya, x               ; A octave (key / 12), Y semitone
	mov t0, a
	mov a, y
	asl a
	mov x, a
	mov a, !semis+x         ; the semitone's ratio - 1, 0.16
	mov t1, a
	mov a, !semis+1+x
	mov t2, a
	mov y, #12
	mov a, [ip]+y
	mov w1, a               ; p60
	inc y
	mov a, [ip]+y
	mov w1+1, a
	; w0 = p60 + (p60 * ratio) >> 16: with p60 = ph:pl and ratio = rh:rl,
	; (ph * rh) + (((pl * rl) >> 8) + pl * rh + ph * rl) >> 8, the sum in the middle 17 bits.
	mov a, w1
	mov y, t1
	mul ya
	mov w2, y               ; (pl * rl) >> 8
	mov w2+1, #0
	mov cnt, #0             ; the middle sum's carries
	mov a, w1
	mov y, t2
	mul ya                  ; pl * rh
	addw ya, w2
	bcc .c1
	inc cnt
.c1:
	movw w2, ya
	mov a, w1+1
	mov y, t1
	mul ya                  ; ph * rl
	addw ya, w2
	bcc .c2
	inc cnt
.c2:
	mov w3, y               ; the middle sum >> 8
	mov a, cnt
	mov w3+1, a
	mov a, w1+1
	mov y, t2
	mul ya                  ; ph * rh
	addw ya, w3
	addw ya, w1             ; + p60
	movw w0, ya
	; By the octave: key 60 is octave 5.
	mov a, t0
	cmp a, #5
	beq .clamp
	bcc .down
.up:
	asl w0
	rol w0+1
	mov a, w0+1
	cmp a, #$40
	bcs .max
	dec t0
	mov a, t0
	cmp a, #5
	bne .up
	bra .clamp
.down:
	lsr w0+1
	ror w0
	inc t0
	mov a, t0
	cmp a, #5
	bne .down
.clamp:
	mov a, w0+1
	cmp a, #$40
	bcc .ok
.max:
	mov w0, #$ff
	mov w0+1, #$3f
.ok:
	mov a, w0
	or a, w0+1
	bne .done
	mov w0, #1
.done:
	ret

; 2^(n / 12) - 1 for n = 0..11, in 0.16.
semis:
	.dw 0, 3897, 8026, 12400, 17034, 21944, 27146, 32657, 38496, 44682, 51236, 58179

; --- Fades ------------------------------------------------------------------------------------
fades:
	; The music's volume towards its target.
	mov a, mvol
	cmp a, mtarget
	beq .layers
	bcc .up
	sbc a, mstep            ; (carry set: down)
	bcc .tolow
	cmp a, mtarget
	bcs .setv
.tolow:
	mov a, mtarget
	bra .setv
.up:
	clrc
	adc a, mstep
	bcs .tohigh
	cmp a, mtarget
	bcc .setv
.tohigh:
	mov a, mtarget
.setv:
	mov mvol, a
	cmp a, #0
	bne .layers
	mov a, mstop
	beq .layers
	mov a, #0               ; faded out to stop: the music stops
	mov pl+0, a
	mov nowner, a
	call end_owner
.layers:
	mov x, #0
.l:
	call layer_target       ; target: A low, t2 high
	mov a, t2
	cmp a, !lay_hi+x
	beq .lsame
	bcc .ldown
	; up by the step
	mov a, !lay_lo+x
	clrc
	adc a, layerstep
	mov !lay_lo+x, a
	mov a, !lay_hi+x
	adc a, layerstep+1
	mov !lay_hi+x, a
	cmp a, #$10
	bcc .ln
	mov a, #$10
	mov !lay_hi+x, a
	mov a, #0
	mov !lay_lo+x, a
	bra .ln
.lsame:
	mov a, t2
	bne .ln                 ; at 4096
	mov a, !lay_lo+x
	beq .ln                 ; at 0
.ldown:
	mov a, !lay_lo+x
	setc
	sbc a, layerstep
	mov !lay_lo+x, a
	mov a, !lay_hi+x
	sbc a, layerstep+1
	mov !lay_hi+x, a
	bcs .ln
	mov a, #0
	mov !lay_lo+x, a
	mov !lay_hi+x, a
.ln:
	inc x
	cmp x, #16
	bne .l
	ret

; --- A voice's frame --------------------------------------------------------------------------
; Voice X: its envelope (sound-format.md, the envelope), then its volumes to the DSP.
voice_tick:
	mov a, !v_active+x
	bne .on
	ret
.on:
	mov a, !v_levlo+x
	mov w0, a
	mov a, !v_levhi+x
	mov w0+1, a
	mov a, !v_phase+x
	beq .attack
	cmp a, #1
	beq .decay
	cmp a, #2
	bne .release
	jmp .count
.release:
	mov a, !v_rlo+x
	mov w1, a
	mov a, !v_rhi+x
	mov w1+1, a
	or a, w1
	beq .endv
	movw ya, w0
	cmpw ya, w1
	beq .endv
	bcc .endv
	subw ya, w1
	movw w0, ya
	jmp .store
.endv:
	jmp end_voice
.attack:
	mov a, !v_alo+x
	mov w1, a
	mov a, !v_ahi+x
	mov w1+1, a
	or a, w1
	beq .full
	movw ya, w0
	addw ya, w1
	bcs .full
	cmp y, #$ff
	bne .att
	cmp a, #$ff
	beq .full
.att:
	movw w0, ya
	bra .count
.full:
	mov w0, #$ff
	mov w0+1, #$ff
	mov a, #1
	mov !v_phase+x, a
	bra .count
.decay:
	mov a, !v_dlo+x
	mov w1, a
	mov a, !v_dhi+x
	mov w1+1, a
	mov w2, #0              ; the sustain level
	mov a, !v_sus+x
	mov w2+1, a
	mov a, w1
	or a, w1+1
	beq .tosus
	movw ya, w0
	cmpw ya, w2
	beq .tosus
	bcc .tosus
	subw ya, w2             ; level - sustain <= rate: there
	cmpw ya, w1
	beq .tosus
	bcc .tosus
	movw ya, w0
	subw ya, w1
	movw w0, ya
	bra .count
.tosus:
	mov a, w2
	mov w0, a
	mov a, w2+1
	mov w0+1, a
	mov a, #2
	mov !v_phase+x, a
.count:
	; Not in release: the frames left counted down; at 0 the release begins (next frame).
	mov a, !v_frlo+x
	mov w1, a
	mov a, !v_frhi+x
	mov w1+1, a
	or a, w1
	beq .rel
	decw w1
	mov a, w1
	mov !v_frlo+x, a
	mov a, w1+1
	mov !v_frhi+x, a
	or a, w1
	bne .sus0
.rel:
	mov a, #3
	mov !v_phase+x, a
	bra .store
.sus0:
	mov a, !v_phase+x       ; in sustain at level 0: it ends
	cmp a, #2
	bne .store
	mov a, !v_sus+x
	bne .store
	jmp end_voice
.store:
	mov a, w0
	mov !v_levlo+x, a
	mov a, w0+1
	mov !v_levhi+x, a
	; vol = (level >> 8) * velocity * volume >> 15 (0-252)
	mov y, a
	mov a, !v_vel+x
	mul ya                  ; up to 32385
	mov t0, y
	asl a
	rol t0                  ; >> 7: t0
	mov a, !v_vol+x
	mov y, t0
	mul ya
	mov dv, y
	mov a, !v_owner+x
	bne .eff
	; music: times its volume and its layer's
	mov a, mvol
	mov y, dv
	mul ya
	mov dv, y
	mov a, !v_layer+x
	mov y, a
	mov a, !lay_hi+y
	cmp a, #$10
	bcs .lfull
	mov t0, a               ; (layer >> 4): 0-255
	mov a, !lay_lo+y
	xcn a
	and a, #$0f
	mov t1, a
	mov a, t0
	xcn a
	and a, #$f0
	or a, t1
	mov y, dv
	mul ya
	mov dv, y
.lfull:
.eff:
	lsr dv                  ; the DSP's volumes are 0-127
	; the sides by the pan
	mov a, !v_pan+x
	mov pan, a
	mov a, x
	xcn a
	mov DSPADDR, a
	mov a, pan
	bmi .left
	beq .both
	; pan right: the left side smaller
	mov a, #64
	setc
	sbc a, pan
	mov y, dv
	mul ya
	call shr6
	mov DSPDATA, a
	inc DSPADDR
	mov a, dv
	mov DSPDATA, a
	ret
.left:
	mov a, dv
	mov DSPDATA, a
	inc DSPADDR
	mov a, #64
	clrc
	adc a, pan
	mov y, dv
	mul ya
	call shr6
	mov DSPDATA, a
	ret
.both:
	mov a, dv
	mov DSPDATA, a
	inc DSPADDR
	mov DSPDATA, a
	ret

; YA >> 6 in A.
shr6:
	mov t0, y
	lsr t0
	ror a
	lsr t0
	ror a
	lsr t0
	ror a
	lsr t0
	ror a
	lsr t0
	ror a
	lsr t0
	ror a
	ret

; Voice X ends: silent, free.
end_voice:
	mov a, #0
	mov !v_active+x, a
	mov !v_levlo+x, a
	mov !v_levhi+x, a
	mov a, x
	xcn a
	mov DSPADDR, a
	mov DSPDATA, #0
	inc DSPADDR
	mov DSPDATA, #0
	ret

end:
