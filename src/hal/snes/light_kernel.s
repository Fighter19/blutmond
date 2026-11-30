; A sprite bank lit (src/world/light.c, litSlotsNarrowWith, BM_LIGHT_NARROW): the same
; passes, with the same products and shifts, written for the 65816.
;
; void bm_snes_lit_slots(uint16_t *out, const uint8_t *pal, const uint8_t *normals,
;                        const BmSnesLitArgs *a)
;   out $00, pal $04, normals $08 (4 bytes a slot: x, y, z, flags), a $0c (light.c checks its
;   layout): +0 count, +2 ambient, +4 +6 +8 the light's colour (256 = full), from +16 the
;   sources, 14 bytes each: lx ly lz hx hy hz (length 128) and s4 (the strength, 64 = 1.0).
; Slots that shine or glow are left to the C version (the caller does not call this then);
; no colour correction. Uses $00-$1f (the compiler's registers that a call may change).
;
; The signed products come from the PPU's multiplier ($211b: 16 bits, written twice through a
; latch the scroll registers share, so checked by a product by 1; $211c: 8 bits; the product
; at $2134 at once); the last ones, of two unsigned bytes, from the CPU's ($4202 * $4203, in
; $4216 eight cycles later).

src = $10       ; the source's offset in a
val = $12       ; the multiplier's 16-bit factor
amb = $14       ; the ambient
col = $16       ; a slot's colour
red = $18       ; its parts lit
grn = $1a
blu = $1c
cnt = $1e       ; sources left; then a colour part

	; $211b = A (16 bits), checked
	.macro	m7a
	sta	val
1:	sep	#$20
	.a8
	sta	mos24($211b)
	xba
	sta	mos24($211b)
	lda	#1
	sta	mos24($211c)
	rep	#$20
	.a16
	lda	mos24($2134)
	cmp	val
	beq	2f
	lda	val
	bra	1b
2:
	.endm

	; One axis of the dot products: lit_dot[i] (=|+=) $211b * normals[i * 4 + axis]
	.macro	axis offset, add
	ldy	src
	.if	\offset
	tya
	clc
	adc	#\offset * 2
	tay
	.endif
	lda	[$0c],y
	m7a
	ldx	#2
	ldy	#4 + \offset
1:	sep	#$20
	.a8
	lda	[$08],y
	sta	mos24($211c)
	rep	#$20
	.a16
	lda	mos24($2134)
	.if	\add
	clc
	adc	mos24(lit_dot),x
	.endif
	sta	mos24(lit_dot),x
	iny
	iny
	iny
	iny
	inx
	inx
	cpx	#32
	bne	1b
	.endm

	; A colour's share for every slot: f[i] = min(256, ambient + ($211b * (min(t, 1023) >> 3)) >> 5)
	.macro	share offset, array
	ldy	#\offset
	lda	[$0c],y
	m7a
	ldx	#2
1:	lda	mos24(lit_t),x
	cmp	#1024
	bcc	2f
	lda	#127
	bra	3f
2:	lsr	a
	lsr	a
	lsr	a
3:	sep	#$20
	.a8
	sta	mos24($211c)
	rep	#$20
	.a16
	lda	mos24($2134)
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	clc
	adc	amb
	cmp	#257
	bcc	4f
	lda	#256
4:	sta	mos24(\array),x
	inx
	inx
	cpx	#32
	bne	1b
	.endm

	; A = (A (0-31) * \array[x] + 128) >> 8, \array[x] up to 256
	.macro	scale array
	sta	cnt             ; (the colour part, a byte)
	lda	mos24(\array),x
	cmp	#256
	bcs	5f              ; 256: the part as it is
	sep	#$20
	.a8
	sta	mos24($4202)
	lda	cnt
	sta	mos24($4203)
	rep	#$20
	.a16
	nop
	nop
	nop
	lda	mos24($4216)
	clc
	adc	#128
	xba
	and	#$ff
	bra	6f
5:	lda	cnt
	and	#$ff
6:
	.endm

	.section .text.bm_snes_lit_slots,"ax",@progbits
	.globl	bm_snes_lit_slots
bm_snes_lit_slots:
	ldy	#2
	lda	[$0c],y
	sta	amb
	; t = 0
	ldx	#2
	lda	#0
1:	sta	mos24(lit_t),x
	inx
	inx
	cpx	#32
	bne	1b
	lda	[$0c]
	sta	cnt
	lda	#16
	sta	src
	lda	cnt
	bne	source
	brl	shares
source:
	axis	0, 0
	axis	1, 1
	axis	2, 1
	; t[i] += ($211b = s4) * (min(dot >> 6, 255) >> 1) >> 5, where dot >> 6 > 0
	lda	src
	clc
	adc	#12
	tay
	lda	[$0c],y
	m7a
	ldx	#2
1:	lda	mos24(lit_dot),x
	bmi	3f
	cmp	#64
	bcc	3f
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	cmp	#128
	bcc	2f
	lda	#127
2:	sep	#$20
	.a8
	sta	mos24($211c)
	rep	#$20
	.a16
	lda	mos24($2134)
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	clc
	adc	mos24(lit_t),x
	sta	mos24(lit_t),x
3:	inx
	inx
	cpx	#32
	bne	1b
	lda	src
	clc
	adc	#14
	sta	src
	dec	cnt
	beq	shares
	brl	source

shares:
	share	4, lit_r
	share	6, lit_g
	share	8, lit_b

	; The slots: colour * share per part (glowing ones as they are), packed.
	lda	#0
	sta	[$00]
	ldx	#2
slot:
	txy
	lda	[$04],y
	sta	col
	txa
	asl	a
	inc	a
	inc	a
	inc	a
	tay
	sep	#$20
	.a8
	lda	[$08],y         ; flags
	rep	#$20
	.a16
	txy
	and	#1              ; BM_SPRITE_SLOT_EMISSIVE
	beq	1f
	lda	col
	sta	[$00],y
	brl	next
1:	lda	col
	and	#31
	scale	lit_r
	sta	red
	lda	col
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	lsr	a
	and	#31
	scale	lit_g
	sta	grn
	lda	col
	xba
	lsr	a
	lsr	a
	and	#31
	scale	lit_b
	asl	a
	asl	a
	asl	a
	asl	a
	asl	a
	ora	grn
	asl	a
	asl	a
	asl	a
	asl	a
	asl	a
	ora	red
	txy
	sta	[$00],y
next:
	inx
	inx
	cpx	#32
	beq	2f
	brl	slot
2:	rtl

	.section .bss.bm_snes_lit,"aw",@nobits
lit_dot:	.zero	32
lit_t:		.zero	32
lit_r:		.zero	32
lit_g:		.zero	32
lit_b:		.zero	32
