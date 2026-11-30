; The hardware sprites from the sprites of the API (video_snes.c, buildOam): each tile of a
; sprite an 8x8 hardware sprite.
;
; uint16_t bm_snes_build_oam(const BmSprite *sprites, uint16_t end, uint16_t visible, uint8_t *oam)
;   sprites $00, end $04 (sprites from there on are hidden), visible $06 (how many are shown:
;   the loop ends after the last), oam $08 (bm_snes_oam: the 128 entries, then the table of
;   their high bits, cleared by the caller; whole rows are written to bm_snes_oam directly).
;   Returns the entries used. BmSprite's layout: video_snes.c checks it.

SP_X = 0
SP_Y = 2
SP_SHAPE = 4
SP_SIZE = 6
SP_TILE = 7
SP_PALETTE = 9
SP_PRIORITY = 10
SP_HFLIP = 12           ; and vflip at 13
SP_VISIBLE = 14
SP_MODE = 15
SP_AFFINE = 17
SP_BYTES = 18
OFFSET_X = 8
OFFSET_Y = 32

used4 = $0c     ; entries used, * 4
left = $0e      ; sprites shown still to come
wide = $10
high = $12
sx = $14
sy = $16        ; this row's y
attr = $18      ; the attributes, in the high byte
tstep = $1a     ; from tile to tile: 1 or -1
rstep = $1c     ; from row to row: wide or -wide
rtile = $1e     ; the row's first tile
rows = $20      ; (from here on the callee's: saved)
inside = $22
place = $24
tile = $26
n = $28
xx = $2a

	.section .text.bm_snes_build_oam,"ax",@progbits
	.globl	bm_snes_build_oam
bm_snes_build_oam:
	pei	($20)
	pei	($22)
	pei	($24)
	pei	($26)
	pei	($28)
	pei	($2a)
	stz	used4
	lda	$06
	sta	left
sprite:
	lda	left
	bne	1f
	brl	done
1:	lda	$04
	bne	2f
	brl	done
2:	lda	used4
	cmp	#512
	bcc	3f
	brl	done
3:	ldy	#SP_VISIBLE
	lda	[$00],y
	and	#$ff
	bne	4f
	brl	advance
4:	dec	left
	ldy	#SP_MODE
	lda	[$00],y
	and	#$ff
	cmp	#2              ; BM_SPRITE_OBJ_WINDOW: not drawn
	bne	5f
	brl	advance
5:	; The size in tiles, by shape and size.
	ldy	#SP_SHAPE
	lda	[$00],y
	and	#3
	asl	a
	asl	a
	sta	n
	ldy	#SP_SIZE
	lda	[$00],y
	and	#3
	ora	n
	tax
	lda	mos24(tiles_wide),x
	and	#$ff
	sta	wide
	lda	mos24(tiles_high),x
	and	#$ff
	sta	high
	ldy	#SP_X
	lda	[$00],y
	clc
	adc	#OFFSET_X
	sta	sx
	ldy	#SP_Y
	lda	[$00],y
	clc
	adc	#OFFSET_Y
	sta	sy
	; An affine sprite at its centre (its box twice its size around it; not rotated here).
	ldy	#SP_AFFINE
	lda	[$00],y
	and	#$ff
	beq	6f
	lda	wide
	asl	a
	asl	a
	clc
	adc	sx
	sta	sx
	lda	high
	asl	a
	asl	a
	clc
	adc	sy
	sta	sy
6:	; Off the screen: sx <= -8 wide, sx >= 256, sy <= -8 high, sy >= 224.
	lda	sx
	bmi	7f
	cmp	#256
	bcc	8f
	brl	advance
7:	lda	wide
	asl	a
	asl	a
	asl	a
	clc
	adc	sx
	beq	71f
	bpl	8f
71:	brl	advance
8:	lda	sy
	bmi	9f
	cmp	#224
	bcc	10f
	brl	advance
9:	lda	high
	asl	a
	asl	a
	asl	a
	clc
	adc	sy
	beq	91f
	bpl	10f
91:	brl	advance
10:	; The attributes: flips, priority (3 - its), palette.
	ldy	#SP_PRIORITY
	lda	[$00],y
	and	#3
	eor	#3
	asl	a
	asl	a
	asl	a
	asl	a
	sta	attr
	ldy	#SP_PALETTE
	lda	[$00],y
	and	#15
	tax
	lda	mos24(bm_snes_obj_palette),x
	and	#$ff
	asl	a
	ora	attr
	sta	attr
	lda	#1
	sta	tstep
	lda	wide
	sta	rstep
	ldy	#SP_TILE
	lda	[$00],y
	sta	rtile
	ldy	#SP_HFLIP
	lda	[$00],y         ; hflip, vflip in the high byte
	sta	n
	and	#$ff
	beq	11f
	lda	attr
	ora	#$40
	sta	attr
	lda	#$ffff
	sta	tstep
	lda	rtile           ; from the right
	clc
	adc	wide
	dec	a
	sta	rtile
11:	lda	n
	and	#$ff00
	beq	12f
	lda	attr
	ora	#$80
	sta	attr
	lda	#0
	sec
	sbc	wide
	sta	rstep
	ldx	high            ; from the bottom: + (high - 1) * wide
	dex
	beq	12f
	lda	rtile
13:	clc
	adc	wide
	dex
	bne	13b
	sta	rtile
12:	lda	attr
	xba
	and	#$ff00
	sta	attr
	; All of its columns on the screen: no test a tile.
	stz	inside
	lda	sx
	bmi	14f
	lda	wide
	asl	a
	asl	a
	asl	a
	clc
	adc	sx
	cmp	#257
	bcs	14f
	inc	inside
14:	lda	high
	sta	rows
row:
	; A row off the screen (y <= -8 or y >= 224): none of it.
	lda	sy
	bmi	1f
	cmp	#224
	bcc	2f
	brl	nextrow
1:	cmp	#$fff9
	bcs	2f
	brl	nextrow
2:	xba
	and	#$ff00
	sta	place
	lda	rtile
	sta	tile
	lda	inside
	bne	15f
	brl	partial
15:	; n = min(wide, entries left)
	lda	#512
	sec
	sbc	used4
	lsr	a
	lsr	a
	cmp	wide
	bcc	3f
	lda	wide
3:	sta	n
	; The places, unrolled: x steps by 8 (and stays below 256: no carry).
	ldx	used4
	ldy	n
	lda	place
	ora	sx
	clc
	sta	mos24(bm_snes_oam),x
	dey
	beq	20f
	.irp	k, 1, 2, 3, 4, 5, 6, 7
	adc	#8
	sta	mos24(bm_snes_oam + 4 * \k),x
	dey
	beq	20f
	.endr
20:	; The tile words: attributes | tile, stepping by 1 or -1 while the tiles do not wrap at
	; 512 (else a tile at a time, masked).
	lda	tile
	and	#$1ff
	sta	tile
	ldy	n
	lda	tstep
	bpl	21f
	brl	22f
21:	lda	tile
	clc
	adc	n
	dec	a
	cmp	#512
	bcc	28f
	brl	25f
28:
	lda	tile
	ora	attr
	clc
	sta	mos24(bm_snes_oam + 2),x
	dey
	beq	23f
	.irp	k, 1, 2, 3, 4, 5, 6, 7
	adc	#1
	sta	mos24(bm_snes_oam + 2 + 4 * \k),x
	dey
	beq	23f
	.endr
23:	brl	26f
22:	lda	tile
	sec
	sbc	n
	inc	a
	bpl	29f
	brl	25f
29:
	lda	tile
	ora	attr
	sec
	sta	mos24(bm_snes_oam + 2),x
	dey
	beq	24f
	.irp	k, 1, 2, 3, 4, 5, 6, 7
	sbc	#1
	sta	mos24(bm_snes_oam + 2 + 4 * \k),x
	dey
	beq	24f
	.endr
24:	brl	26f
25:	; wrapping: masked, one at a time
	lda	tile
	and	#$1ff
	ora	attr
	sta	mos24(bm_snes_oam + 2),x
	lda	tile
	clc
	adc	tstep
	sta	tile
	inx
	inx
	inx
	inx
	dey
	bne	25b
26:	lda	n
	asl	a
	asl	a
	clc
	adc	used4
	sta	used4
	cmp	#512
	beq	27f
	brl	nextrow
27:	brl	done
partial:
	; Some columns off the screen: each tile tested; x < 0 sets its high bit.
	lda	sx
	sta	xx
	lda	wide
	sta	n
5:	lda	xx
	bmi	6f
	cmp	#256
	bcs	8f
	bra	7f
6:	cmp	#$fff9
	bcc	8f
7:	lda	used4
	cmp	#512
	bcs	nextrow
	tay
	lda	xx
	and	#$ff
	ora	place
	sta	[$08],y
	iny
	iny
	lda	tile
	and	#$1ff
	ora	attr
	sta	[$08],y
	lda	xx
	bpl	9f
	; high bit: byte 512 + used / 4, bit (used & 3) * 2
	lda	used4
	lsr	a
	lsr	a
	and	#3
	tax
	lda	used4
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	clc
	adc	#512
	tay
	sep	#$20
	.a8
	lda	[$08],y
	ora	mos24(high_bits),x
	sta	[$08],y
	rep	#$20
	.a16
9:	lda	used4
	clc
	adc	#4
	sta	used4
8:	lda	xx
	clc
	adc	#8
	sta	xx
	lda	tile
	clc
	adc	tstep
	sta	tile
	dec	n
	bne	5b
nextrow:
	lda	rtile
	clc
	adc	rstep
	sta	rtile
	lda	sy
	clc
	adc	#8
	sta	sy
	dec	rows
	beq	advance
	brl	row
advance:
	lda	$00
	clc
	adc	#SP_BYTES
	sta	$00
	dec	$04
	brl	sprite
done:
	lda	used4
	lsr	a
	lsr	a
	sta	$00
	pla
	sta	$2a
	pla
	sta	$28
	pla
	sta	$26
	pla
	sta	$24
	pla
	sta	$22
	pla
	sta	$20
	rtl

	.section .rodata.bm_snes_build_oam,"a",@progbits
; Width and height in tiles by shape * 4 + size, as on the GBA.
tiles_wide:	.byte	1, 2, 4, 8, 2, 4, 4, 8, 1, 1, 2, 4, 0, 0, 0, 0
tiles_high:	.byte	1, 2, 4, 8, 1, 1, 2, 4, 2, 4, 4, 8, 0, 0, 0, 0
high_bits:	.byte	1, 4, 16, 64
